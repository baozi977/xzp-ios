// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>

namespace Display {

// Bounded persistent kernel IOSurface read-mapping cache.
// Eliminates per-swap createMappingInTask(kernel_task) + unmap TLB shootdowns
// while preserving kIOMemoryIncoherentIOFlush cache invalidation on every swap.
template <class SurfaceT, class DescriptorT, class MapT, unsigned Capacity = 8>
class SonySurfaceMapCache {
public:
    struct Slot {
        bool valid = false;
        SurfaceT *surface = nullptr;
        DescriptorT *memory = nullptr;
        MapT *map = nullptr;
        uint32_t surfaceID = 0;
        uint64_t physAddr0 = 0;
        uint64_t physLen0 = 0;
        uint64_t descriptorLength = 0;
        uint64_t rowBytes = 0;
        uint64_t sourceBytes = 0;
        uint64_t lastUsedTick = 0;
    };

private:
    Slot fSlots[Capacity]{};
    uint64_t fTick = 0;
    uint64_t fHits = 0;
    uint64_t fMisses = 0;
    uint64_t fEvictions = 0;
    uint64_t fInvalidations = 0;

    template <class Ops>
    void releaseSlot(Slot &s, Ops &ops) {
        if (!s.valid) return;
        if (s.map) {
            ops.releaseMap(s.map);
            s.map = nullptr;
        }
        if (s.memory) {
            ops.completeDescriptor(s.memory);
            ops.releaseDescriptor(s.memory);
            s.memory = nullptr;
        }
        if (s.surface) {
            ops.decrementSurfaceUse(s.surface);
            ops.releaseSurface(s.surface);
            s.surface = nullptr;
        }
        s = Slot{};
    }

public:
    uint64_t hits() const { return fHits; }
    uint64_t misses() const { return fMisses; }
    uint64_t evictions() const { return fEvictions; }
    uint64_t invalidations() const { return fInvalidations; }

    unsigned activeCount() const {
        unsigned n = 0;
        for (unsigned i = 0; i < Capacity; ++i) {
            if (fSlots[i].valid) ++n;
        }
        return n;
    }

    template <class Ops>
    void invalidateSurface(SurfaceT *surface, uint32_t surfaceID, Ops &ops) {
        for (unsigned i = 0; i < Capacity; ++i) {
            auto &s = fSlots[i];
            if (!s.valid) continue;
            if ((surface && s.surface == surface) || (surfaceID && s.surfaceID == surfaceID)) {
                releaseSlot(s, ops);
                ++fInvalidations;
            }
        }
    }

    template <class Ops>
    void invalidateAll(Ops &ops) {
        for (unsigned i = 0; i < Capacity; ++i) {
            releaseSlot(fSlots[i], ops);
        }
    }

    template <class Ops>
    const uint8_t *acquire(
        SurfaceT *surface,
        DescriptorT *memory,
        uint32_t surfaceID,
        uint64_t rowBytes,
        uint64_t sourceBytes,
        Ops &ops,
        int *statusOut = nullptr)
    {
        if (statusOut) *statusOut = 0;
        if (!surface || !memory || !surfaceID || !rowBytes || !sourceBytes) {
            if (statusOut) *statusOut = -1;
            return nullptr;
        }
        const uint64_t descLen = ops.descriptorLength(memory);
        if (descLen < sourceBytes) {
            if (statusOut) *statusOut = -1;
            return nullptr;
        }

        for (unsigned i = 0; i < Capacity; ++i) {
            auto &s = fSlots[i];
            if (!s.valid) continue;
            if (s.surface == surface || s.surfaceID == surfaceID) {
                uint64_t curPhysLen0 = 0;
                uint64_t curPhysAddr0 = (s.surface == surface && s.memory == memory)
                    ? ops.firstPhysicalSegment(memory, &curPhysLen0)
                    : 0;
                const bool exactMatch =
                    s.surface == surface &&
                    s.memory == memory &&
                    s.surfaceID == surfaceID &&
                    s.physAddr0 != 0 &&
                    s.physAddr0 == curPhysAddr0 &&
                    s.physLen0 == curPhysLen0 &&
                    s.descriptorLength == descLen &&
                    s.rowBytes == rowBytes &&
                    s.sourceBytes == sourceBytes &&
                    s.map != nullptr &&
                    ops.mapLength(s.map) >= sourceBytes;
                if (exactMatch) {
                    int syncStatus = ops.flushIncoherent(memory, sourceBytes);
                    if (syncStatus != 0) {
                        releaseSlot(s, ops);
                        ++fInvalidations;
                        if (statusOut) *statusOut = syncStatus;
                        return nullptr;
                    }
                    s.lastUsedTick = ++fTick;
                    ++fHits;
                    return ops.mapVirtualAddress(s.map);
                }
                releaseSlot(s, ops);
                ++fInvalidations;
            }
        }

        unsigned target = Capacity;
        for (unsigned i = 0; i < Capacity; ++i) {
            if (!fSlots[i].valid) {
                target = i;
                break;
            }
        }
        if (target == Capacity) {
            target = 0;
            for (unsigned i = 1; i < Capacity; ++i) {
                if (fSlots[i].lastUsedTick < fSlots[target].lastUsedTick) {
                    target = i;
                }
            }
            releaseSlot(fSlots[target], ops);
            ++fEvictions;
        }

        int prepStatus = ops.prepareDescriptor(memory);
        if (prepStatus != 0) {
            if (statusOut) *statusOut = prepStatus;
            return nullptr;
        }
        uint64_t physLen0 = 0;
        uint64_t physAddr0 = ops.firstPhysicalSegment(memory, &physLen0);
        if (!physAddr0 || !physLen0) {
            ops.completeDescriptor(memory);
            if (statusOut) *statusOut = -2;
            return nullptr;
        }
        int syncStatus = ops.flushIncoherent(memory, sourceBytes);
        if (syncStatus != 0) {
            ops.completeDescriptor(memory);
            if (statusOut) *statusOut = syncStatus;
            return nullptr;
        }
        MapT *map = ops.createKernelReadMap(memory, sourceBytes);
        if (!map || ops.mapLength(map) < sourceBytes || !ops.mapVirtualAddress(map)) {
            if (map) ops.releaseMap(map);
            ops.completeDescriptor(memory);
            if (statusOut) *statusOut = -3;
            return nullptr;
        }

        ops.retainSurface(surface);
        ops.incrementSurfaceUse(surface);
        ops.retainDescriptor(memory);

        auto &dst = fSlots[target];
        dst.valid = true;
        dst.surface = surface;
        dst.memory = memory;
        dst.map = map;
        dst.surfaceID = surfaceID;
        dst.physAddr0 = physAddr0;
        dst.physLen0 = physLen0;
        dst.descriptorLength = descLen;
        dst.rowBytes = rowBytes;
        dst.sourceBytes = sourceBytes;
        dst.lastUsedTick = ++fTick;
        ++fMisses;
        return ops.mapVirtualAddress(map);
    }
};

} // namespace Display
