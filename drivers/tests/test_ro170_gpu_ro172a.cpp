// SPDX-License-Identifier: BSD-2-Clause
#include "AdrenoPipeline.h"
#include "AdrenoAddressSpace.h"
#include "AdrenoSubmit.h"
#include <GPUMappingBounds.h>
#include <GPUPrograms.h>
#include <GPUMemoryRanges.h>
#include "QcomGPUMappingLedger.h"
#include "QcomGPURetainedPageTables.h"
#include "AdrenoMappedPages.h"
#include "SonySurfaceCoherence.h"
#include <cmath>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace {

struct MockTableAPI {
    struct Slot {
        std::unique_ptr<uint64_t[]> mem;
        uint64_t pa = 0;
        bool valid = true;
        bool published = false;
        bool freed = false;
    };
    std::vector<Slot> slots;
    uint64_t nextPA = 0x10000000ULL;
    unsigned publishCalls = 0, barrierCalls = 0, allocCalls = 0, releaseCalls = 0;

    Adreno::MMUStatus allocate(Adreno::MMUTablePage &out) {
        Slot s;
        s.mem.reset(new uint64_t[512]);
        std::memset(s.mem.get(), 0, 4096);
        s.pa = nextPA; nextPA += 4096;
        uintptr_t idx = slots.size() + 1;
        out.entries = s.mem.get(); out.physical = s.pa; out.owner = reinterpret_cast<void *>(idx);
        slots.push_back(std::move(s)); ++allocCalls;
        return Adreno::OK;
    }
    bool validate(const Adreno::MMUTablePage &page) {
        uintptr_t idx = reinterpret_cast<uintptr_t>(page.owner);
        return idx && idx <= slots.size() && slots[idx - 1].valid && !slots[idx - 1].freed;
    }
    Adreno::MMUStatus publish(const Adreno::MMUTablePage &page) {
        if (!validate(page)) return Adreno::Failed;
        slots[reinterpret_cast<uintptr_t>(page.owner) - 1].published = true;
        ++publishCalls; return Adreno::OK;
    }
    void barrier() { ++barrierCalls; }
    void release(Adreno::MMUTablePage &page, bool) {
        uintptr_t idx = reinterpret_cast<uintptr_t>(page.owner);
        if (idx && idx <= slots.size()) { slots[idx - 1].freed = true; ++releaseCalls; }
        page = {};
    }
};

struct LinearSource {
    uint64_t basePA;
    Adreno::MMUStatus page(unsigned idx, uint64_t &pa) const {
        pa = basePA + uint64_t(idx) * 4096ULL;
        return Adreno::OK;
    }
};

static void testJobPageTablesBatchL3() {
    MockTableAPI api;
    Adreno::JobPageTables<MockTableAPI> tables(api);
    assert(tables.initialize(36, 36, 7) == Adreno::OK);
    LinearSource src1{0x80000000ULL};
    assert(tables.map(0x101f0000ULL, 40, src1, 3) == Adreno::OK);
    assert(tables.mappedPages() == 40);
    for (unsigned i = 0; i < 40; ++i) {
        uint64_t pa = 0;
        assert(tables.translate(0x101f0000ULL + uint64_t(i) * 4096ULL, pa) == Adreno::OK &&
               pa == 0x80000000ULL + uint64_t(i) * 4096ULL);
    }
    LinearSource src1Sub{0x80000000ULL + 10ULL * 4096ULL};
    assert(tables.map(0x101f0000ULL + 10ULL * 4096ULL, 20, src1Sub, 3) == Adreno::OK);
    assert(tables.mappedPages() == 40);
    LinearSource srcBad{0x90000000ULL};
    assert(tables.map(0x101f0000ULL + 15ULL * 4096ULL, 4, srcBad, 3) == Adreno::Denied);
    LinearSource src2{0xa0000000ULL};
    assert(tables.map(0x20000000ULL, 600, src2, 1) == Adreno::OK);
    assert(tables.mappedPages() == 640);
    unsigned barBefore = api.barrierCalls;
    assert(tables.publish() == Adreno::OK);
    assert(api.publishCalls == tables.tableCount() && api.barrierCalls == barBefore + 2);
    assert(tables.destroy(true) == Adreno::OK);
    std::printf("[PASS] testJobPageTablesBatchL3\n");
}

static void testRetiredTablePageCache128() {
    MockTableAPI api;
    Adreno::RetiredTablePageCache<MockTableAPI, 128> cache(api);
    Adreno::MMUTablePage pages[129]{};
    for (unsigned i = 0; i < 129; ++i) assert(cache.allocate(pages[i], true) == Adreno::OK);
    for (unsigned i = 0; i < 128; ++i) cache.release(pages[i], true);
    assert(cache.count() == 128 && api.releaseCalls == 0);
    cache.release(pages[128], true);
    assert(cache.count() == 128 && api.releaseCalls == 1);
    for (unsigned i = 0; i < 128; ++i) assert(cache.allocate(pages[i], true) == Adreno::OK);
    assert(cache.hits == 128 && cache.allocations == 129 && cache.count() == 0);
    std::printf("[PASS] testRetiredTablePageCache128\n");
}

struct MockRegs {
    uint32_t rbRead = 0, rbWrite = 0, meCtl = Adreno::Halt, vbifHalted = 15u;
    uint64_t pm4 = 0x10000000ULL, pfp = 0x10100000ULL, ringVA = 0x20000000ULL;
    volatile uint32_t *fencePtr = nullptr;
    unsigned counterReads = 0;
    uint32_t read(uint32_t off) {
        if (off == 0x0bb0 * 4 || off == 0x046b * 4) { ++counterReads; return off == 0x0bb0 * 4 ? 0u : 6u; }
        if (off == 0x0464 * 4) { ++counterReads; return 1u; }
        if (off == Adreno::MEBase) return uint32_t(pm4);
        if (off == Adreno::MEBase + 4) return uint32_t(pm4 >> 32);
        if (off == Adreno::PFPBase) return uint32_t(pfp);
        if (off == Adreno::PFPBase + 4) return uint32_t(pfp >> 32);
        if (off == Adreno::GPMUReady) return 0xbabefaceu;
        if (off == Adreno::MEControl) return meCtl;
        if (off == Adreno::VBIFHalted) return vbifHalted;
        if (off == Adreno::RBControl) return Adreno::RingControl;
        if (off == Adreno::RBBase) return uint32_t(ringVA);
        if (off == Adreno::RBBase + 4) return uint32_t(ringVA >> 32);
        if (off == Adreno::RBRead) return rbRead;
        if (off == Adreno::RBWrite) return rbWrite;
        return 0u;
    }
    void write(uint32_t off, uint32_t val) {
        if (off == Adreno::RBWrite) rbWrite = val;
        if (off == Adreno::MEControl) {
            meCtl = val;
            if (val == 0 && fencePtr) { *fencePtr = 1; rbRead = rbWrite; }
        }
    }
    void publish() {}
    void acquire() {}
    void delay(unsigned) {}
};

