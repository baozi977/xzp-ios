
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "GPURenderPass.h"
#include "AdrenoGMEM.h"

// Minimal host mirror of P1b surfaceWaitBlockedOnlyByIssuedSelf algorithm
struct FakeLock { bool busy = false; bool locked = false; };
struct FakeSurface {
    uint8_t pad0[80]{};
    FakeLock *lock = nullptr; // +80
    uint8_t pad1[560 - 88]{};
    void *current = nullptr;  // +560
    void *pad_568 = nullptr;
    void *waiting = nullptr;  // +576
};
struct FakeFence {
    uint8_t pad0[16]{};
    FakeSurface *surface = nullptr; // +16
    uint8_t pad1[8]{};
    uint32_t accelerator = 0; // +32
    uint32_t direction = 0;   // +36
    uint8_t pad2[32]{};
    uint32_t status = 0;      // +72
    uint32_t completed = 0;   // +76
    uint32_t flags = 0;       // +80
    uint32_t pad3 = 0;        // +84
    void *next = nullptr;     // +88
    bool ready = false;
};
struct FakeJob {
    bool issued = false;
    bool accessFailed = false;
    bool hardwareDone = false;
    std::vector<FakeFence *> fences;
};
static bool checkSelfBypass(uint32_t ownAccel, const std::vector<FakeJob> &jobs, const FakeJob &cand) {
    auto readWord = [](const void *b, unsigned at) -> uint32_t { uint32_t v=0; memcpy(&v, (const uint8_t*)b+at, 4); return v; };
    auto readPtr = [](const void *b, unsigned at) -> void* { void *v=nullptr; memcpy(&v, (const uint8_t*)b+at, sizeof(v)); return v; };
    auto isIssuedSelf = [&](void *node) -> bool {
        for (const auto &o : jobs) {
            if (&o == &cand || !o.issued || o.accessFailed || o.hardwareDone) continue;
            for (auto *f : o.fences) if (f == node) return true;
        }
        return false;
    };
    for (auto *own : cand.fences) {
        if (!own) return false;
        if (own->ready) continue;
        if (own->completed) return false;
        auto *surf = (FakeSurface *)readPtr(own, 16);
        if (!surf) return false;
        auto *lk = (FakeLock *)readPtr(surf, 80);
        if (!lk || lk->busy) return false;
        lk->locked = true;
        bool ok = true; unsigned steps = 0;
        for (void *n = readPtr(surf, 560); n && ok; n = readPtr(n, 88))
            if (++steps > 64u || readWord(n, 32) != ownAccel || !isIssuedSelf(n)) ok = false;
        bool sawOwn = false; steps = 0;
        for (void *n = readPtr(surf, 576); n && ok; n = readPtr(n, 88)) {
            if (n == own) { sawOwn = true; break; }
            if (++steps > 64u || readWord(n, 32) != ownAccel || !isIssuedSelf(n)) ok = false;
        }
        lk->locked = false;
        if (!ok) return false;
        if (!sawOwn && !own->ready) return false;
    }
    return true;
}

