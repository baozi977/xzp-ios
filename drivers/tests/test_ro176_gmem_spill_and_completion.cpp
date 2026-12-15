#include "AdrenoGMEM.h"
#include "AdrenoPipeline.h"
#include "GPUNativeCompletion.h"
#include <cassert>
#include <cstdio>
#include <deque>
#include <vector>

static GPU::Shader::Program makeVS() {
    static const uint32_t code[32] = {};
    GPU::Shader::Program p{};
    p.id = 1; p.stage = GPU::Shader::Vertex; p.code = code; p.codeWords = 32;
    p.instrlen = 1; p.constlen = 4; p.fullRegs = 2; p.halfRegs = 1; p.branchStack = 1;
    p.position = 0; p.bufferMask = 1; p.strides[0] = 16; p.perspective = 252; p.linear = 252; p.centerRHW = 252;
    return p;
}
static GPU::Shader::Program makeFS(uint32_t fbMask, uint32_t sampleMask) {
    static const uint32_t code[32] = {};
    GPU::Shader::Program p{};
    p.id = 2; p.stage = GPU::Shader::Fragment; p.code = code; p.codeWords = 32;
    p.instrlen = 1; p.constlen = 32; p.fullRegs = 2; p.halfRegs = 1; p.branchStack = 1;
    p.colorMask = 1; p.framebufferMask = fbMask; p.sampleMask = sampleMask;
    p.samplerMask = sampleMask; p.implicitSamplerMask = sampleMask;
    p.flags = fbMask ? QGPU_FRAMEBUFFER_TILE_ORIGIN : 0u;
    p.sampleFlags = fbMask ? (QGPU_SAMPLE_EXECUTION | QGPU_SAMPLE_ID) : 0u;
    p.colorRegisters[0] = 0u; p.color = 0u;
    for (unsigned i = 1; i < QGPU_COLOR_TARGET_COUNT; ++i) p.colorRegisters[i] = 252u;
    uint32_t desc = sampleMask;
    for (unsigned i = 0; i < QGPU_COLOR_TARGET_COUNT; ++i)
        if (fbMask & (1u << i)) desc |= 1u << qgpu_framebuffer_slot(sampleMask, 0, fbMask, i);
    p.textureCount = desc ? 32u - __builtin_clz(desc) : 0u;
    p.perspective = 252; p.linear = 252; p.centerRHW = 252;
    return p;
}
struct MockAlloc final : Adreno::IndirectBufferAllocator {
    std::deque<std::vector<uint32_t>> bufs;
    std::vector<Adreno::IndirectBuffer> ibs;
    explicit MockAlloc() { bufs.emplace_back(Adreno::IBDwords, 0u); }
    GPU::Result next(Adreno::Encoder &commands, uint64_t &address) override {
        commands.reserveTail(0);
        if (commands.barrier() != GPU::Result::Success) return GPU::Result::NoResources;
        ibs.push_back({address, commands.size(), 0});
        if (bufs.size() >= Adreno::MaxIndirectBuffers) return GPU::Result::NoResources;
        bufs.emplace_back(Adreno::IBDwords, 0u);
        address = 0x14000000ull + uint64_t(bufs.size() - 1u) * (Adreno::IBDwords * 4ull);
        commands = Adreno::Encoder(bufs.back().data(), Adreno::IBDwords, 2);
        return GPU::Result::Success;
    }
};
static GPU::Shader::Draw makeRMWDraw(uint32_t vertexCount) {
    GPU::Shader::Draw d{};
    d.registry = 1; d.version = GPU::Shader::Version; d.vertex = 1; d.fragment = 2;
    d.primitive = 3u; d.count = vertexCount; d.instances = 1u;
    d.target = {1, 0, 1080, 1920, 4352, GPU::Shader::BGRA8};
    d.state = GPU::Shader::defaultRenderState(1080, 1920);
    d.depthStencil = GPU::Shader::defaultDepthStencilState();
    d.scissor[2] = 1080; d.scissor[3] = 1920;
    d.buffers[0] = {10, 0, 256, 0};
    return d;
}
int main() {
    auto vs = makeVS(), fs = makeFS(1u, 0u);
    Adreno::ShaderBuffers bindings{}; bindings.addresses[0] = 0x20000000; bindings.bytes[0] = 256;
    Adreno::GraphicsTextures sampled{};
    uint64_t addTargets[QGPU_COLOR_TARGET_COUNT - 1] = {};
    GPU::RenderPass::Description pass{};
    pass.registry = 1; pass.width = 1080; pass.height = 1920; pass.colorMask = 1;
    pass.colors[0].texture = {1, 0, 1080, 1920, 4352, GPU::Shader::BGRA8};
    pass.colors[0].load = GPU::RenderPass::Load; pass.colors[0].store = GPU::RenderPass::Store;
    Adreno::GMEMLayout tile{}; assert(Adreno::gmemLayout(pass, tile));

    // 1. GMEM RMW 200 triangles in 1 IB reuses state cleanly
    {
        MockAlloc alloc;
        Adreno::Encoder enc(alloc.bufs[0].data(), Adreno::IBDwords, 2);
        std::vector<uint64_t> pb((sizeof(Adreno::PipelineEncoder) + 7) / 8);
        auto *pipe = new (pb.data()) Adreno::PipelineEncoder(enc, 0x14000000, 0x10000000, GPU::PageBytes, false);
        pipe->renderInGMEM(tile); pipe->enableGMEMRMW(true);
        auto d = makeRMWDraw(600u);
        assert(pipe->draw(d, vs, fs, bindings, 0x11000000, sampled, 0, 0, 0, addTargets, nullptr, nullptr, false, &alloc) == GPU::Result::Success);
        enc.reserveTail(0); assert(enc.barrier() == GPU::Result::Success);
        alloc.ibs.push_back({pipe->address(), enc.size(), 0});
        assert(alloc.ibs.size() == 1u);
        assert(pipe->gmemRMWDrawCount() == 1u);
        assert(pipe->fullRasterSetups() == 1u);
        assert(pipe->reusedRasterPrimitives() == 199u);
    }
    // 2. Large GMEM RMW (1500 triangles) spills >= 2 IBs and GMEMEncoder::encode succeeds
    {
        MockAlloc alloc;
        Adreno::Encoder enc(alloc.bufs[0].data(), Adreno::IBDwords, 2);
        std::vector<uint64_t> pb((sizeof(Adreno::PipelineEncoder) + 7) / 8);
        auto *pipe = new (pb.data()) Adreno::PipelineEncoder(enc, 0x14000000, 0x10000000, GPU::PageBytes, false);
        pipe->renderInGMEM(tile); pipe->enableGMEMRMW(true);
        auto d = makeRMWDraw(4500u);
        assert(pipe->draw(d, vs, fs, bindings, 0x11000000, sampled, 0, 0, 0, addTargets, nullptr, nullptr, false, &alloc) == GPU::Result::Success);
        enc.reserveTail(0); assert(enc.barrier() == GPU::Result::Success);
        alloc.ibs.push_back({pipe->address(), enc.size(), 0});
        const size_t ibCount = alloc.ibs.size();
        printf("spill_ib_1500tris: ibCount=%zu fullSetups=%llu reusedPrims=%llu\n",
               ibCount, (unsigned long long)pipe->fullRasterSetups(), (unsigned long long)pipe->reusedRasterPrimitives());
        assert(ibCount >= 2u);
        assert(pipe->gmemRMWDrawCount() == 1u);
        assert(pipe->fullRasterSetups() == ibCount);
        assert(pipe->reusedRasterPrimitives() == 1500u - ibCount);
        std::vector<uint32_t> rw(Adreno::IBDwords);
        Adreno::Encoder root(rw.data(), Adreno::IBDwords);
        Adreno::GMEMEncoder genc(root, 0x10000000, false);
        const uint64_t targets[QGPU_COLOR_TARGET_COUNT] = {0x11000000};
        Adreno::GMEMEncodeStats stats{};
        assert(genc.encode(pass, tile, targets, alloc.ibs.data(), uint32_t(ibCount), &stats) == GPU::Result::Success);
        assert(root.barrier() == GPU::Result::Success);
    }
    // 3. Large GMEM RMW without allocator returns NoResources
    {
        std::vector<uint32_t> w(Adreno::IBDwords);
        Adreno::Encoder enc(w.data(), Adreno::IBDwords, 2);
        std::vector<uint64_t> pb((sizeof(Adreno::PipelineEncoder) + 7) / 8);
        auto *pipe = new (pb.data()) Adreno::PipelineEncoder(enc, 0x14000000, 0x10000000, GPU::PageBytes, false);
        pipe->renderInGMEM(tile); pipe->enableGMEMRMW(true);
        auto d = makeRMWDraw(4500u);
        assert(pipe->draw(d, vs, fs, bindings, 0x11000000, sampled, 0, 0, 0, addTargets, nullptr, nullptr, false, nullptr) == GPU::Result::NoResources);
    }
    // 4. CompletionWindow::observeRecoverable in-order, out-of-order failed slots, start, and negative cases
    {
        using CW = GPU::Native::CompletionWindow;
        using Obs = CW::Observation;
        uint64_t ftok = 0; uint32_t fstat = 0;
        // 4a. In-order notified failure + recovery
        CW cw;
        assert(cw.admit(1, 2));
        assert(cw.observeRecoverable({1, 10, 0, 0, 0, 0}, ftok, fstat) == Obs::Start);
        assert(cw.observeRecoverable({2, 0, 0, 8, 0, 0}, ftok, fstat) == Obs::Failed);
        assert(ftok == 2 && fstat == 8 && cw.pending() == 0 && cw.retired() == 2 && !cw.failed() && cw.recoverableFailures() == 1);
        assert(cw.admit(3, 4));
        assert(cw.observeRecoverable({4, 100, 200, 0, 0, 0}, ftok, fstat) == Obs::Retired);
        assert(cw.retired() == 4 && cw.pending() == 0 && !cw.failed());
        // 4b. Out-of-order notified failure: (4, status=8) before (2, status=0)
        CW ooo;
        assert(ooo.admit(1, 2) && ooo.admit(3, 4));
        assert(ooo.observeRecoverable({3, 20, 0, 0, 0, 0}, ftok, fstat) == Obs::Start);
        assert(ooo.observeRecoverable({4, 0, 0, 8, 0, 0}, ftok, fstat) == Obs::Failed);
        assert(ftok == 4 && fstat == 8 && ooo.pending() == 1 && ooo.retired() == 0 && !ooo.failed());
        assert(ooo.observeRecoverable({2, 100, 200, 0, 0, 0}, ftok, fstat) == Obs::Retired);
        assert(ooo.retired() == 4 && ooo.pending() == 0 && !ooo.failed());
        // 4c. Negative: out-of-order success -> Malformed
        CW neg1; assert(neg1.admit(1, 2) && neg1.admit(3, 4));
        assert(neg1.observeRecoverable({4, 100, 200, 0, 0, 0}, ftok, fstat) == Obs::Malformed && neg1.failed());
        // 4d. Negative: duplicate failure -> Malformed
        CW neg2; assert(neg2.admit(1, 2) && neg2.admit(3, 4));
        assert(neg2.observeRecoverable({4, 0, 0, 8, 0, 0}, ftok, fstat) == Obs::Failed);
        assert(neg2.observeRecoverable({4, 0, 0, 8, 0, 0}, ftok, fstat) == Obs::Malformed && neg2.failed());
        // 4e. Negative: unknown token -> Malformed
        CW neg3; assert(neg3.admit(1, 2));
        assert(neg3.observeRecoverable({99, 0, 0, 8, 0, 0}, ftok, fstat) == Obs::Malformed && neg3.failed());
    }
    // 5. rootWords headroom with rootChildReserve = max(8, draws) on 1080x1920
    for (uint32_t dc : {1u, 8u, 16u, 32u, 64u}) {
        const uint32_t reserve = dc < 8u ? 8u : dc;
        const uint32_t rw = GPU::RenderPass::rootWords(pass, tile, reserve);
        printf("rootWords(draws=%u reserve=%u) = %u\n", dc, reserve, rw);
        assert(rw <= 16384u);
    }
    puts("ALL_RO176_HOST_TESTS_PASSED");
    return 0;
}