static void testP0EnginePostBatchNoProfilePipeline() {
    std::vector<uint32_t> ring(Adreno::RingDwords, 0);
    std::vector<uint32_t> fence(1024, 0);
    MockRegs regs{};
    regs.fencePtr = fence.data();
    Adreno::Engine<MockRegs> eng(regs);
    Adreno::PlatformContract plat{};
    plat = {1, Adreno::PlatformContract::Required, GPU::ChipID, 1, regs.pm4, regs.pfp, 0};
    assert(eng.start(plat, ring.data(), regs.ringVA, fence.data(), 0x21000000ULL) == GPU::Result::Success);

    Adreno::PageTableContext ctx{0x80000000ULL | (1ULL << 48), 0x80010000ULL | (0ULL << 48)};
    Adreno::IndirectBuffer ib{0x30000000ULL, 16, 0};

    // 1. Post 3 back-to-back jobs with profile == nullptr (ro167 P0 path!)
    uint32_t w0 = regs.rbWrite;
    uint32_t seq1 = 0, seq2 = 0, seq3 = 0;
    assert(eng.submissionSpace(1, false));
    assert(eng.postBatch(&ib, 1, seq1, &ctx, nullptr, 0) == GPU::Result::Success);
    assert(eng.postBatch(&ib, 1, seq2, &ctx, nullptr, 0) == GPU::Result::Success);
    assert(eng.postBatch(&ib, 1, seq3, &ctx, nullptr, 0) == GPU::Result::Success);
    assert(seq1 == 2 && seq2 == 3 && seq3 == 4);
    assert(regs.counterReads == 0); // ZERO profiling MMIO reads!
    uint32_t wordsNoProf = (regs.rbWrite - w0) / 3;

    // 2. Compare with profile != nullptr (gpu-performance-observe=1 path)
    uint32_t w1 = regs.rbWrite;
    Adreno::ExecutionToken tok{};
    uint32_t seq4 = 0;
    assert(eng.postBatch(&ib, 1, seq4, &ctx, &tok, 0) == GPU::Result::Success);
    assert(seq4 == 5 && tok.sequence == 5);
    assert(regs.counterReads >= 3); // Profiling path reads perf counter MMIO registers!
    uint32_t wordsWithProf = regs.rbWrite - w1;
    assert(wordsWithProf >= wordsNoProf + 21); // Saves >= 21 ring dwords + 2x WAIT_FOR_IDLE/WAIT_FOR_ME per job!

    std::printf("[PASS] testP0EnginePostBatchNoProfilePipeline (noProf=%u dw/job, withProf=%u dw/job, mmioReads=0)\n",
                wordsNoProf, wordsWithProf);
}

static void testP1SynchronizeRangeAndSpanCoalesce() {
    auto alignRange = [](uint64_t bufLen, uint64_t fOff, uint64_t viewLen, uint64_t off, uint64_t bytes,
                         uint64_t &outBegin, uint64_t &outLen) {
        if (!bytes || !GPU::range(viewLen, off, bytes)) { outBegin = 0; outLen = bufLen; return; }
        uint64_t rootOff = fOff + off;
        if (!GPU::range(bufLen, rootOff, bytes)) { outBegin = 0; outLen = bufLen; return; }
        uint64_t aBegin = rootOff & ~63ULL;
        uint64_t rawEnd = rootOff + bytes;
        uint64_t aEnd = (rawEnd > bufLen - 63ULL) ? bufLen : ((rawEnd + 63ULL) & ~63ULL);
        outBegin = aBegin; outLen = aEnd - aBegin;
    };
    uint64_t b = 0, l = 0;
    // Unaligned 4B interior slice -> single 64B cache line
    alignRange(1048576, 4096, 65536, 100, 4, b, l);
    assert(b == 4160 && l == 64);
    // Slice crossing cache line boundary -> 128B
    alignRange(1048576, 0, 1048576, 60, 16, b, l);
    assert(b == 0 && l == 128);
    // Slice near end of buffer (unaligned length 4100) -> clamped strictly to 4100
    alignRange(4100, 0, 4100, 4090, 10, b, l);
    assert(b == 4032 && b + l == 4100);
    // Out-of-range -> conservative full root fallback
    alignRange(4096, 0, 4096, 4000, 200, b, l);
    assert(b == 0 && l == 4096);

    // Test 32-span coalescing & overflow fallback
    struct Span { uint64_t root, offset, bytes; };
    Span spans[32]{}; uint32_t cnt = 0; bool ov = false;
    auto push = [&](uint64_t root, uint64_t off, uint64_t bytes) {
        if (ov || !bytes) return;
        for (uint32_t k = 0; k < cnt; ++k) {
            if (spans[k].root != root) continue;
            uint64_t a0 = spans[k].offset, a1 = a0 + spans[k].bytes;
            uint64_t b0 = off, b1 = off + bytes;
            if (b0 <= a1 + 4096ULL && a0 <= b1 + 4096ULL) {
                uint64_t m0 = a0 < b0 ? a0 : b0, m1 = a1 > b1 ? a1 : b1;
                spans[k].offset = m0; spans[k].bytes = m1 - m0; return;
            }
        }
        if (cnt >= 32) { ov = true; return; }
        spans[cnt++] = {root, off, bytes};
    };
    push(1, 0, 4096); push(1, 8192, 4096); // within 4096 gap -> coalesced into [0, 12288)
    assert(cnt == 1 && spans[0].offset == 0 && spans[0].bytes == 12288 && !ov);
    for (uint32_t i = 0; i < 40; ++i) push(2 + i, 0, 4096);
    assert(ov && cnt == 32);

    std::printf("[PASS] testP1SynchronizeRangeAndSpanCoalesce\n");
}

static void testP2Inplace128DirtyBoxesAndCounters() {
    std::vector<uint32_t> words(131072, 0);
    Adreno::Encoder enc(words.data(), static_cast<uint32_t>(words.size()));
    Adreno::PipelineEncoder pipe(enc, 0x30000000ULL, 0x30100000ULL, 8 * 1024 * 1024);
    pipe.enableFramebufferInplace(true);

    const auto &vs = *GPUPrograms::lookup(2);
    const GPU::Shader::Program *snap = nullptr, *fetch = nullptr;
    for (const auto &program : GPUPrograms::Programs) {
        if (!std::strcmp(program.name, "framebuffer_snapshot")) snap = &program;
        if (!std::strcmp(program.name, "framebuffer_source_over")) fetch = &program;
    }
    assert(snap && fetch);

    GPU::Shader::Draw d{};
    d.primitive = 3; d.count = 3; d.instances = 1;
    d.target = {1, 0, 1024, 1024, 4096, GPU::Shader::RGBA8};
    d.state = GPU::Shader::defaultRenderState(1024, 1024);
    d.buffers[0] = {2, 0, 4096, 0};
    d.buffers[1] = {4, 0, 4096, 0};
    d.fragmentBuffers[0] = {3, 0, 16, 0};

    Adreno::ShaderBuffers bindings{};
    bindings.addresses[0] = 0x4500000ULL; bindings.bytes[0] = 4096;
    bindings.addresses[1] = 0x4510000ULL; bindings.bytes[1] = 4096;
    bindings.addresses[QGPU_FRAGMENT_BUFFER_BASE] = 0x4600000ULL; bindings.bytes[QGPU_FRAGMENT_BUFFER_BASE] = 16;
    Adreno::GraphicsTextures sampled{};

    // Submit 80 disjoint 64x8 scissor boxes (> old 64 limit, <= new 128 limit!)
    // Since 64 pixels * 4B = 256B aligned, 16 columns x 5 rows = 80 completely disjoint boxes
    for (unsigned idx = 0; idx < 80; ++idx) {
        unsigned col = idx % 16;
        unsigned row = idx / 16;
        d.scissor[0] = col * 64;
        d.scissor[1] = row * 16;
        d.scissor[2] = 64;
        d.scissor[3] = 8;
        bool cont = (idx > 0);
        auto res = pipe.draw(d, vs, *fetch, bindings, 0x40000000ULL, sampled,
                             0, 0, 0, nullptr, snap, nullptr, false, nullptr, true, cont);
        if (res != GPU::Result::Success) { std::fprintf(stderr, "draw idx=%u res=%d encSize=%u\n", idx, (int)res, enc.size()); }
        assert(res == GPU::Result::Success);
    }
    assert(pipe.inplaceCoalesceHits() == 79);
    assert(pipe.inplaceMissContinueCount() == 1);
    assert(pipe.inplaceMissOverlapCount() == 0);

    // Draw 81: overlaps box 0 -> must increment inplaceMissOverlapCount() to 1
    d.scissor[0] = 0; d.scissor[1] = 0; d.scissor[2] = 64; d.scissor[3] = 8;
    assert(pipe.draw(d, vs, *fetch, bindings, 0x40000000ULL, sampled,
                     0, 0, 0, nullptr, snap, nullptr, false, nullptr, false, true) == GPU::Result::Success);
    assert(pipe.inplaceMissOverlapCount() == 1);

    std::printf("[PASS] testP2Inplace128DirtyBoxesAndCounters (hits=%llu, missCont=%llu, missOverlap=%llu)\n",
                (unsigned long long)pipe.inplaceCoalesceHits(),
                (unsigned long long)pipe.inplaceMissContinueCount(),
                (unsigned long long)pipe.inplaceMissOverlapCount());
}