int main() {
    // 1. P3 GPURenderPass::valid / scratchBytes / rootWords
    GPU::RenderPass::Description p{};
    p.registry = 1; p.version = GPU::RenderPass::Version;
    p.width = 1080; p.height = 1920; p.colorMask = 1;
    p.colors[0].texture.resource = 1;
    p.colors[0].texture.format = GPU::Shader::BGRA8;
    p.colors[0].texture.width = 1080; p.colors[0].texture.height = 1920;
    p.colors[0].texture.pitch = 4352; // 1088 * 4, 64*4 aligned
    p.colors[0].load = GPU::RenderPass::Clear;
    p.colors[0].store = GPU::RenderPass::Store;
    assert(GPU::RenderPass::valid(p));

    GPU::RenderPass::TileLayout tl{};
    assert(GPU::RenderPass::tileLayout(p, tl));
    assert(tl.columns >= 2 && tl.rows >= 1); printf("1080x1920 tile=%ux%u grid=%ux%u\n", tl.width, tl.height, tl.columns, tl.rows);

    const uint32_t scratchEdge = GPU::RenderPass::scratchBytes(p, tl);
    const uint64_t wordsEdge = GPU::RenderPass::rootWords(p, tl, 1u);
    assert(scratchEdge == GPU::PageBytes + tl.pitches[0] * tl.height);

    p.paddingOwnedMask = 1u;
    assert(GPU::RenderPass::valid(p));
    const uint32_t scratchDirect = GPU::RenderPass::scratchBytes(p, tl);
    const uint64_t wordsDirect = GPU::RenderPass::rootWords(p, tl, 1u);
    assert(scratchDirect == GPU::PageBytes);
    assert(wordsDirect + uint64_t(tl.rows) * 160u == wordsEdge);

    // Negative checks
    { auto bad = p; bad.paddingOwnedMask = 2u; assert(!GPU::RenderPass::valid(bad)); }
    { auto bad = p; bad.reserved = 1u; assert(!GPU::RenderPass::valid(bad)); }
    { auto bad = p; bad.colors[0].texture.offset = 64; assert(!GPU::RenderPass::valid(bad)); }

    // 2. P3 AdrenoGMEM encode & encodeCulled edge skip
    std::vector<uint32_t> ib0(Adreno::IBDwords, 0), ib1(Adreno::IBDwords, 0);
    uint64_t addrs[QGPU_COLOR_TARGET_COUNT] = { 0x100000000ULL };
    Adreno::IndirectBuffer child{0x200000000ULL, 16, 0};

    auto pEdge = p; pEdge.paddingOwnedMask = 0;
    Adreno::Encoder e0(ib0.data(), Adreno::IBDwords);
    Adreno::GMEMEncoder g0(e0, 0x300000000ULL, false);
    Adreno::GMEMEncodeStats s0{};
    assert(g0.encode(pEdge, tl, addrs, &child, 1, &s0) == GPU::Result::Success);
    assert(s0.edgeStores == tl.rows && s0.edgeDirectSkips == 0);

    Adreno::Encoder e1(ib1.data(), Adreno::IBDwords);
    Adreno::GMEMEncoder g1(e1, 0x300000000ULL, false);
    Adreno::GMEMEncodeStats s1{};
    assert(g1.encode(p, tl, addrs, &child, 1, &s1) == GPU::Result::Success);
    assert(s1.edgeStores == 0 && s1.edgeDirectSkips == tl.rows);
    assert(e1.size() < e0.size());

    // Culled encode with 1 full-screen slice
    std::vector<uint32_t> ib2(Adreno::IBDwords, 0);
    Adreno::Encoder e2(ib2.data(), Adreno::IBDwords);
    Adreno::GMEMEncoder g2(e2, 0x300000000ULL, false);
    Adreno::GMEMEncodeStats s2{};
    Adreno::GMEMDrawSlice sl{child, 0, 0, 1080, 1920}; 
    assert(g2.encodeCulled(p, tl, addrs, &sl, 1, &s2) == GPU::Result::Success);
    assert(s2.tilesExecuted == tl.columns * tl.rows && s2.edgeStores == 0 && s2.edgeDirectSkips == tl.rows);

    // 3. P1b self-overlap state machine (7 cases)
    FakeLock lk{}; FakeSurface surf{}; surf.lock = &lk;
    FakeFence f1{}, f2{}, fExt{}, fOwn{};
    f1.surface = f2.surface = fExt.surface = fOwn.surface = &surf;
    f1.accelerator = f2.accelerator = fOwn.accelerator = 0x42;
    fExt.accelerator = 0x99; // external display
    // Case A: single issued self in current, own in waiting -> ALLOW
    surf.current = &f1; f1.next = nullptr; surf.waiting = &fOwn; fOwn.next = nullptr;
    std::vector<FakeJob> jobs(2);
    jobs[0] = {true, false, false, {&f1}};
    jobs[1] = {false, false, false, {&fOwn}};
    assert(checkSelfBypass(0x42, jobs, jobs[1]) == true);
    // Case B: two issued self (f1 in current, f2 ahead of own in waiting) -> ALLOW
    f2.next = &fOwn; surf.waiting = &f2;
    jobs.push_back({true, false, false, {&f2}});
    assert(checkSelfBypass(0x42, jobs, jobs[1]) == true);
    // Case C: external in current -> BLOCK
    f1.next = &fExt; fExt.next = nullptr;
    assert(checkSelfBypass(0x42, jobs, jobs[1]) == false);
    f1.next = nullptr;
    // Case D: external interleaved in waiting before own -> BLOCK
    f2.next = &fExt; fExt.next = &fOwn;
    assert(checkSelfBypass(0x42, jobs, jobs[1]) == false);
    f2.next = &fOwn;
    // Case E: unissued self predecessor -> BLOCK
    jobs[2].issued = false;
    assert(checkSelfBypass(0x42, jobs, jobs[1]) == false);
    jobs[2].issued = true;
    // Case F: own fence completed/failed -> BLOCK
    fOwn.completed = 1;
    assert(checkSelfBypass(0x42, jobs, jobs[1]) == false);
    fOwn.completed = 0;
    // Case G: lock busy -> BLOCK
    lk.busy = true;
    assert(checkSelfBypass(0x42, jobs, jobs[1]) == false);
    lk.busy = false;
    assert(checkSelfBypass(0x42, jobs, jobs[1]) == true);

    printf("test_ro174_kernel_opt: ALL PASS (wordsEdge=%llu wordsDirect=%llu e0=%u e1=%u)\n",
        (unsigned long long)wordsEdge, (unsigned long long)wordsDirect, e0.size(), e1.size());
    return 0;
}
