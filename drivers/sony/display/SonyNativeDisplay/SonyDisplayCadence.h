// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace SonyDisplay {

struct CadenceSummary {
    uint32_t n = 0;
    uint32_t act = 0;
    uint32_t fps10 = 0;
    uint32_t minUs = 0;
    uint32_t p50Us = 0;
    uint32_t p95Us = 0;
    uint32_t maxUs = 0;
    uint32_t b17 = 0;
    uint32_t b25 = 0;
    uint32_t b35 = 0;
    uint32_t b50 = 0;
    uint32_t gt50 = 0;
    uint32_t realFps10 = 0;
    uint32_t distinctFrames = 0;
    uint32_t stalls = 0;
    uint32_t stallMaxUs = 0;
};

struct CadenceTracker {
    static constexpr uint32_t MaxSamples = 512;
    static constexpr uint32_t ActiveMaxUs = 200000u;
    static constexpr uint32_t StallMaxUs = 5000000u;

    uint64_t prevDoneNs = 0;
    uint64_t actSumUs = 0;
    uint32_t totalFrames = 0;
    uint32_t activeFrames = 0;
    uint32_t minUs = 0xffffffffu;
    uint32_t maxUs = 0;
    uint32_t b17 = 0;
    uint32_t b25 = 0;
    uint32_t b35 = 0;
    uint32_t b50 = 0;
    uint32_t gt50 = 0;
    uint32_t stallCount = 0;
    uint64_t stallSumUs = 0;
    uint32_t stallMaxUs = 0;
    uint32_t distinctFrames = 0;
    uint32_t lastSourceID = 0;
    uint32_t lastSequence = 0;
    bool hasLastFrameId = false;
    uint32_t sampleCount = 0;
    uint32_t samples[MaxSamples]{};

    void recordFrame(uint64_t doneNs, uint32_t sourceID = 0, uint32_t sequence = 0) {
        ++totalFrames;
        if ((sourceID == 0 && sequence == 0) || !hasLastFrameId ||
            sourceID != lastSourceID || sequence != lastSequence) {
            ++distinctFrames;
            lastSourceID = sourceID;
            lastSequence = sequence;
            hasLastFrameId = true;
        }
        if (prevDoneNs && doneNs > prevDoneNs) {
            const uint64_t dtUs64 = (doneNs - prevDoneNs) / 1000ULL;
            if (dtUs64 > 0 && dtUs64 < ActiveMaxUs) {
                const uint32_t dtUs = uint32_t(dtUs64);
                ++activeFrames;
                actSumUs += dtUs;
                if (dtUs < minUs) minUs = dtUs;
                if (dtUs > maxUs) maxUs = dtUs;
                if (dtUs <= 18500u) ++b17;
                else if (dtUs <= 25000u) ++b25;
                else if (dtUs <= 35000u) ++b35;
                else if (dtUs <= 50000u) ++b50;
                else ++gt50;
                if (sampleCount < MaxSamples) samples[sampleCount++] = dtUs;
            } else if (dtUs64 >= ActiveMaxUs && dtUs64 < StallMaxUs) {
                const uint32_t stallUs = uint32_t(dtUs64);
                ++stallCount;
                stallSumUs += dtUs64;
                if (stallUs > stallMaxUs) stallMaxUs = stallUs;
            }
        }
        prevDoneNs = doneNs;
    }

    void resetCounters(bool hardReset) {
        actSumUs = 0;
        totalFrames = 0;
        activeFrames = 0;
        minUs = 0xffffffffu;
        maxUs = 0;
        b17 = 0;
        b25 = 0;
        b35 = 0;
        b50 = 0;
        gt50 = 0;
        stallCount = 0;
        stallSumUs = 0;
        stallMaxUs = 0;
        distinctFrames = 0;
        sampleCount = 0;
        if (hardReset) {
            prevDoneNs = 0;
            lastSourceID = 0;
            lastSequence = 0;
            hasLastFrameId = false;
        }
    }

    CadenceSummary flushWindow(bool hardReset = false) {
        CadenceSummary out{};
        out.n = totalFrames;
        out.act = activeFrames;
        out.b17 = b17;
        out.b25 = b25;
        out.b35 = b35;
        out.b50 = b50;
        out.gt50 = gt50;
        out.distinctFrames = distinctFrames;
        out.stalls = stallCount;
        out.stallMaxUs = stallMaxUs;
        const uint64_t realNum = uint64_t(activeFrames) + uint64_t(stallCount);
        const uint64_t realDenUs = actSumUs + stallSumUs;
        if (realNum > 0 && realDenUs > 0) {
            out.realFps10 = uint32_t((realNum * 10000000ULL + (realDenUs / 2ULL)) / realDenUs);
        }
        if (activeFrames > 0 && actSumUs > 0) {
            out.fps10 = uint32_t((uint64_t(activeFrames) * 10000000ULL + (actSumUs / 2ULL)) / actSumUs);
            out.minUs = minUs;
            out.maxUs = maxUs;
            if (sampleCount > 0) {
                for (uint32_t i = 1; i < sampleCount; ++i) {
                    const uint32_t key = samples[i];
                    uint32_t j = i;
                    while (j > 0 && samples[j - 1u] > key) {
                        samples[j] = samples[j - 1u];
                        --j;
                    }
                    samples[j] = key;
                }
                out.p50Us = samples[((sampleCount - 1u) * 50u) / 100u];
                out.p95Us = samples[((sampleCount - 1u) * 95u) / 100u];
            }
        }
        resetCounters(hardReset);
        return out;
    }
};

enum class ControlCmd : uint8_t { Invalid = 0, Capture = 1, Reset = 2 };

inline ControlCmd parseControlCommand(const char *buf, size_t len) {
    if (!buf || !len) return ControlCmd::Invalid;
    size_t start = 0;
    while (start < len && (buf[start] == ' ' || buf[start] == '\t')) ++start;
    while (len > start && (buf[len - 1] == '\n' || buf[len - 1] == '\r' ||
                           buf[len - 1] == ' ' || buf[len - 1] == '\t' || buf[len - 1] == '\0')) {
        --len;
    }
    const size_t n = len - start;
    if (n == 7) {
        const char *ref = "capture";
        bool eq = true;
        for (size_t i = 0; i < 7; ++i) if (buf[start + i] != ref[i]) { eq = false; break; }
        if (eq) return ControlCmd::Capture;
    } else if (n == 5) {
        const char *ref = "reset";
        bool eq = true;
        for (size_t i = 0; i < 5; ++i) if (buf[start + i] != ref[i]) { eq = false; break; }
        if (eq) return ControlCmd::Reset;
    }
    return ControlCmd::Invalid;
}

} // namespace SonyDisplay