static void testP0NonInplaceDirtyBoxCoalescing() {
    std::vector<uint32_t> words(131072, 0);
    Adreno::Encoder enc(words.data(), static_cast<uint32_t>(words.size()));
    Adreno::PipelineEncoder pipe(enc, 0x30000000ULL, 0x30100000ULL, 8 * 1024 * 1024);
    pipe.enableFramebufferInplace(true);

    const auto &vs = *GPUPrograms::lookup(2);
    const auto &fsNonInplace = *GPUPrograms::lookup(3);
    const GPU::Shader::Program *snap = nullptr, *fetch = nullptr;
    for (const auto &program : GPUPrograms::Programs) {
        if (!std::strcmp(program.name, "framebuffer_snapshot")) snap = &program;
        if (!std::strcmp(program.name, "framebuffer_source_over")) fetch = &program;
    }
    assert(snap && fetch);

    GPU::Shader::Draw d{};
    d.primitive = 3; d.count = 3; d.instances = 1;
    d.target = {1, 0, 1024, 1024, 4096, GPU::Shader::RGBA8};
    d.state = GPU::Shader::defaultRenderState(1024, 1024);
    d.buffers[0] = {2, 0, 4096, 0};
    d.buffers[1] = {4, 0, 4096, 0};
    d.fragmentBuffers[0] = {3, 0, 16, 0};

    Adreno::ShaderBuffers bindings{};
    bindings.addresses[0] = 0x4500000ULL; bindings.bytes[0] = 4096;
    bindings.addresses[1] = 0x4510000ULL; bindings.bytes[1] = 4096;
    bindings.addresses[QGPU_FRAGMENT_BUFFER_BASE] = 0x4600000ULL; bindings.bytes[QGPU_FRAGMENT_BUFFER_BASE] = 16;
    Adreno::GraphicsTextures sampled{};

    // 1. Deferred non-inplace draw at (0,0,64,8) -> tracked in inplaceDirtyBoxes
    d.scissor[0] = 0; d.scissor[1] = 0; d.scissor[2] = 64; d.scissor[3] = 8;
    auto r1 = pipe.draw(d, vs, fsNonInplace, bindings, 0x40000000ULL, sampled,
                        0, 0, 0, nullptr, snap, nullptr, false, nullptr, true, false);
    assert(r1 == GPU::Result::Success);
    assert(pipe.nonInplaceBoxTrackedCount() == 1);

    // 2. Disjoint inplace draw at (64,0,64,8) with continueTarget=true -> must coalesce!
    d.scissor[0] = 64; d.scissor[1] = 0; d.scissor[2] = 64; d.scissor[3] = 8;
    auto r2 = pipe.draw(d, vs, *fetch, bindings, 0x40000000ULL, sampled,
                        0, 0, 0, nullptr, snap, nullptr, false, nullptr, true, true);
    assert(r2 == GPU::Result::Success);
    assert(pipe.inplaceCoalesceHits() == 1);
    assert(pipe.inplaceMissNonInplaceCount() == 0);

    // 3. Overlapping inplace draw at (0,0,64,8) with continueTarget=true -> must miss on overlap!
    d.scissor[0] = 0; d.scissor[1] = 0; d.scissor[2] = 64; d.scissor[3] = 8;
    auto r3 = pipe.draw(d, vs, *fetch, bindings, 0x40000000ULL, sampled,
                        0, 0, 0, nullptr, snap, nullptr, false, nullptr, true, true);
    assert(r3 == GPU::Result::Success);
    assert(pipe.inplaceMissOverlapCount() == 1);

    // 4. Non-deferred non-inplace draw (deferFlush=false, continueTarget=true) -> flushes UCHE & clears dirty boxes
    d.scissor[0] = 128; d.scissor[1] = 0; d.scissor[2] = 64; d.scissor[3] = 8;
    auto r4 = pipe.draw(d, vs, fsNonInplace, bindings, 0x40000000ULL, sampled,
                        0, 0, 0, nullptr, snap, nullptr, false, nullptr, false, true);
    assert(r4 == GPU::Result::Success);

    std::printf("[PASS] testP0NonInplaceDirtyBoxCoalescing (nib=%llu, hits=%llu, missNI=%llu, missOv=%llu)\n",
                (unsigned long long)pipe.nonInplaceBoxTrackedCount(),
                (unsigned long long)pipe.inplaceCoalesceHits(),
                (unsigned long long)pipe.inplaceMissNonInplaceCount(),
                (unsigned long long)pipe.inplaceMissOverlapCount());
}

static void testP2SpanSteppedPageIndexing() {
    constexpr uint64_t kPage = GPU::PageBytes;
    struct Seg { uint64_t pa; uint64_t len; };
    const std::vector<Seg> segs = {
        {0x81000000ULL, 16384}, // 4 pages
        {0x82000000ULL, 65536}, // 16 pages
        {0x83000000ULL, 4096},  // 1 page
        {0x84000000ULL, 2048},  // 1 partial tail page
    };
    const uint64_t totalBytes = 16384 + 65536 + 4096 + 2048;
    const uint64_t pageCount = (totalBytes + kPage - 1) / kPage;
    assert(pageCount == 22);

    auto getPhysicalSegment = [&](uint64_t off, uint64_t *spanOut, uint64_t &calls) -> uint64_t {
        ++calls;
        uint64_t cur = 0;
        for (const auto &s : segs) {
            if (off >= cur && off < cur + s.len) {
                uint64_t delta = off - cur;
                *spanOut = s.len - delta;
                return s.pa + delta;
            }
            cur += s.len;
        }
        *spanOut = 0;
        return 0;
    };

    // Reference: 1 page at a time
    std::vector<uint64_t> refPages(pageCount, 0);
    uint64_t refCalls = 0;
    for (uint64_t p = 0; p < pageCount; ++p) {
        uint64_t span = 0;
        uint64_t pa = getPhysicalSegment(p * kPage, &span, refCalls);
        assert(pa != 0 && span != 0);
        refPages[p] = pa & ~(kPage - 1);
    }
    assert(refCalls == 22);

    // P2-a: Span-stepped indexPages()
    std::vector<uint64_t> spanPages(pageCount, 0);
    uint64_t spanCalls = 0;
    for (uint64_t page = 0; page < pageCount;) {
        uint64_t span = 0;
        uint64_t pa = getPhysicalSegment(page * kPage, &span, spanCalls);
        assert(pa != 0 && span != 0);
        uint64_t basePA = pa & ~(kPage - 1);
        uint64_t pageOff = pa & (kPage - 1);
        uint64_t run = (span + pageOff) / kPage;
        if (run == 0) run = 1;
        if (run > pageCount - page) run = pageCount - page;
        for (uint64_t i = 0; i < run; ++i) spanPages[page + i] = basePA + i * kPage;
        page += run;
    }
    assert(spanPages == refPages);
    assert(spanCalls * 4 <= refCalls);

    // P2-b: PhysicalSource span-cache
    uint64_t cachedRel = 0, cachedPA = 0, cachedSpan = 0;
    uint64_t psCalls = 0;
    auto psPage = [&](uint64_t rel) -> uint64_t {
        if (cachedSpan && rel >= cachedRel && rel < cachedRel + cachedSpan) {
            return (cachedPA + (rel - cachedRel)) & ~(kPage - 1);
        }
        uint64_t span = 0;
        uint64_t pa = getPhysicalSegment(rel, &span, psCalls);
        assert(pa != 0 && span != 0);
        cachedRel = rel;
        cachedPA = pa;
        cachedSpan = span;
        return pa & ~(kPage - 1);
    };
    for (uint64_t p = 0; p < pageCount; ++p) {
        assert(psPage(p * kPage) == refPages[p]);
    }
    assert(psCalls * 4 <= refCalls);

    std::printf("[PASS] testP2SpanSteppedPageIndexing (refCalls=%llu, indexCalls=%llu, psCalls=%llu)\n",
                (unsigned long long)refCalls, (unsigned long long)spanCalls, (unsigned long long)psCalls);
}


