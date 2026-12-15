
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <GPUMetalCapabilities.h>
#include <GPURenderPass.h>
#include <GPUShaderProtocol.h>
#include <AdrenoPipeline.h>

static bool userspaceRmwEligible(const GPU::Shader::Program &vs, const GPU::Shader::Program &fs,
                                 const GPU::Shader::Draw &draw, bool allowRMW) {
    const bool isRMW = (fs.framebufferMask & fs.colorMask) != 0;
    bool ok = GPU::RenderPass::programsEligible(vs, fs, allowRMW);
    if (ok && isRMW) {
        const bool singleTarget0 = (GPU::Shader::colorTargetMask(draw) == 1u);
        const bool primOK = (draw.primitive == 1u || draw.primitive == 3u || draw.primitive == 4u);
        const bool fmtOK = (draw.target.format == GPU::Shader::RGBA8 ||
                            draw.target.format == GPU::Shader::BGRA8 ||
                            draw.target.format == GPU::Shader::RGBA8SRGB ||
                            draw.target.format == GPU::Shader::BGRA8SRGB);
        ok = singleTarget0 && primOK && fmtOK &&
             draw.rasterSamples <= 1u && draw.target.samples <= 1u &&
             !(fs.sampleFlags & QGPU_SAMPLE_MSAA);
    }
    return ok;
}

static bool selectiveAdmit(bool forced, bool forcedEnabled, bool selectiveCap,
                           bool eligible, bool attachmentReads, bool readOnlyFb,
                           uint32_t rmwDraws, uint32_t drawCount, bool anyClearLoad) {
    const bool gmemActive = forced ? forcedEnabled : selectiveCap;
    if (!gmemActive || !eligible) return false;
    if (forced && forcedEnabled) return attachmentReads;
    return readOnlyFb || (rmwDraws >= 1u) || (anyClearLoad && drawCount >= 4u);
}

