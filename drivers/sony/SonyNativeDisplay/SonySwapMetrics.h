// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>

namespace Display {

// Heap-member swap timing aggregator (zero dynamic allocation, zero kernel stack arrays).
struct SonySwapMetricsSummary {
    uint64_t totalCount = 0;
    uint32_t windowCount = 0;
    uint64_t cumulativeMeanUs = 0;
    uint64_t windowMeanUs = 0;
    uint32_t p95Us = 0;
    uint32_t maxUs = 0;
    uint32_t gateMaxUs = 0;
    uint64_t stageMeanUs = 0;
    uint64_t drainMeanUs = 0;
    uint64_t presentMeanUs = 0;
    uint32_t hashMaxUs = 0;
};

template <unsigned WindowCapacity = 512>
class SonySwapMetrics {
    uint32_t fSamplesUs[WindowCapacity]{};
    uint32_t fSortScratch[WindowCapacity]{};
    uint64_t fTotalCount = 0;
    uint64_t fTotalSumSwapUs = 0;
    uint32_t fWindowCount = 0;
    uint32_t fRingHead = 0;
    uint32_t fRingCount = 0;
    uint64_t fWindowSumSwapUs = 0;
    uint64_t fWindowSumStageUs = 0;
    uint64_t fWindowSumDrainUs = 0;
    uint64_t fWindowSumPresentUs = 0;
    uint32_t fWindowMaxSwapUs = 0;
    uint32_t fWindowMaxGateUs = 0;
    uint32_t fWindowMaxHashUs = 0;
    uint64_t fLastEmitNs = 0;

    static uint32_t clampUs(uint64_t ns) {
        uint64_t us = (ns + 500ULL) / 1000ULL;
        return us > 0xffffffffULL ? 0xffffffffu : (uint32_t)us;
    }

public:
    void reset() { *this = SonySwapMetrics{}; }

    uint64_t totalCount() const { return fTotalCount; }
    uint32_t windowCount() const { return fWindowCount; }

    void recordNs(
        uint64_t swapNs,
        uint64_t gateNs,
        uint64_t stageNs,
        uint64_t drainNs,
        uint64_t presentNs,
        uint64_t hashNs)
    {
        const uint32_t swapUs = clampUs(swapNs);
        const uint32_t gateUs = clampUs(gateNs);
        const uint32_t stageUs = clampUs(stageNs);
        const uint32_t drainUs = clampUs(drainNs);
        const uint32_t presentUs = clampUs(presentNs);
        const uint32_t hashUs = clampUs(hashNs);

        ++fTotalCount;
        fTotalSumSwapUs += swapUs;
        ++fWindowCount;
        fWindowSumSwapUs += swapUs;
        fWindowSumStageUs += stageUs;
        fWindowSumDrainUs += drainUs;
        fWindowSumPresentUs += presentUs;
        if (swapUs > fWindowMaxSwapUs) fWindowMaxSwapUs = swapUs;
        if (gateUs > fWindowMaxGateUs) fWindowMaxGateUs = gateUs;
        if (hashUs > fWindowMaxHashUs) fWindowMaxHashUs = hashUs;

        const uint32_t pos = (fRingHead + fRingCount) % WindowCapacity;
        fSamplesUs[pos] = swapUs;
        if (fRingCount < WindowCapacity) ++fRingCount;
        else fRingHead = (fRingHead + 1) % WindowCapacity;
    }

    bool due(uint64_t nowNs, uint64_t intervalNs = 5000000000ULL) const {
        if (!fWindowCount) return false;
        if (fTotalCount == 8 && !fLastEmitNs) return true;
        if (!fLastEmitNs) return nowNs > 0 && fWindowCount >= 30;
        return nowNs >= fLastEmitNs && (nowNs - fLastEmitNs) >= intervalNs;
    }

    bool flush(uint64_t nowNs, SonySwapMetricsSummary &out) {
        if (!fWindowCount || !fRingCount || !fTotalCount) return false;
        for (uint32_t i = 0; i < fRingCount; ++i) {
            fSortScratch[i] = fSamplesUs[(fRingHead + i) % WindowCapacity];
        }
        for (uint32_t gap = fRingCount >> 1; gap > 0; gap >>= 1) {
            for (uint32_t i = gap; i < fRingCount; ++i) {
                uint32_t tmp = fSortScratch[i];
                uint32_t j = i;
                while (j >= gap && fSortScratch[j - gap] > tmp) {
                    fSortScratch[j] = fSortScratch[j - gap];
                    j -= gap;
                }
                fSortScratch[j] = tmp;
            }
        }
        const uint32_t p95Idx = ((fRingCount - 1u) * 95u) / 100u;
        out.totalCount = fTotalCount;
        out.windowCount = fWindowCount;
        out.cumulativeMeanUs = fTotalSumSwapUs / fTotalCount;
        out.windowMeanUs = fWindowSumSwapUs / fWindowCount;
        out.p95Us = fSortScratch[p95Idx];
        out.maxUs = fWindowMaxSwapUs;
        out.gateMaxUs = fWindowMaxGateUs;
        out.stageMeanUs = fWindowSumStageUs / fWindowCount;
        out.drainMeanUs = fWindowSumDrainUs / fWindowCount;
        out.presentMeanUs = fWindowSumPresentUs / fWindowCount;
        out.hashMaxUs = fWindowMaxHashUs;

        fWindowCount = 0;
        fRingHead = 0;
        fRingCount = 0;
        fWindowSumSwapUs = 0;
        fWindowSumStageUs = 0;
        fWindowSumDrainUs = 0;
        fWindowSumPresentUs = 0;
        fWindowMaxSwapUs = 0;
        fWindowMaxGateUs = 0;
        fWindowMaxHashUs = 0;
        if (nowNs) fLastEmitNs = nowNs;
        return true;
    }
};

} // namespace Display