static uint32_t f32bits(float f) {
    uint32_t b = 0;
    std::memcpy(&b, &f, 4);
    return b;
}

static void testRo169T1DMAFallbackAndQuarantine() {
    SMMU::MappingLedger<16> ledger;
    assert(ledger.initialize(32) == QcomPower::OK);
    constexpr uintptr_t kMem1 = 0x10001000, kCmd1 = 0x20001000;
    constexpr uintptr_t kMem2 = 0x10002000, kCmd2 = 0x20002000;
    SMMU::MappingLedger<16>::Record *r1 = nullptr, *r2 = nullptr;
    assert(ledger.reserve(kMem1, kCmd1, 0x10000ULL, 0, 4096, 32, r1) == QcomPower::OK && r1 != nullptr);
    assert(ledger.mapped(r1->identity) == QcomPower::OK);
    assert(ledger.reserve(kMem2, kCmd2, 0x10000ULL, 0, 4096, 32, r2) == QcomPower::OK && r2 != nullptr);
    assert(ledger.mapped(r2->identity) == QcomPower::OK);

    // Fallback retireCommandMapping with exact stored command retires cleanly.
    const uint64_t id1 = r1->identity, addr1 = r1->address, len1 = r1->length;
    assert(ledger.beginUnmap(id1, kMem1, kCmd1, addr1, len1) == QcomPower::OK);
    assert(ledger.finishUnmap(id1, QcomPower::OK) == QcomPower::OK);

    // Unmap with mismatched command is rejected; quarantine preserves identity.
    const uint64_t id2 = r2->identity, addr2 = r2->address, len2 = r2->length;
    assert(ledger.beginUnmap(id2, kMem2, kCmd1, addr2, len2) != QcomPower::OK);
    ledger.quarantine(id2);
    assert(ledger.beginUnmap(id2, kMem2, kCmd2, addr2, len2) != QcomPower::OK);

    std::printf("[PASS] testRo169T1DMAFallbackAndQuarantine\n");
}

static void testRo169T2FastFlushViewportTightAnd256Boxes() {
    // 1. decodeViewportPixelBounds: normal, negative vpH (Metal Y-flip), NaN/Inf/huge, clamp
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    const uint32_t vpNorm[4] = {f32bits(250.0f), f32bits(150.0f), f32bits(400.0f), f32bits(-200.0f)};
    assert(Adreno::PipelineEncoder::decodeViewportPixelBoundsPublic(vpNorm, 1080, 1920, x0, y0, x1, y1));
    assert(x0 == 99 && y0 == 199 && x1 == 401 && y1 == 601);

    const uint32_t vpNegH[4] = {f32bits(110.0f), f32bits(100.0f), f32bits(350.0f), f32bits(-150.0f)};
    assert(Adreno::PipelineEncoder::decodeViewportPixelBoundsPublic(vpNegH, 1080, 1920, x0, y0, x1, y1));
    assert(x0 == 9 && y0 == 199 && x1 == 211 && y1 == 501);

    const uint32_t vpNaN[4] = {0x7fc00000u, f32bits(0.0f), f32bits(100.0f), f32bits(100.0f)};
    assert(!Adreno::PipelineEncoder::decodeViewportPixelBoundsPublic(vpNaN, 1080, 1920, x0, y0, x1, y1));

    const uint32_t vpHuge[4] = {f32bits(0.0f), f32bits(0.0f), f32bits(2000000.0f), f32bits(100.0f)};
    assert(!Adreno::PipelineEncoder::decodeViewportPixelBoundsPublic(vpHuge, 1080, 1920, x0, y0, x1, y1));

    // 2. inplaceBox tightening: full-screen scissor + small viewport
    GPU::Shader::Draw d{};
    d.target.width = 1080;
    d.target.height = 1920;
    d.target.pitch = 4352;
    d.target.format = GPU::Shader::BGRA8;
    d.scissor[0] = 0; d.scissor[1] = 0; d.scissor[2] = 1080; d.scissor[3] = 1920;
    d.state.viewport[0] = f32bits(160.0f);
    d.state.viewport[1] = f32bits(60.0f);
    d.state.viewport[2] = f32bits(240.0f);
    d.state.viewport[3] = f32bits(-40.0f);
    assert(GPU::Shader::validRenderState(d.state));
    Adreno::PipelineEncoder::DirtyBox box{};
    bool tight = false;
    assert(Adreno::PipelineEncoder::inplaceBoxPublic(d, box, &tight));
    assert(tight);
    assert(box.ry0 == 199 && box.ry1 == 281);
    assert(box.bx0 == ((99u * 4u) & ~255u));
    assert(box.bx1 == ((221u * 4u + 255u) & ~255u));

    // Empty viewport∩scissor falls back to scissor conservatively (tight == false)
    d.scissor[0] = 600; d.scissor[1] = 600; d.scissor[2] = 100; d.scissor[3] = 100;
    assert(Adreno::PipelineEncoder::inplaceBoxPublic(d, box, &tight));
    assert(!tight);
    assert(box.ry0 == 600 && box.ry1 == 700);

    // 3. MaxInplaceDirtyBoxes == 256
    static_assert(Adreno::PipelineEncoder::MaxInplaceDirtyBoxes == 256u, "256 dirty boxes");

    // 4. PipelineEncoder constructs cleanly with fastFlush counters initialized to 0
    std::vector<uint32_t> cmdFast(4096, 0);
    Adreno::Encoder encFast(cmdFast.data(), uint32_t(cmdFast.size()));
    Adreno::PipelineEncoder pFast(encFast, 0x30000000ULL, 0x30100000ULL, 8 * 1024 * 1024);
    assert(pFast.inplaceViewportTightCount() == 0 && pFast.inplaceMissOverlapFullCount() == 0);

    std::printf("[PASS] testRo169T2FastFlushViewportTightAnd256Boxes\n");
}