int main() {
    // 1. Capabilities bit checks
    static_assert(GPU::MetalCapabilities::GMEMTileCull == 0x800u, "");
    static_assert(GPU::MetalCapabilities::GMEMRMW == 0x1000u, "");
    static_assert(GPU::MetalCapabilities::GMEMSelective == 0x2000u, "");

    // 2. RMW eligibility must match Adreno::framebufferInplaceEligible across formats/primitives/MRT/MSAA/writes
    GPU::Shader::Program vs{}, fs{};
    fs.flags = QGPU_FRAMEBUFFER_TILE_ORIGIN;
    fs.framebufferMask = 1u;
    fs.colorMask = 1u;

    const uint32_t formats[] = {
        GPU::Shader::RGBA8, GPU::Shader::BGRA8, GPU::Shader::RGBA8SRGB, GPU::Shader::BGRA8SRGB,
        GPU::Shader::RGBA16Float, GPU::Shader::RGBA16Unorm, GPU::Shader::RG32Float
    };
    int checked = 0;
    for (uint32_t fmt : formats) {
        for (uint32_t prim = 0; prim <= 5; ++prim) {
            for (int mrt = 0; mrt < 2; ++mrt) {
                for (int msaa = 0; msaa < 2; ++msaa) {
                    GPU::Shader::Draw d{};
                    d.primitive = prim;
                    d.target.resource = 1;
                    d.target.format = fmt;
                    d.target.samples = msaa ? 4 : 1;
                    d.rasterSamples = msaa ? 4 : 1;
                    if (mrt) { d.colorTargets[0].resource = 2; d.colorTargets[0].format = fmt; }
                    fs.sampleFlags = msaa ? QGPU_SAMPLE_MSAA : 0;

                    bool u = userspaceRmwEligible(vs, fs, d, true);
                    bool k = GPU::RenderPass::programsEligible(vs, fs, true) && Adreno::framebufferInplaceEligible(d, fs);
                    assert(u == k);
                    assert(!userspaceRmwEligible(vs, fs, d, false));
                    ++checked;
                }
            }
        }
    }
    // WriteMask must reject
    fs.sampleFlags = 0;
    fs.writeMask = 1u;
    GPU::Shader::Draw okDraw{};
    okDraw.primitive = 3; okDraw.target.resource = 1; okDraw.target.format = GPU::Shader::BGRA8;
    assert(!userspaceRmwEligible(vs, fs, okDraw, true));
    fs.writeMask = 0;

    // 3. RenderPass valid + tileLayout + rootWords + offscreen pitch alignment
    auto makePass = [](uint32_t w, uint32_t h, uint32_t pitch, uint32_t load) {
        GPU::RenderPass::Description p{};
        p.version = GPU::RenderPass::Version; p.registry = 1;
        p.width = w; p.height = h; p.colorMask = 1u;
        p.colors[0].texture = {1, 0, w, h, pitch, GPU::Shader::BGRA8, 0, 0};
        p.colors[0].load = load;
        p.colors[0].store = GPU::RenderPass::Store;
        return p;
    };
    GPU::RenderPass::TileLayout tl{};
    // 1080x1920 BGRA8 pitch=4352
    auto p1080 = makePass(1080, 1920, 4352, GPU::RenderPass::Clear);
    assert(GPU::RenderPass::valid(p1080));
    assert(GPU::RenderPass::tileLayout(p1080, tl));
    assert(tl.columns * tl.rows == 9u);
    assert(GPU::RenderPass::rootWords(p1080, tl, 1u) <= 16384u);

    // 540x960 BGRA8: old 64B-aligned pitch=2176 fails, new 64*cpp=256B pitch=2304 passes!
    auto p540_old = makePass(540, 960, 2176, GPU::RenderPass::Clear);
    assert(!GPU::RenderPass::valid(p540_old));
    auto p540_new = makePass(540, 960, 2304, GPU::RenderPass::Clear);
    assert(GPU::RenderPass::valid(p540_new) && GPU::RenderPass::tileLayout(p540_new, tl));
    assert(GPU::RenderPass::rootWords(p540_new, tl, 1u) <= 16384u);

    // 360x640 BGRA8: 64*cpp=256B pitch=1536 passes
    auto p360 = makePass(360, 640, 1536, GPU::RenderPass::Load);
    assert(GPU::RenderPass::valid(p360) && GPU::RenderPass::tileLayout(p360, tl));
    assert(GPU::RenderPass::rootWords(p360, tl, 1u) <= 16384u);

    // 4. Selective admission matrix
    // gmem-test BYPASS (forced=true, enabled=false)
    assert(!selectiveAdmit(true, false, true, true, true, true, 5, 10, true));
    // gmem-test GMEM (forced=true, enabled=true)
    assert(selectiveAdmit(true, true, true, true, true, true, 0, 2, true));
    assert(!selectiveAdmit(true, true, true, true, false, false, 0, 10, true));
    // boot-arg off (selectiveCap=false)
    assert(!selectiveAdmit(false, false, false, true, true, false, 5, 10, true));
    // Selective mode (selectiveCap=true, forced=false)
    assert(selectiveAdmit(false, false, true, true, true, false, 1, 1, false));  // 1 RMW Load -> admit
    assert(selectiveAdmit(false, false, true, true, true, false, 1, 1, true));   // 1 RMW Clear -> admit
    assert(selectiveAdmit(false, false, true, true, true, true, 0, 1, false));   // read-only fb -> admit
    assert(!selectiveAdmit(false, false, true, true, false, false, 0, 1, true)); // 1 non-RMW Clear -> BYPASS
    assert(!selectiveAdmit(false, false, true, true, false, false, 0, 3, true)); // 3 non-RMW Clear -> BYPASS
    assert(selectiveAdmit(false, false, true, true, false, false, 0, 4, true));  // 4 non-RMW Clear -> admit
    assert(!selectiveAdmit(false, false, true, true, false, false, 0, 10, false));// non-Clear non-RMW -> BYPASS

    printf("test_ro173_gmem_policy PASSED (%d RMW matrix checks + layout + selective matrix)\n", checked);
    return 0;
}
