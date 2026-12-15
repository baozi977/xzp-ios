#include "AdrenoGMEM.h"
#include "AdrenoPipeline.h"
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
static void findTexConst0Swiz(const uint32_t *w, unsigned n, uint32_t targetSlotBlock,
                               uint32_t &swizX, uint32_t &swizZ, unsigned &hits) {
    hits = 0; swizX = swizZ = 99u;
    for (unsigned at = 0; at < n; ) {
        const uint32_t hdr = w[at++];
        const unsigned type = hdr >> 28;
        const bool pkt7 = (type == 7u);
        const unsigned cnt = hdr & (pkt7 ? 0x3fffu : 0x7fu);
        if (pkt7 && ((hdr >> 16) & 0x7fu) == 0x30u && cnt == 15u) {
            if (w[at] == targetSlotBlock) {
                const uint32_t tc0 = w[at + 3];
                swizX = (tc0 & A5XX_TEX_CONST_0_SWIZ_X__MASK) >> A5XX_TEX_CONST_0_SWIZ_X__SHIFT;
                swizZ = (tc0 & A5XX_TEX_CONST_0_SWIZ_Z__MASK) >> A5XX_TEX_CONST_0_SWIZ_Z__SHIFT;
                ++hits;
            }
        }
        at += cnt;
    }
}
int main() {
    auto vs = makeVS();
    Adreno::ShaderBuffers bindings{}; bindings.addresses[0] = 0x20000000; bindings.bytes[0] = 256;
    Adreno::GraphicsTextures sampled{};
    uint64_t addTargets[QGPU_COLOR_TARGET_COUNT - 1] = {};
    GPU::RenderPass::Description pass{};
    pass.registry = 1; pass.width = 1080; pass.height = 1920; pass.colorMask = 1;
    pass.colors[0].texture = {1, 0, 1080, 1920, 4352, GPU::Shader::BGRA8};
    pass.colors[0].load = GPU::RenderPass::Load; pass.colors[0].store = GPU::RenderPass::Store;
    Adreno::GMEMLayout tile{}; assert(Adreno::gmemLayout(pass, tile));

    // 1. GMEM BGRA8 [[color(0)]] textureView (tile=true) MUST NOT swap R<->B (SWIZ_X=0, SWIZ_Z=2)
    {
        auto fs = makeFS(1u, 0u);
        GPU::Shader::Draw d{}; d.registry=1; d.version=GPU::Shader::Version; d.vertex=1; d.fragment=2;
        d.primitive=4; d.count=4; d.instances=1; d.target={1,0,1080,1920,4352,GPU::Shader::BGRA8};
        d.state=GPU::Shader::defaultRenderState(1080,1920); d.depthStencil=GPU::Shader::defaultDepthStencilState();
        d.scissor[2]=1080; d.scissor[3]=1920; d.buffers[0]={10,0,256,0};
        std::vector<uint32_t> w(Adreno::IBDwords); Adreno::Encoder enc(w.data(), w.size());
        std::vector<uint64_t> pb((sizeof(Adreno::PipelineEncoder)+7)/8);
        auto *pipe = new (pb.data()) Adreno::PipelineEncoder(enc, 0x14000000, 0x10000000, GPU::PageBytes, false);
        pipe->renderInGMEM(tile); pipe->enableGMEMRMW(true);
        assert(pipe->draw(d, vs, fs, bindings, 0x11000000, sampled, 0, 0, 0, addTargets) == GPU::Result::Success);
        uint32_t sx=99, sz=99; unsigned hits=0;
        const uint32_t fbSlot = qgpu_framebuffer_slot(0, 0, 1, 0);
        findTexConst0Swiz(w.data(), enc.size(), fbSlot | (4u << 18) | (1u << 22), sx, sz, hits);
        assert(hits == 1 && sx == 0u && sz == 2u);
    }
    // 2. Sysmem BGRA8 sampled texture (tile=false) MUST still swap R<->B (SWIZ_X=2, SWIZ_Z=0)
    {
        auto fs = makeFS(0u, 1u);
        GPU::Shader::Draw d{}; d.registry=1; d.version=GPU::Shader::Version; d.vertex=1; d.fragment=2;
        d.primitive=4; d.count=4; d.instances=1; d.target={1,0,1080,1920,4352,GPU::Shader::BGRA8};
        d.textures[0]={2,0,64,64,256,GPU::Shader::BGRA8};
        d.state=GPU::Shader::defaultRenderState(1080,1920); d.depthStencil=GPU::Shader::defaultDepthStencilState();
        d.scissor[2]=1080; d.scissor[3]=1920; d.buffers[0]={10,0,256,0}; sampled.fragment[0]=0x15000000;
        std::vector<uint32_t> w(Adreno::IBDwords); Adreno::Encoder enc(w.data(), w.size());
        std::vector<uint64_t> pb((sizeof(Adreno::PipelineEncoder)+7)/8);
        auto *pipe = new (pb.data()) Adreno::PipelineEncoder(enc, 0x14000000, 0x10000000, GPU::PageBytes, false);
        assert(pipe->draw(d, vs, fs, bindings, 0x11000000, sampled, 0, 0, 0, addTargets) == GPU::Result::Success);
        uint32_t sx=99, sz=99; unsigned hits=0;
        findTexConst0Swiz(w.data(), enc.size(), 0u | (4u << 18) | (1u << 22), sx, sz, hits);
        assert(hits == 1 && sx == 2u && sz == 0u);
    }
    // 3. storeEdge restores SP_MODE_CNTL=0x1e, TPL1_MODE_CNTL=0x544, HLSQ_MODE_CNTL=1
    {
        std::vector<uint32_t> w(Adreno::IBDwords); Adreno::Encoder out(w.data(), w.size());
        Adreno::GMEMEncoder genc(out, 0x10000000, false);
        const uint64_t targets[8] = {0x11000000};
        Adreno::GMEMDrawSlice s{{0x13000000, 16, 0}, 900, 0, 1080, 1920};
        assert(genc.encodeCulled(pass, tile, targets, &s, 1) == GPU::Result::Success);
        uint32_t lastSP=0, lastTP=0, lastHL=0;
        for (unsigned at = 0; at < out.size(); ) {
            const uint32_t hdr = w[at++]; const bool pkt7 = (hdr >> 28) == 7u;
            const unsigned cnt = hdr & (pkt7 ? 0x3fffu : 0x7fu);
            if ((hdr >> 28) == 4u && cnt == 1u) {
                const uint32_t reg = (hdr >> 8) & 0x3ffffu, val = w[at];
                if (reg == REG_A5XX_SP_MODE_CNTL) lastSP = val;
                if (reg == REG_A5XX_TPL1_MODE_CNTL) lastTP = val;
                if (reg == REG_A5XX_HLSQ_MODE_CNTL) lastHL = val;
            }
            at += cnt;
        }
        assert(lastSP == 0x1eu && lastTP == 0x544u && lastHL == 1u);
    }
    puts("ALL_RO175_GMEM_HOST_TESTS_PASSED");
    return 0;
}