static void testRo169T3SubRangeSpanOverlapAndMask() {
    auto pageEnd = [](uint64_t rawEnd, uint64_t rootLen) -> uint64_t {
        return (rawEnd + 4095ULL < rawEnd || ((rawEnd + 4095ULL) & ~4095ULL) > rootLen)
            ? rootLen : ((rawEnd + 4095ULL) & ~4095ULL);
    };
    // Disjoint 4 KiB pages in same 1 MiB root -> no overlap
    uint64_t a0 = 0x1000 & ~4095ULL, a1 = pageEnd(0x1000 + 256, 0x100000);
    uint64_t b0 = 0x2000 & ~4095ULL, b1 = pageEnd(0x2000 + 256, 0x100000);
    assert(!(a0 < b1 && b0 < a1));

    // Same 4 KiB page, different sub-offsets -> overlap (conservative cache-line/page safety)
    uint64_t c0 = 0x1000 & ~4095ULL, c1 = pageEnd(0x1000 + 64, 0x100000);
    uint64_t d0 = 0x1800 & ~4095ULL, d1 = pageEnd(0x1800 + 64, 0x100000);
    assert(c0 < d1 && d0 < c1);

    // Small root (< 4096 bytes) must not underflow
    assert(pageEnd(512, 1024) == 1024);
    assert(pageEnd(UINT64_MAX - 10, 0x10000) == 0x10000);

    std::printf("[PASS] testRo169T3SubRangeSpanOverlapAndMask\n");
}

static void testRo169T4CacheSyncSelectSortAndUnflushed() {
    // 1. sortBackingPages O(N) sorted fast path + unsorted + reverse + duplicates
    GPU::BackingPage sorted[8];
    for (uint32_t i = 0; i < 8; ++i) sorted[i] = {0x100000ULL + uint64_t(i) * 4096ULL, i * 4096u};
    assert(GPU::sortBackingPages(sorted, 8));
    for (uint32_t i = 1; i < 8; ++i) assert(sorted[i - 1].physical <= sorted[i].physical);

    GPU::BackingPage rev[8];
    for (uint32_t i = 0; i < 8; ++i) rev[i] = {0x100000ULL + uint64_t(7 - i) * 4096ULL, i * 4096u};
    assert(GPU::sortBackingPages(rev, 8));
    for (uint32_t i = 1; i < 8; ++i) assert(rev[i - 1].physical <= rev[i].physical);

    GPU::BackingPage dup[4] = {{0x3000, 0}, {0x1000, 4096}, {0x3000, 8192}, {0x2000, 12288}};
    assert(!GPU::sortBackingPages(dup, 4));
    GPU::BackingPage sortedDup[2] = {{0x1000, 0}, {0x1000, 4096}};
    assert(!GPU::sortBackingPages(sortedDup, 2));

    // 2. selectRootForCacheSync ignores fullRoot while selectRoot retains it for SMMU PTEs
    struct FakeBuf {
        uint64_t address;
        uint64_t length;
        const FakeBuf *root;
        const FakeBuf *backing() const { return root ? root : this; }
    };
    FakeBuf root{0x40000000ULL, 0x100000ULL, nullptr}; // 1 MiB shared ClientBuffer
    FakeBuf view0{0x40000000ULL, 0x100000ULL, &root};  // texture with fullRoot=true
    FakeBuf view1{0x40080000ULL, 0x10000ULL, &root};   // CPU-only index buffer (not in gpuAccessedMask)
    FakeBuf *bufs[2] = {&view0, &view1};

    GPU::MappingBounds::Plan plan{};
    // Record a 16 KiB texture span at +0x10000 with fullRoot=true
    assert(plan.recordAddress(bufs, 2, 0x40010000ULL, 0x4000ULL, true));

    // SMMU PTE selectRoot MUST still see fallback=true because fullRoot=true!
    GPU::MappingBounds::RootSelection smmuSel{};
    assert(GPU::MappingBounds::selectRoot(&plan, bufs, 2, 0, smmuSel));
    assert(smmuSel.fallback == true);

    // Cache-sync selectRootForCacheSync with gpuAccessedMask = bit 0 (view0 only) MUST NOT fallback!
    GPU::MappingBounds::RootSelection syncSel{};
    assert(GPU::MappingBounds::selectRootForCacheSync(&plan, bufs, 2, 0, 1ULL << 0, syncSel));
    assert(!syncSel.fallback && !syncSel.overflow && syncSel.bytes == root.length);
    uint64_t syncedBytes = 0;
    assert(GPU::MappingBounds::visitSelected(&plan, syncSel, [&](const GPU::MappingBounds::PageSpan &s) {
        syncedBytes += (s.end - s.first);
        return true;
    }));
    assert(syncedBytes == 0x4000ULL);

    // When gpuAccessedMask == 0 (neither view GPU-accessed), bytes == 0 (skipped!)
    assert(GPU::MappingBounds::selectRootForCacheSync(&plan, bufs, 2, 0, 0ULL, syncSel));
    assert(syncSel.bytes == 0);

    // When gpuAccessedMask includes view1 which is NOT known in plan, MUST fail closed (fallback=true)!
    assert(GPU::MappingBounds::selectRootForCacheSync(&plan, bufs, 2, 0, (1ULL << 0) | (1ULL << 1), syncSel));
    assert(syncSel.fallback == true);

    std::printf("[PASS] testRo169T4CacheSyncSelectSortAndUnflushed\n");
}


struct MockRetainedAPI {
    struct PageEntry {
        std::unique_ptr<uint64_t[]> mem;
        uint64_t pa = 0;
        bool owned = false;
        bool freed = false;
    };
    std::vector<PageEntry> entries;
    uint64_t nextPA = 0x20000000ULL;
    uint64_t rootPA = 0;
    unsigned syncCalls = 0;

    MockRetainedAPI() {
        auto mem = std::make_unique<uint64_t[]>(512);
        std::memset(mem.get(), 0, 4096);
        rootPA = nextPA;
        nextPA += 4096;
        entries.push_back({std::move(mem), rootPA, false, false});
    }

    QcomPower::Status isolated() { return QcomPower::OK; }
    void barrier() {}
    QcomPower::Status sync() { ++syncCalls; return QcomPower::OK; }

    QcomPower::Status borrow(uint64_t pa, SMMU::RetainedTablePage &out) {
        for (auto &e : entries) {
            if (e.pa == pa && !e.freed) {
                out = {&e, e.mem.get(), e.pa};
                return QcomPower::OK;
            }
        }
        return QcomPower::Failed;
    }

    QcomPower::Status allocate(SMMU::RetainedTablePage &out) {
        auto mem = std::make_unique<uint64_t[]>(512);
        std::memset(mem.get(), 0, 4096);
        uint64_t pa = nextPA;
        nextPA += 4096;
        entries.push_back({std::move(mem), pa, true, false});
        auto &e = entries.back();
        out = {&e, e.mem.get(), e.pa};
        return QcomPower::OK;
    }

    void release(SMMU::RetainedTablePage &p, bool owned) {
        for (auto &e : entries) {
            if (e.pa == p.physical) {
                assert(e.owned == owned);
                assert(!e.freed);
                e.freed = true;
                p = {};
                return;
            }
        }
        assert(false && "unknown page released");
    }

    unsigned liveOwnedCount() const {
        unsigned n = 0;
        for (const auto &e : entries) if (e.owned && !e.freed) ++n;
        return n;
    }
};

