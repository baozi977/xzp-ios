
#include <cassert>
#include <cstdint>
#include <cstdio>

static bool admit_ro174(bool gmemForcedPass, bool attachmentReads, bool readOnlyFbReads,
                        uint32_t rmwDraws, bool anyClearLoad, uint32_t drawCount,
                        uint32_t width, uint32_t height, uint32_t colorMask, uint32_t paddingOwnedMask) {
    if (gmemForcedPass) return attachmentReads;
    const bool largeTarget = (uint64_t(width) * uint64_t(height)) >= (512ull * 512ull);
    const bool fastEdge = (colorMask != 0) && ((paddingOwnedMask & colorMask) == colorMask);
    const uint32_t rmwLoadMin = largeTarget ? 2u : 1u;
    const uint32_t clearDrawMin = fastEdge ? 12u : 16u;
    return readOnlyFbReads || (anyClearLoad && rmwDraws >= 1) ||
           (!anyClearLoad && rmwDraws >= rmwLoadMin) ||
           (anyClearLoad && drawCount >= clearDrawMin);
}

struct FakeTex {
    bool hasParent, bufferBacked, memoryless, hasIOSurface;
    uint32_t width, height, offset, pitch, cpp;
    uint64_t backingLen;
};

static bool pad_owned(const FakeTex &t, uint32_t passW, uint32_t passH) {
    return t.cpp && !t.hasParent && !t.bufferBacked && !t.memoryless && t.hasIOSurface &&
           t.offset == 0 && passW == t.width && passH == t.height &&
           t.pitch >= ((passW + 31u) & ~31u) * t.cpp &&
           t.backingLen >= uint64_t(t.pitch) * uint64_t(passH);
}

int main() {
    // Forced pass preserves legacy contract
    assert(admit_ro174(true, true, false, 0, false, 1, 1080, 1920, 1, 1));
    assert(!admit_ro174(true, false, false, 0, true, 50, 1080, 1920, 1, 1));
    // Read-only fb fetch always admitted
    assert(admit_ro174(false, true, true, 0, false, 1, 1080, 1920, 1, 0));
    // Clear + 1 RMW admitted
    assert(admit_ro174(false, true, false, 1, true, 1, 1080, 1920, 1, 0));
    // Large Load (1080x1920): 1 RMW rejected, 2 RMW admitted
    assert(!admit_ro174(false, true, false, 1, false, 1, 1080, 1920, 1, 1));
    assert(admit_ro174(false, true, false, 2, false, 2, 1080, 1920, 1, 1));
    // Small Load (256x256): 1 RMW admitted
    assert(admit_ro174(false, true, false, 1, false, 1, 256, 256, 1, 0));
    // Non-RMW Clear with fastEdge: 11 rejected, 12 admitted
    assert(!admit_ro174(false, false, false, 0, true, 11, 1080, 1920, 1, 1));
    assert(admit_ro174(false, false, false, 0, true, 12, 1080, 1920, 1, 1));
    // Non-RMW Clear without fastEdge: 15 rejected, 16 admitted
    assert(!admit_ro174(false, false, false, 0, true, 15, 1080, 1920, 1, 0));
    assert(admit_ro174(false, false, false, 0, true, 16, 1080, 1920, 1, 0));
    // P3 dedicated IOSurface checks
    FakeTex ok{false, false, false, true, 1080, 1920, 0, 4352, 4, 4352ull * 1920ull};
    assert(pad_owned(ok, 1080, 1920));
    FakeTex bad;
    bad = ok; bad.hasParent = true; assert(!pad_owned(bad, 1080, 1920));
    bad = ok; bad.bufferBacked = true; assert(!pad_owned(bad, 1080, 1920));
    bad = ok; bad.memoryless = true; assert(!pad_owned(bad, 1080, 1920));
    bad = ok; bad.hasIOSurface = false; assert(!pad_owned(bad, 1080, 1920));
    bad = ok; bad.offset = 64; assert(!pad_owned(bad, 1080, 1920));
    bad = ok; bad.pitch = 4320; assert(!pad_owned(bad, 1080, 1920));
    bad = ok; bad.backingLen = 4352ull * 1920ull - 4; assert(!pad_owned(bad, 1080, 1920));
    printf("ALL_RO174_MTL_POLICY_TESTS_PASSED\n");
    return 0;
}
