/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <stdint.h>

namespace SonyCoherence {
// Audited directly from iOS 18.7.10 kernelcache (apple-surface-abi.json +
// IOSurface::nativeMarkGPUWrite / IOSurface::lock / IOSurface::unlock):
// - +0x178: pointer to IOSurface shared memory block (+0x0c seed, +0x10 cpuUnlockSeed)
// - +0x22c: active CPU read-write lock count (writeLockCount)
// - +0x3b8: cache flags (bit 4 = 0x10 set by nativeMarkGPUWrite(1,1), cleared by IOSurface::lock)
enum : uintptr_t {
    SharedPtrOffset = 0x178,
    SeedOffset = 0x0c,
    CPUUnlockSeedOffset = 0x10,
    WriteLockCountOffset = 0x22c,
    CacheFlagsOffset = 0x3b8,
};
constexpr uint32_t NeedsCPUInvalidationBit = 0x10u;

struct SurfaceState {
    bool valid = false;
    uint32_t writeLocks = 0;
    uint32_t cacheFlags = 0;
    uint32_t seed = 0;
    uint32_t unlockSeed = 0;
};

inline SurfaceState readSurfaceState(const void *surfaceObj) {
    SurfaceState out{};
    if (!surfaceObj || (reinterpret_cast<uintptr_t>(surfaceObj) & 7u) != 0u) return out;
    const auto *base = reinterpret_cast<const uint8_t *>(surfaceObj);
    const auto *shared = __atomic_load_n(
        reinterpret_cast<const uint8_t *const *>(base + SharedPtrOffset), __ATOMIC_ACQUIRE);
    if (!shared || (reinterpret_cast<uintptr_t>(shared) & 3u) != 0u) return out;
    const uint32_t u0 = __atomic_load_n(reinterpret_cast<const uint32_t *>(shared + CPUUnlockSeedOffset), __ATOMIC_ACQUIRE);
    const uint32_t s0 = __atomic_load_n(reinterpret_cast<const uint32_t *>(shared + SeedOffset), __ATOMIC_ACQUIRE);
    out.writeLocks = __atomic_load_n(reinterpret_cast<const uint32_t *>(base + WriteLockCountOffset), __ATOMIC_ACQUIRE);
    out.cacheFlags = __atomic_load_n(reinterpret_cast<const uint32_t *>(base + CacheFlagsOffset), __ATOMIC_ACQUIRE);
    const uint32_t s1 = __atomic_load_n(reinterpret_cast<const uint32_t *>(shared + SeedOffset), __ATOMIC_ACQUIRE);
    const uint32_t u1 = __atomic_load_n(reinterpret_cast<const uint32_t *>(shared + CPUUnlockSeedOffset), __ATOMIC_ACQUIRE);
    if (s0 != s1 || u0 != u1) return out;
    out.seed = s1;
    out.unlockSeed = u1;
    out.valid = true;
    return out;
}

inline bool canSkipDisplayIOStore(const SurfaceState &s, bool synchronizedOnce, uint32_t lastCleanedUnlockSeed) {
    return synchronizedOnce && s.valid && s.writeLocks == 0u &&
           (s.cacheFlags & NeedsCPUInvalidationBit) != 0u &&
           s.unlockSeed == lastCleanedUnlockSeed;
}

inline bool canSkipGPUWaitPreKick(const SurfaceState &s, bool coherent, bool wasFlushed,
    uint32_t lastSeed, uint32_t lastUnlockSeed, bool gpuWrites) {
    return coherent && s.valid && s.writeLocks == 0u &&
           s.seed == lastSeed && s.unlockSeed == lastUnlockSeed &&
           (!gpuWrites || wasFlushed);
}
} // namespace SonyCoherence