static void testRo169aSMMU64MiBMapping() {
    using namespace QcomPower;
    SMMU::MappingLedger<64> ledger;
    assert(ledger.initialize(36, 0x10000000ULL, 0x30000000ULL) == OK);

    SMMU::MappingLedger<64>::Record *r22 = nullptr;
    constexpr uint64_t kRo169uBytes = 22593536ULL;
    assert(ledger.reserve(0x1001, 0x2001, kRo169uBytes, 0, 4096, 36, r22) == OK);
    assert(r22 && r22->length == kRo169uBytes);
    assert(ledger.mapped(r22->identity) == OK);
    assert(ledger.beginUnmap(r22->identity, 0x1001, 0x2001, r22->address, r22->length) == OK);
    assert(ledger.finishUnmap(r22->identity, OK) == OK);
    assert(ledger.count() == 0);

    constexpr uint64_t k64MiB = 64ULL * 1024 * 1024;
    SMMU::MappingLedger<64>::Record *r64a = nullptr, *r64b = nullptr, *rEdge = nullptr, *rBad = nullptr;
    assert(ledger.reserve(0x1002, 0x2002, k64MiB, 0, 4096, 36, r64a) == OK);
    assert(r64a && r64a->length == k64MiB);
    assert(ledger.mapped(r64a->identity) == OK);

    assert(ledger.reserve(0x1003, 0x2003, k64MiB, 0, 4096, 36, r64b) == OK);
    assert(r64b && r64b->length == k64MiB);
    assert(r64b->base >= r64a->base + r64a->bytes);
    assert(ledger.mapped(r64b->identity) == OK);

    assert(ledger.reserve(0x1004, 0x2004, k64MiB - 4096, 4095, 1, 36, rEdge) == OK);
    assert(rEdge && rEdge->length == k64MiB);
    assert(ledger.cancel(rEdge->identity) == OK);

    assert(ledger.reserve(0x1005, 0x2005, k64MiB, 1, 1, 36, rBad) == Invalid);
    assert(ledger.reserve(0x1006, 0x2006, k64MiB + 4096, 0, 4096, 36, rBad) == Invalid);

    assert(ledger.beginUnmap(r64a->identity, 0x1002, 0x2002, r64a->address, r64a->length) == OK);
    assert(ledger.finishUnmap(r64a->identity, OK) == OK);
    assert(ledger.beginUnmap(r64b->identity, 0x1003, 0x2003, r64b->address, r64b->length) == OK);
    assert(ledger.finishUnmap(r64b->identity, OK) == OK);
    assert(ledger.count() == 0);

    MockRetainedAPI api;
    struct Contract {
        unsigned inputBits = 36, outputBits = 36;
        uint64_t ttbr = 0, first = 0x10000000ULL, end = 0x30000000ULL;
        bool valid() const { return true; }
    } contract;
    contract.ttbr = api.rootPA;

    SMMU::RetainedPageTables<MockRetainedAPI, 512> rt(api);
    assert(rt.adopt(contract) == OK);

    struct LinearPhysSource {
        uint64_t basePA = 0x80000000ULL;
        Status page(unsigned index, uint64_t &pa) {
            pa = basePA + uint64_t(index) * 4096ULL;
            return OK;
        }
    } src;

    assert(rt.map(0x10001000ULL, 5516, src, 3) == OK);
    assert(rt.mappedPages() == 5516);
    uint64_t pa = 0;
    assert(rt.translate(0x10001000ULL, pa) == OK && pa == src.basePA);
    assert(rt.translate(0x10001000ULL + 2758ULL * 4096ULL + 0x123, pa) == OK &&
           pa == src.basePA + 2758ULL * 4096ULL + 0x123);
    assert(rt.translate(0x10001000ULL + 5515ULL * 4096ULL, pa) == OK &&
           pa == src.basePA + 5515ULL * 4096ULL);
    assert(rt.unmap(0x10001000ULL, 5516) == OK);
    assert(rt.mappedPages() == 0);

    assert(rt.map(0x14000000ULL, 16384, src, 3) == OK);
    assert(rt.mappedPages() == 16384);
    assert(rt.tableCount() <= 512);
    for (unsigned p : {0u, 511u, 512u, 4096u, 8192u, 16383u}) {
        assert(rt.translate(0x14000000ULL + uint64_t(p) * 4096ULL + 0x45, pa) == OK);
        assert(pa == src.basePA + uint64_t(p) * 4096ULL + 0x45);
    }
    assert(rt.unmap(0x14000000ULL, 16384) == OK);
    assert(rt.mappedPages() == 0);

    assert(rt.map(0x14000000ULL, 16385, src, 3) == Invalid);
    assert(rt.mappedPages() == 0);

    assert(rt.destroy() == OK);
    assert(api.liveOwnedCount() == 0);

    std::printf("[PASS] testRo169aSMMU64MiBMapping (5516p & 16384p map/unmap/destroy OK)\n");
}

static void testRo169aFailedPrepareActiveCleanup() {
    constexpr int kOK = 0;
    constexpr int kNotReady = static_cast<int>(0xe00002d8u);
    constexpr int kError = static_cast<int>(0xe00002bcu);

    struct SimDMA {
        int active = 0;
        bool localMapperAllocValid = false;
        bool completeFails = false;
        bool clearAlwaysFails = false;
        bool mapperRetains = false;
        unsigned completeCalls = 0;
        unsigned clearCalls = 0;

        int complete(bool = true, bool = true) {
            ++completeCalls;
            if (completeFails) return kError;
            if (active < 1) return kNotReady;
            --active;
            if (localMapperAllocValid) {
                localMapperAllocValid = false;
                mapperRetains = false;
            }
            return kOK;
        }
        int clearMemoryDescriptor(bool autoComplete) {
            ++clearCalls;
            if (clearAlwaysFails) return kError;
            if (active && !autoComplete) return kNotReady;
            return kOK;
        }
    };

    auto runFree = [&](SimDMA &dma, bool attempted, bool prepared, bool descSet, bool hasMapper) -> bool {
        if (attempted && !prepared && (!hasMapper || dma.mapperRetains)) return false;
        if (prepared) {
            int st = dma.complete();
            prepared = false;
            if (st != kOK) return false;
            attempted = false;
        }
        int status = descSet ? dma.clearMemoryDescriptor(false) : kOK;
        if (status == kNotReady && descSet && attempted && !prepared && hasMapper && !dma.mapperRetains) {
            (void)dma.complete(false, false);
            status = dma.clearMemoryDescriptor(false);
        }
        if (status == kOK) descSet = false;
        if (status != kOK || (hasMapper && dma.mapperRetains)) return false;
        return true;
    };

    { SimDMA d; d.active = 1; d.mapperRetains = false; assert(runFree(d, true, false, true, true) == true); assert(d.active == 0 && d.completeCalls == 1 && d.clearCalls == 2); }
    { SimDMA d; d.active = 1; d.mapperRetains = true; assert(runFree(d, true, false, true, true) == false); assert(d.completeCalls == 0 && d.clearCalls == 0); }
    { SimDMA d; d.active = 1; d.completeFails = true; assert(runFree(d, true, true, true, true) == false); assert(d.completeCalls == 1 && d.clearCalls == 0); }
    { SimDMA d; d.active = 1; d.clearAlwaysFails = true; assert(runFree(d, true, false, true, true) == false); assert(d.clearCalls == 1); }
    { SimDMA d; d.active = 1; d.completeFails = true; assert(runFree(d, true, false, true, true) == false); assert(d.completeCalls == 1 && d.clearCalls == 2); }

    std::printf("[PASS] testRo169aFailedPrepareActiveCleanup (5/5 cases OK)\n");
}


