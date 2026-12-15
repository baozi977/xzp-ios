
#include "AdrenoGMEM.h"
#include "AdrenoPipeline.h"
#include <GPUMetalCapabilities.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

static GPU::Shader::Program makeVS() {
    static const uint32_t code[32] = {};
    GPU::Shader::Program p{};
    p.id = 1; p.stage = GPU::Shader::Vertex; p.code = code; p.codeWords = 32;
    p.instrlen = 1; p.constlen = 4; p.fullRegs = 2; p.halfRegs = 1; p.branchStack = 1;
    p.position = 0; p.bufferMask = 1; p.strides[0] = 16; p.perspective = 252; p.linear = 252; p.centerRHW = 252;
    return p;
}
static GPU::Shader::Program makeFS(uint32_t fbMask, uint32_t colorMask, uint32_t flags, uint32_t sampleFlags = 0) {
    static const uint32_t code[32] = {};
    GPU::Shader::Program p{};
    p.id = 2; p.stage = GPU::Shader::Fragment; p.code = code; p.codeWords = 32;
    p.instrlen = 1; p.constlen = 32; p.fullRegs = 2; p.halfRegs = 1; p.branchStack = 1;
    p.colorMask = colorMask; p.framebufferMask = fbMask; p.flags = flags;
    p.sampleFlags = sampleFlags | (fbMask ? (QGPU_SAMPLE_EXECUTION | QGPU_SAMPLE_ID) : 0u);
    for (unsigned i = 0; i < QGPU_COLOR_TARGET_COUNT; ++i)
        p.colorRegisters[i] = (colorMask & (1u << i)) ? 0u : 252u;
    p.color = p.colorRegisters[0];
    uint32_t desc = 0;
    for (unsigned i = 0; i < QGPU_COLOR_TARGET_COUNT; ++i)
        if (fbMask & (1u << i)) desc |= 1u << qgpu_framebuffer_slot(0, 0, fbMask, i);
    p.textureCount = desc ? 32u - __builtin_clz(desc) : 0u;
    p.perspective = 252; p.linear = 252; p.centerRHW = 252;
    return p;
}
static GPU::Shader::Draw makeDraw(uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh, uint32_t w=1080, uint32_t h=1920) {
    GPU::Shader::Draw d{};
    d.registry = 1; d.version = GPU::Shader::Version;
    d.vertex = 1; d.fragment = 2;
    d.primitive = 4; d.count = 4; d.instances = 1;
    d.target = {1, 0, w, h, 4352, GPU::Shader::BGRA8};
    d.state = GPU::Shader::defaultRenderState(w, h);
    d.depthStencil = GPU::Shader::defaultDepthStencilState();
    d.scissor[0] = sx; d.scissor[1] = sy; d.scissor[2] = sw; d.scissor[3] = sh;
    d.buffers[0] = {10, 0, 256, 0};
    d.attributes[0] = {};
    return d;
}