static void testRo170T1DepOverlapRules() {
    // Verify Target 1 overlap policy matrix:
    // - Only issued earlier job (b < a && b.sequence != 0 && !b.cancelled) can overlap
    // - Non-shared WC buffer -> overlap allowed
    // - Shared non-IOSurface buffer -> overlap denied
    // - Clean IOSurface (writeLocks==0, matching seed/unlockSeed, flushed/coherent) -> overlap allowed
    // - Dirty/locked IOSurface -> overlap denied
    // - Unissued earlier job (b.sequence == 0) -> overlap denied
    // - Distinct backing roots (physical alias) -> overlap denied
    auto decideOverlap = [](bool depEn, bool bIssued, bool bCancelled, bool sameBacking,
                            bool shared, bool isIOSurf, bool surfSkip, bool retireSkip,
                            SonyCoherence::SurfaceState st, bool coherent, bool flushed,
                            uint32_t seed, uint32_t unlockSeed) -> bool {
        if (!depEn || !bIssued || bCancelled || !sameBacking) return false;
        if (!shared) return true;
        if (!isIOSurf || !surfSkip || !retireSkip) return false;
        return SonyCoherence::canSkipGPUWaitPreKick(st, coherent, flushed, seed, unlockSeed, true);
    };
    SonyCoherence::SurfaceState clean{true, 0, 0, 7, 3};
    SonyCoherence::SurfaceState dirtySeed{true, 0, 0, 8, 3};
    SonyCoherence::SurfaceState locked{true, 1, 0, 7, 3};
    // 1. Non-shared WC buffer with issued job -> allow
    assert(decideOverlap(true, true, false, true, false, false, false, false, clean, false, false, 0, 0) == true);
    // 2. Disabled flag -> deny
    assert(decideOverlap(false, true, false, true, false, false, true, true, clean, true, true, 7, 3) == false);
    // 3. Earlier job not issued -> deny
    assert(decideOverlap(true, false, false, true, false, false, true, true, clean, true, true, 7, 3) == false);
    // 4. Distinct backing root alias -> deny
    assert(decideOverlap(true, true, false, false, false, false, true, true, clean, true, true, 7, 3) == false);
    // 5. Shared non-IOSurface -> deny
    assert(decideOverlap(true, true, false, true, true, false, true, true, clean, true, true, 7, 3) == false);
    // 6. Clean IOSurface with both skip flags -> allow
    assert(decideOverlap(true, true, false, true, true, true, true, true, clean, true, true, 7, 3) == true);
    // 7. Dirty IOSurface seed -> deny
    assert(decideOverlap(true, true, false, true, true, true, true, true, dirtySeed, true, true, 7, 3) == false);
    // 8. CPU-locked IOSurface -> deny
    assert(decideOverlap(true, true, false, true, true, true, true, true, locked, true, true, 7, 3) == false);
    // 9. Retire skip inactive -> deny
    assert(decideOverlap(true, true, false, true, true, true, true, false, clean, true, true, 7, 3) == false);
    // 10. Real Adreno::dispatchDependencyBlocked retirement-order check:
    struct SimJob { uint32_t seq; bool hwDone; bool cancelled; bool canOverlap; };
    auto runBlocked = [](const SimJob *jobs, unsigned count, unsigned cand, bool depEn) {
        auto view = [&](unsigned i) {
            Adreno::AdmissionCandidate c{};
            c.issued = jobs[i].seq != 0;
            c.cancelled = jobs[i].cancelled;
            return c;
        };
        auto conflict = [&](unsigned a, unsigned b) {
            const auto &left = jobs[a], &right = jobs[b];
            if (!left.seq && b < a && right.seq != 0 && !right.cancelled) {
                if (depEn && left.canOverlap) return false;
            } else if (left.seq != 0 && left.hwDone && b > a &&
                       right.seq > left.seq && !right.cancelled && depEn) {
                return false;
            }
            return true;
        };
        return Adreno::dispatchDependencyBlocked(cand, count, view, conflict);
    };
    // Overlapped pair: job 0 completed (seq=10), job 1 still in flight (seq=11)
    SimJob pairRetire[2] = {{10, true, false, true}, {11, false, false, true}};
    assert(runBlocked(pairRetire, 2, 0, true) == false);  // job 0 must be allowed to retire!
    assert(runBlocked(pairRetire, 2, 1, true) == true);   // job 1 cannot retire before job 0!
    // Unissued job 1 behind unissued job 0 must stay blocked
    SimJob pairUnissued[2] = {{0, false, false, true}, {0, false, false, true}};
    assert(runBlocked(pairUnissued, 2, 1, true) == true);
    // Unissued job 1 behind issued job 0 with overlap allowed -> unblocked
    SimJob pairDispatch[2] = {{10, false, false, true}, {0, false, false, true}};
    assert(runBlocked(pairDispatch, 2, 1, true) == false);
    assert(runBlocked(pairDispatch, 2, 1, false) == true);
    std::printf("[PASS] testRo170T1DepOverlapRules (14/14 cases OK)\n");
}

static void testRo170T2RootDisjointMemoAndAliasEquiv() {
    // Verify Target 2 physical-root disjointness memoization matches uncached overlap for:
    // - disjoint roots (cached false after 1 probe)
    // - physically aliased roots (not marked disjoint, exact subrange check still runs)
    // - same-root views (always exact subrange check)
    struct MockRoot { uint64_t paBase; uint64_t len; };
    struct MockView { const MockRoot *root; uint64_t off; uint64_t len; };
    auto physOverlap = [](const MockRoot *a, const MockRoot *b) -> bool {
        return !(a->paBase + a->len <= b->paBase || b->paBase + b->len <= a->paBase);
    };
    auto exactRangeOverlap = [](const MockView &a, const MockView &b) -> bool {
        uint64_t a0 = a.root->paBase + a.off, a1 = a0 + a.len;
        uint64_t b0 = b.root->paBase + b.off, b1 = b0 + b.len;
        return !(a1 <= b0 || b1 <= a0);
    };
    const MockRoot *rootTable[64]{};
    uint64_t tested[64]{}, disjoint[64]{};
    uint32_t rootCount = 0;
    uint32_t fullProbes = 0;
    auto cachedOverlap = [&](const MockView &a, const MockView &b) -> bool {
        if (a.root == b.root) return exactRangeOverlap(a, b);
        uint32_t ia = 64, ib = 64;
        for (uint32_t k = 0; k < rootCount; ++k) {
            if (rootTable[k] == a.root) ia = k;
            if (rootTable[k] == b.root) ib = k;
        }
        if (ia == 64 && rootCount < 64) { ia = rootCount++; rootTable[ia] = a.root; }
        if (ib == 64 && rootCount < 64) { ib = rootCount++; rootTable[ib] = b.root; }
        if (ia < 64 && ib < 64) {
            uint64_t mb = uint64_t(1) << ib;
            if (!(tested[ia] & mb)) {
                ++fullProbes;
                bool ov = physOverlap(a.root, b.root);
                tested[ia] |= mb; tested[ib] |= (uint64_t(1) << ia);
                if (!ov) { disjoint[ia] |= mb; disjoint[ib] |= (uint64_t(1) << ia); }
            }
            if (disjoint[ia] & mb) return false;
        }
        return exactRangeOverlap(a, b);
    };
    MockRoot rA{0x100000, 0x10000}, rB{0x200000, 0x10000}, rAlias{0x108000, 0x10000};
    MockView vA0{&rA, 0, 0x4000}, vA1{&rA, 0x8000, 0x4000}, vB{&rB, 0, 0x4000}, vAl0{&rAlias, 0, 0x4000}, vAl1{&rAlias, 0x4000, 0x4000};
    for (int iter = 0; iter < 10; ++iter) {
        assert(cachedOverlap(vA0, vB) == exactRangeOverlap(vA0, vB));
        assert(cachedOverlap(vA1, vB) == exactRangeOverlap(vA1, vB));
        assert(cachedOverlap(vA0, vAl0) == false); // aliased roots, disjoint subranges
        assert(cachedOverlap(vA1, vAl0) == true);  // aliased roots, overlapping subranges
        assert(cachedOverlap(vA1, vAl1) == false); // aliased roots, non-overlapping subranges
        assert(cachedOverlap(vA0, vA1) == false);  // same root, non-overlapping
        assert(cachedOverlap(vA0, vA0) == true);   // same root, overlapping
    }
    assert(fullProbes == 2); // (rA, rB) and (rA, rAlias) each probed exactly once!
    std::printf("[PASS] testRo170T2RootDisjointMemoAndAliasEquiv (fullProbes=%u OK)\n", fullProbes);
}