int main() {
    // 1. Capabilities ABI unchanged
    static_assert(sizeof(GPU::MetalCapabilities::Snapshot) == 120, "caps ABI");
    assert(GPU::MetalCapabilities::GMEMTileCull == 2048);
    assert(GPU::MetalCapabilities::GMEMRMW == 4096);
    assert(GPU::MetalCapabilities::GMEMSelective == 8192);

    // 2. encodeCulled Load+Store localized draw skips untouched tiles
    {
        GPU::RenderPass::Description pass{};
        pass.registry = 1; pass.width = 1080; pass.height = 1920; pass.colorMask = 1;
        pass.colors[0].texture = {1, 0, 1080, 1920, 4352, GPU::Shader::BGRA8};
        pass.colors[0].load = GPU::RenderPass::Load;
        pass.colors[0].store = GPU::RenderPass::Store;
        Adreno::GMEMLayout tile{};
        assert(Adreno::gmemLayout(pass, tile));
        const uint32_t totalTiles = tile.columns * tile.rows;
        assert(totalTiles >= 6);
        const uint64_t targets[8] = {0x11000000};
        const uint64_t scratch = 0x10000000;
        Adreno::GMEMDrawSlice slices[1] = {{{0x13000000, 24, 0}, 10, 10, 50, 50}};
        Adreno::IndirectBuffer preamble{0x12ff0000, 12, 0};
        std::vector<uint32_t> words(Adreno::IBDwords);
        Adreno::Encoder out(words.data(), words.size());
        Adreno::GMEMEncoder enc(out, scratch, true);
        Adreno::GMEMEncodeStats st{};
        assert(enc.encodeCulled(pass, tile, targets, slices, 1, &st, &preamble) == GPU::Result::Success);
        assert(out.barrier() == GPU::Result::Success);
        assert(st.tilesTotal == totalTiles);
        assert(st.tilesExecuted == 1 && st.tilesSkipped == totalTiles - 1);
        assert(st.childCallsEmitted == 1 && st.childCallsCulled == totalTiles - 1);
        // Verify preamble called exactly once and draw called exactly once
        unsigned preCalls = 0, drawCalls = 0;
        for (unsigned at = 0; at < out.size(); ) {
            const uint32_t hdr = words[at++];
            const bool pkt = (hdr >> 28) == 7;
            const unsigned cnt = hdr & (pkt ? 0x3fff : 0x7f), op = (hdr >> 16) & 0x7f;
            if (pkt && op == 0x3f && cnt == 3) {
                const uint64_t addr = uint64_t(words[at]) | (uint64_t(words[at+1]) << 32);
                if (addr == preamble.address) ++preCalls;
                if (addr == slices[0].ib.address) ++drawCalls;
            }
            at += cnt;
        }
        assert(preCalls == 1 && drawCalls == 1);
    }

    // 3. encodeCulled Clear+Store never skips tiles, but culls non-intersecting draw slices
    {
        GPU::RenderPass::Description pass{};
        pass.registry = 1; pass.width = 1080; pass.height = 1920; pass.colorMask = 1;
        pass.colors[0].texture = {1, 0, 1080, 1920, 4352, GPU::Shader::BGRA8};
        pass.colors[0].load = GPU::RenderPass::Clear;
        pass.colors[0].store = GPU::RenderPass::Store;
        Adreno::GMEMLayout tile{};
        assert(Adreno::gmemLayout(pass, tile));
        const uint32_t totalTiles = tile.columns * tile.rows;
        const uint64_t targets[8] = {0x11000000};
        const uint64_t scratch = 0x10000000;
        // Slice 0 hits top-left tile only; Slice 1 hits right-edge (x=1040..1080)
        Adreno::GMEMDrawSlice slices[2] = {
            {{0x13000000, 16, 0}, 0, 0, 64, 64},
            {{0x13001000, 16, 0}, 1040, 0, 1080, 64},
        };
        std::vector<uint32_t> words(Adreno::IBDwords);
        Adreno::Encoder out(words.data(), words.size());
        Adreno::GMEMEncoder enc(out, scratch, false);
        Adreno::GMEMEncodeStats st{};
        assert(enc.encodeCulled(pass, tile, targets, slices, 2, &st) == GPU::Result::Success);
        assert(out.barrier() == GPU::Result::Success);
        assert(out.size() <= GPU::RenderPass::rootWords(pass, tile, 2));
        assert(st.tilesExecuted == totalTiles && st.tilesSkipped == 0);
        assert(st.childCallsEmitted == 2 && st.childCallsCulled == totalTiles * 2 - 2);
    }

    // 4. gmemPrograms allowRMW matrix
    {
        auto vs = makeVS();
        auto fsRmwOk = makeFS(1, 1, QGPU_FRAMEBUFFER_TILE_ORIGIN);
        auto fsRmwNoOrigin = makeFS(1, 1, 0);
        auto fsRmwMsaa = makeFS(1, 1, QGPU_FRAMEBUFFER_TILE_ORIGIN, QGPU_SAMPLE_MSAA);
        auto fsRmwMrt = makeFS(3, 3, QGPU_FRAMEBUFFER_TILE_ORIGIN);
        auto fsReadOnly = makeFS(2, 1, QGPU_FRAMEBUFFER_TILE_ORIGIN);
        assert(!Adreno::gmemPrograms(vs, fsRmwOk, false));
        assert(Adreno::gmemPrograms(vs, fsRmwOk, true));
        assert(!Adreno::gmemPrograms(vs, fsRmwNoOrigin, true));
        assert(!Adreno::gmemPrograms(vs, fsRmwMsaa, true));
        assert(!Adreno::gmemPrograms(vs, fsRmwMrt, true));
        assert(Adreno::gmemPrograms(vs, fsReadOnly, false));
        assert(Adreno::gmemPrograms(vs, fsReadOnly, true));
    }

    // 5. AdrenoPipeline::draw() in GMEM RMW mode emits RB+UCHE flushes at GMEMReplayCells (+0/+16)
    {
        GPU::RenderPass::Description pass{};
        pass.registry = 1; pass.width = 1080; pass.height = 1920; pass.colorMask = 1;
        pass.colors[0].texture = {1, 0, 1080, 1920, 4352, GPU::Shader::BGRA8};
        pass.colors[0].load = GPU::RenderPass::Load;
        pass.colors[0].store = GPU::RenderPass::Store;
        Adreno::GMEMLayout tile{};
        assert(Adreno::gmemLayout(pass, tile));

        auto vs = makeVS();
        auto fs = makeFS(1, 1, QGPU_FRAMEBUFFER_TILE_ORIGIN);
        auto d = makeDraw(0, 0, 100, 100);
        Adreno::ShaderBuffers bindings{}; bindings.addresses[0] = 0x20000000; bindings.bytes[0] = 256;
        Adreno::GraphicsTextures sampled{};
        uint64_t addTargets[QGPU_COLOR_TARGET_COUNT - 1] = {};
        std::vector<uint32_t> ibWords(Adreno::IBDwords);
        Adreno::Encoder enc(ibWords.data(), ibWords.size());
        const uint64_t scratch = 0x10000000;
        std::vector<uint64_t> pipeBuf((sizeof(Adreno::PipelineEncoder)+7)/8);
        auto *pipe = new (pipeBuf.data()) Adreno::PipelineEncoder(enc, 0x14000000, scratch, GPU::PageBytes, false);
        pipe->renderInGMEM(tile);
        // Without enableGMEMRMW -> Invalid
        assert(pipe->draw(d, vs, fs, bindings, 0x11000000, sampled, 0, 0, 0, addTargets) == GPU::Result::Invalid);
        pipe->enableGMEMRMW(true);
        assert(pipe->draw(d, vs, fs, bindings, 0x11000000, sampled, 0, 0, 0, addTargets) == GPU::Result::Success);
        assert(pipe->gmemRMWDrawCount() == 1);
        // Verify RB flush (29) at scratch+GMEMReplayCells+0 and UCHE flush (4) at scratch+GMEMReplayCells+16
        unsigned rbFlushes = 0, ucheFlushes = 0;
        for (unsigned at = 0; at < enc.size(); ) {
            const uint32_t hdr = ibWords[at++];
            const bool pkt = (hdr >> 28) == 7;
            const unsigned cnt = hdr & (pkt ? 0x3fff : 0x7f), op = (hdr >> 16) & 0x7f;
            if (pkt && op == 0x46 && cnt == 4) {
                const uint64_t addr = uint64_t(ibWords[at+1]) | (uint64_t(ibWords[at+2]) << 32);
                if (ibWords[at] == 29u && addr == scratch + Adreno::GMEMReplayCells) ++rbFlushes;
                if (ibWords[at] == 4u && addr == scratch + Adreno::GMEMReplayCells + 16u) ++ucheFlushes;
                assert(addr != scratch + 16u); // never touch root watchdog cell
            }
            at += cnt;
        }
        assert(rbFlushes >= 2 && ucheFlushes >= 1);
        (void)pipe;
    }

    // 6. drawPixelBounds and inplaceMissOverlapPixel (256B false overlap vs true pixel overlap)
    {
        auto vs = makeVS();
        auto fs = makeFS(1, 1, QGPU_FRAMEBUFFER_TILE_ORIGIN);
        Adreno::ShaderBuffers bindings{}; bindings.addresses[0] = 0x20000000; bindings.bytes[0] = 256;
        Adreno::GraphicsTextures sampled{};
        uint64_t addTargets[QGPU_COLOR_TARGET_COUNT - 1] = {};
        static const uint32_t snapCode[32] = {};
        GPU::Shader::Program snap{};
        snap.id = 99; snap.stage = GPU::Shader::Compute; snap.code = snapCode; snap.codeWords = 32;
        snap.instrlen = 1; snap.constlen = 4; snap.fullRegs = 2; snap.halfRegs = 1; snap.branchStack = 1;
        snap.bufferMask = 3; snap.writeMask = 2; snap.strides[0] = 4; snap.strides[1] = 4;
        snap.perspective = 252; snap.linear = 252; snap.centerRHW = 252;

        std::vector<uint32_t> ibWords(Adreno::IBDwords);
        Adreno::Encoder enc(ibWords.data(), ibWords.size());
        std::vector<uint64_t> pipeBuf((sizeof(Adreno::PipelineEncoder)+7)/8);
        auto *pipe = new (pipeBuf.data()) Adreno::PipelineEncoder(enc, 0x14000000, 0x10000000, GPU::PageBytes, false);
        pipe->enableFramebufferInplace(true);
        pipe->enableFramebufferCompact(true);
        pipe->enableFramebufferFastFlush(true);

        // Draw 1: x=[0..10), y=[0..10) -> bx=[0..256), px=[0..10)
        auto d1 = makeDraw(0, 0, 10, 10);
        assert(pipe->draw(d1, vs, fs, bindings, 0x11000000, sampled, 0, 0, 0, addTargets, &snap, nullptr, false, nullptr, true, false) == GPU::Result::Success);
        // Draw 2: x=[20..30), y=[0..10) -> bx=[0..256) (256B false overlap!), px=[20..30) (disjoint!)
        auto d2 = makeDraw(20, 0, 10, 10);
        assert(pipe->draw(d2, vs, fs, bindings, 0x11000000, sampled, 0, 0, 0, addTargets, &snap, nullptr, false, nullptr, true, true) == GPU::Result::Success);
        assert(pipe->inplaceMissOverlapCount() == 1 && pipe->inplaceMissOverlapPixelCount() == 0);
        // Draw 3: x=[25..35), y=[0..10) -> overlaps d2 in both 256B AND exact pixel space!
        auto d3 = makeDraw(25, 0, 10, 10);
        assert(pipe->draw(d3, vs, fs, bindings, 0x11000000, sampled, 0, 0, 0, addTargets, &snap, nullptr, false, nullptr, true, true) == GPU::Result::Success);
        assert(pipe->inplaceMissOverlapCount() == 2 && pipe->inplaceMissOverlapPixelCount() == 1);
        (void)pipe;
    }

    // 7. encodeCulled tiny-root overflow returns NoResources cleanly, fallback encode() succeeds
    {
        GPU::RenderPass::Description pass{};
        pass.registry = 1; pass.width = 1080; pass.height = 1920; pass.colorMask = 1;
        pass.colors[0].texture = {1, 0, 1080, 1920, 4352, GPU::Shader::BGRA8};
        pass.colors[0].load = GPU::RenderPass::Clear;
        pass.colors[0].store = GPU::RenderPass::Store;
        Adreno::GMEMLayout tile{};
        assert(Adreno::gmemLayout(pass, tile));
        const uint64_t targets[8] = {0x11000000};
        const uint64_t scratch = 0x10000000;
        Adreno::GMEMDrawSlice slice{{0x13000000, 16, 0}, 0, 0, 1080, 1920};
        std::vector<uint32_t> tiny(32);
        Adreno::Encoder tinyOut(tiny.data(), tiny.size());
        Adreno::GMEMEncoder tinyEnc(tinyOut, scratch, false);
        Adreno::GMEMEncodeStats st{};
        assert(tinyEnc.encodeCulled(pass, tile, targets, &slice, 1, &st) == GPU::Result::NoResources);

        std::vector<uint32_t> full(Adreno::IBDwords);
        Adreno::Encoder fullOut(full.data(), full.size());
        Adreno::GMEMEncoder fbEnc(fullOut, scratch, false);
        Adreno::IndirectBuffer child{0x13000000, 16, 0};
        assert(fbEnc.encode(pass, tile, targets, &child, 1) == GPU::Result::Success);
        assert(fullOut.barrier() == GPU::Result::Success);
    }

    // 8. Exact GMEMDiagnostics.h phase 0 repro: 1080x1920 2-plane (BGRA8+RGBA16F), default viewport, scissor {7,3,1059,1914} -> 27/27 tiles
    {
        auto d = makeDraw(7, 3, 1080 - 21, 1920 - 6, 1080, 1920);
        assert(GPU::Shader::validRenderState(d.state));
        uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        assert(Adreno::PipelineEncoder::drawPixelBounds(d, 1080, 1920, x0, y0, x1, y1));
        assert(x0 == 7 && y0 == 3 && x1 == 1066 && y1 == 1917);

        GPU::RenderPass::Description pass{};
        pass.registry = 1; pass.width = 1080; pass.height = 1920; pass.colorMask = 3;
        pass.colors[0].texture = {1, 512, 1080, 1920, 4352, GPU::Shader::BGRA8};
        pass.colors[0].load = GPU::RenderPass::Clear; pass.colors[0].store = GPU::RenderPass::Store;
        pass.colors[1].texture = {2, 512, 1080, 1920, 8704, GPU::Shader::RGBA16Float};
        pass.colors[1].load = GPU::RenderPass::Load; pass.colors[1].store = GPU::RenderPass::Store;
        Adreno::GMEMLayout tile{};
        assert(Adreno::gmemLayout(pass, tile));
        assert(tile.columns * tile.rows == 27u);
        const uint64_t targets[8] = {0x11000000, 0x12000000};
        Adreno::GMEMDrawSlice slice{{0x13000000, 16, 0}, x0, y0, x1, y1};
        std::vector<uint32_t> words(Adreno::IBDwords);
        Adreno::Encoder out(words.data(), words.size());
        Adreno::GMEMEncoder enc(out, 0x10000000, false);
        Adreno::GMEMEncodeStats st{};
        assert(enc.encodeCulled(pass, tile, targets, &slice, 1, &st) == GPU::Result::Success);
        assert(st.tilesTotal == 27u && st.tilesExecuted == 27u && st.tilesSkipped == 0u);
        assert(st.childCallsEmitted == 27u && st.childCallsCulled == 0u);
    }

    // 9. Localized Metal viewport origin=(100,200) size=(120,80) -> GRAS_CL_VPORT [160, +60, 240, -40]
    {
        auto f32bits = [](float f) -> uint32_t { uint32_t u = 0; memcpy(&u, &f, 4); return u; };
        auto d = makeDraw(0, 0, 1080, 1920, 1080, 1920);
        d.state.viewport[0] = f32bits(160.0f);
        d.state.viewport[1] = f32bits(60.0f);
        d.state.viewport[2] = f32bits(240.0f);
        d.state.viewport[3] = f32bits(-40.0f);
        assert(GPU::Shader::validRenderState(d.state));
        uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        assert(Adreno::PipelineEncoder::drawPixelBounds(d, 1080, 1920, x0, y0, x1, y1));
        assert(x0 == 99 && y0 == 199 && x1 == 221 && y1 == 281);

        Adreno::PipelineEncoder::DirtyBox box{};
        bool tight = false;
        assert(Adreno::PipelineEncoder::inplaceBoxPublic(d, box, &tight));
        assert(tight && box.ry0 == 199 && box.ry1 == 281);
        assert(box.bx0 == ((99u * 4u) & ~255u) && box.bx1 == ((221u * 4u + 255u) & ~255u));

        GPU::RenderPass::Description pass{};
        pass.registry = 1; pass.width = 1080; pass.height = 1920; pass.colorMask = 1;
        pass.colors[0].texture = {1, 0, 1080, 1920, 4352, GPU::Shader::BGRA8};
        pass.colors[0].load = GPU::RenderPass::Load; pass.colors[0].store = GPU::RenderPass::Store;
        Adreno::GMEMLayout tile{};
        assert(Adreno::gmemLayout(pass, tile));
        const uint64_t targets[8] = {0x11000000};
        Adreno::GMEMDrawSlice slice{{0x13000000, 16, 0}, x0, y0, x1, y1};
        std::vector<uint32_t> words(Adreno::IBDwords);
        Adreno::Encoder out(words.data(), words.size());
        Adreno::GMEMEncoder enc(out, 0x10000000, false);
        Adreno::GMEMEncodeStats st{};
        assert(enc.encodeCulled(pass, tile, targets, &slice, 1, &st) == GPU::Result::Success);
        assert(st.tilesExecuted < st.tilesTotal && st.tilesSkipped > 0 && st.childCallsCulled > 0);
    }

    puts("ALL_RO172A_GMEM_HOST_TESTS_PASSED");
    return 0;
}