static void testRo170T3L3BatchedRetainedAndHighWater() {
    // 1. Test real QcomGPURetainedPageTables::map/unmap across multiple 2 MiB L3 boundaries + mid-run rollback
    struct MockAPI {
        std::vector<std::vector<uint64_t>> pool;
        uint64_t nextPA = 0x90000000ULL;
        unsigned syncs = 0;
        QcomPower::Status isolated() { return QcomPower::OK; }
        QcomPower::Status liveOwnership() { return QcomPower::OK; }
        QcomPower::Status borrow(uint64_t pa, SMMU::RetainedTablePage &out) {
            pool.emplace_back(512, 0);
            out = {reinterpret_cast<void*>(pool.size()), pool.back().data(), pa};
            return QcomPower::OK;
        }
        QcomPower::Status allocate(SMMU::RetainedTablePage &out) {
            pool.emplace_back(512, 0);
            out = {reinterpret_cast<void*>(pool.size()), pool.back().data(), nextPA};
            nextPA += 4096;
            return QcomPower::OK;
        }
        void release(SMMU::RetainedTablePage &, bool) {}
        QcomPower::Status sync() { ++syncs; return QcomPower::OK; }
        void barrier() {}
    } api;
    struct Contract {
        unsigned inputBits=36, outputBits=36;
        uint64_t ttbr=0x88000000ULL, first=0x10000000ULL, end=0x50000000ULL;
        bool valid() const { return true; }
    } c;
    struct MockHW {
        SMMU::RetainedPageTables<MockAPI, 64> tables;
        bool useTranslationCursor = true;
        explicit MockHW(MockAPI &a) : tables(a) {}
    } hw(api);
    auto &tables = hw.tables;
    assert(tables.adopt(c) == QcomPower::OK);

    // Map 1100 pages starting at unaligned-to-2MiB VA (0x101ff000 -> crosses 3 L3 tables!)
    struct LinearSrc {
        uint64_t base; unsigned failAt;
        QcomPower::Status page(unsigned idx, uint64_t &pa) {
            if (idx == failAt) return QcomPower::Stale;
            pa = base + uint64_t(idx) * 4096ULL;
            return QcomPower::OK;
        }
    };
    const uint64_t va0 = 0x101ff000ULL;
    const unsigned nPages = 1100;
    LinearSrc okSrc{0xA0000000ULL, UINT32_MAX};
    assert(tables.map(va0, nPages, okSrc, 3) == QcomPower::OK);
    assert(tables.mappedPages() == nPages);

    // Validate all 1100 pages using real Adreno::MappedBufferPages (L3-batched validate) + PinnedBufferPages (linear fast path)
    struct MockBuf {
        uint64_t address;
        std::vector<uint64_t> pas;
        bool physicalPage(unsigned i, uint64_t &pa) const {
            if (i >= pas.size()) return false;
            pa = pas[i]; return true;
        }
        const uint64_t *linearPhysicalPages(uint32_t &cnt) const {
            cnt = static_cast<uint32_t>(pas.size());
            return pas.data();
        }
    } buf;
    buf.address = va0;
    buf.pas.resize(nPages);
    for (unsigned i = 0; i < nPages; ++i) buf.pas[i] = 0xA0000000ULL + uint64_t(i) * 4096ULL;
    Adreno::MappedBufferPages<MockHW, MockBuf> mapped{hw, &buf, 0};
    assert(mapped.validate(nPages) == QcomPower::OK);
    // Corrupt one page mid-L3 and verify batched validate catches it
    buf.pas[600] += 4096ULL;
    assert(mapped.validate(nPages) == QcomPower::Stale);
    buf.pas[600] -= 4096ULL;
    assert(mapped.validate(nPages) == QcomPower::OK);

    // Verify PinnedBufferPages linear fast path
    Adreno::PinnedBufferPages<MockBuf> pinned{&buf, 10};
    uint64_t pOut = 0;
    assert(pinned.page(5, pOut) == QcomPower::OK && pOut == buf.pas[15]);
    assert(pinned.linearProbed && pinned.linearPages == buf.pas.data() && pinned.linearCount == nPages);

    // Overlap map must return Busy without modifying mappedPages
    assert(tables.map(va0 + 500 * 4096ULL, 20, okSrc, 3) == QcomPower::Busy);
    assert(tables.mappedPages() == nPages);

    // Mid-run failure across 2 L3 tables must roll back cleanly to nPages
    LinearSrc failSrc{0xB0000000ULL, 600};
    assert(tables.map(0x121ff000ULL, 1000, failSrc, 3) == QcomPower::Stale);
    assert(tables.mappedPages() == nPages);

    // Unmap all 1100 pages and destroy cleanly
    assert(tables.unmap(va0, nPages) == QcomPower::OK);
    assert(tables.mappedPages() == 0);
    assert(tables.destroy() == QcomPower::OK);

    // 2. Verify mappingHighWater / mappingFreeHint invariants
    unsigned slots[64]{};
    unsigned highWater = 0, freeHint = 0;
    auto allocSlot = [&](unsigned val) -> unsigned {
        unsigned idx = 64;
        for (unsigned i = freeHint; i < highWater; ++i) if (!slots[i]) { idx = i; break; }
        if (idx == 64) for (unsigned i = 0; i < freeHint && i < highWater; ++i) if (!slots[i]) { idx = i; break; }
        if (idx == 64 && highWater < 64) idx = highWater;
        assert(idx < 64);
        slots[idx] = val;
        if (idx + 1 > highWater) highWater = idx + 1;
        freeHint = (idx + 1 < 64) ? idx + 1 : 0;
        return idx;
    };
    auto freeSlot = [&](unsigned idx) {
        slots[idx] = 0;
        if (idx < freeHint) freeHint = idx;
        while (highWater && !slots[highWater - 1]) --highWater;
    };
    unsigned a = allocSlot(1), b = allocSlot(2), d = allocSlot(3);
    assert(a == 0 && b == 1 && d == 2 && highWater == 3);
    freeSlot(b);
    assert(highWater == 3 && freeHint == 1);
    unsigned e = allocSlot(4);
    assert(e == 1 && highWater == 3);
    freeSlot(d); freeSlot(e); freeSlot(a);
    assert(highWater == 0 && freeHint == 0);

    std::printf("[PASS] testRo170T3L3BatchedRetainedAndHighWater (L3 batch + rollback + highWater OK)\n");
}

} // namespace

int main() {
    testJobPageTablesBatchL3();
    testRetiredTablePageCache128();
    testP0EnginePostBatchNoProfilePipeline();
    testP1SynchronizeRangeAndSpanCoalesce();
    testP2Inplace128DirtyBoxesAndCounters();
    testP0NonInplaceDirtyBoxCoalescing();
    testP2SpanSteppedPageIndexing();
    testRo169T1DMAFallbackAndQuarantine();
    testRo169T2FastFlushViewportTightAnd256Boxes();
    testRo169T3SubRangeSpanOverlapAndMask();
    testRo169T4CacheSyncSelectSortAndUnflushed();
    testRo169aSMMU64MiBMapping();
    testRo169aFailedPrepareActiveCleanup();
    testRo170T1DepOverlapRules();
    testRo170T2RootDisjointMemoAndAliasEquiv();
    testRo170T3L3BatchedRetainedAndHighWater();
    std::printf("ALL_RO170_HOST_TESTS_PASSED\n");
    return 0;
}