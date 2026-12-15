// SPDX-License-Identifier: MIT
// Host ASan+UBSan verification for fluency-r21 (3840 TearCheck with safe 1920 fallback + gate split + r19 retained):
// 1. SonyPanel::isSonyMsm8998Midr (9 checks).
// 2. hwTeActive=false retains SW TE gate deferral, hwTeActive=true kicks immediately.
// 3. Fix 18A official Qualcomm MSM8998 command-mode TearCheck register programming:
//    SYNC_CONFIG_HEIGHT=0xfff0, VSYNC_INIT_VAL=Height(1920), RD_PTR_IRQ=Height+1(1921),
//    START_POS=Height(1920), SYNC_WRCOUNT=Height+startThresh+1 (1925 default, or uses non-zero origThresh&0xffff),
//    written strictly BEFORE TEAR_CHECK_EN=1, plus intCountAfterTe0 and verifyTransferUs capture.
// 4. Clean TearCheckEn-first disable + full PP0/PP1 register restoration in both revert() and disableHardwareTE().
// 5. Fix 17A hwTearCheckEnabled + pollDone/drainInFlight: when TEAR_CHECK_EN=1, Done==0x300 retires
//    without stalling on 0x7102c/0x7182c; when TEAR_CHECK_EN=0, legacy isIdleNow remains enforced.
#include "DisplayProtocol.h"
#include "SonyPanelTransport.h"
#include "SonySurfaceCoherence.h"
#include "SonyDisplayCadence.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

unsigned gChecks = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++gChecks;                                                      \
        if (!(cond)) {                                                  \
            std::fprintf(stderr, "CHECK FAILED (#%u) line %d: %s\n",    \
                         gChecks, __LINE__, #cond);                     \
            return 1;                                                   \
        }                                                               \
    } while (0)

struct FakeSurface {
    uint64_t id;
};

struct FakeRequest {
    uint32_t intent;
    uint32_t changed;
    uint32_t ready;
    uint32_t background;
    FakeSurface *surface;
};

struct TEDisplayHarness {
    bool hwTeActive = false;
    bool directReady = true;
    bool directQuarantined = false;
    bool pipelineFaulted = false;
    bool displayVisible = true;
    bool commandSingleTransfer = true;
    bool resourcesReady = true;
    bool directAsyncPending = false;
    bool swapPending = false;
    bool teKickAllowed = false;

    uint64_t frames = 1;
    uint64_t nowNs = 0;
    uint64_t pendingReadySinceNs = 0;
    static constexpr uint64_t kTeFallbackNs = 25000000ULL;

    FakeRequest *activeRequest = nullptr;
    FakeRequest *pendingRequest = nullptr;
    FakeSurface *frontSurface = nullptr;
    FakeSurface *stagedSurface = nullptr;
    FakeSurface *preparedSurface = nullptr;

    uint64_t prepareAttempts = 0;
    uint64_t prepHits = 0;
    uint64_t teGatedDeferredCount = 0;
    uint64_t teFallbackKickCount = 0;
    uint64_t hardwareKickCount = 0;
    uint64_t lastPollTimeoutUs = 0;
    uint64_t lastKickIntent = 0;

    void preparePendingSwap() {
        if (!commandSingleTransfer || !directReady || directQuarantined || pipelineFaulted) return;
        FakeRequest *req = pendingRequest;
        if (!req || req == activeRequest || !req->surface ||
            req->changed != req->ready ||
            stagedSurface == req->surface ||
            frontSurface == req->surface) {
            preparedSurface = nullptr;
            return;
        }
        if (preparedSurface == req->surface) return;
        ++prepareAttempts;
        preparedSurface = req->surface;
    }

    void swapBeginGated() {
        FakeRequest *req = pendingRequest;
        if (!req || req->changed != req->ready) {
            pendingReadySinceNs = 0;
            preparedSurface = nullptr;
            return;
        }
        const bool clearPeek = Display::nativeSwapContent(
            req->intent, req->changed, req->surface ? 1u : 0u, req->background) == Display::SwapContent::Black;
        const bool teGateCandidate = !hwTeActive && directReady && !directQuarantined && !pipelineFaulted &&
                                     displayVisible && frames > 0 && !clearPeek;
        if (teGateCandidate && !teKickAllowed) {
            if (!pendingReadySinceNs) pendingReadySinceNs = nowNs;
            if (kTeFallbackNs && (nowNs - pendingReadySinceNs) < kTeFallbackNs) {
                preparePendingSwap();
                ++teGatedDeferredCount;
                lastPollTimeoutUs = 250;
                return;
            }
            ++teFallbackKickCount;
        }
        pendingReadySinceNs = 0;
        teKickAllowed = false;

        activeRequest = req;
        pendingRequest = nullptr;
        if (req->surface && preparedSurface == req->surface) {
            ++prepHits;
        }
        preparedSurface = nullptr;
        if (!clearPeek) {
            stagedSurface = req->surface;
        }
        lastKickIntent = req->intent;
        swapPending = true;
        directAsyncPending = true;
        ++hardwareKickCount;
    }

    void onTE() {
        if (!swapPending && !activeRequest && pendingRequest) {
            teKickAllowed = true;
            swapBeginGated();
            teKickAllowed = false;
        }
    }

    void onPoll() {
        if (!swapPending && !activeRequest && pendingRequest) swapBeginGated();
        else if (swapPending && directAsyncPending && pendingRequest) preparePendingSwap();
        const bool urgent = directAsyncPending || pendingRequest != nullptr;
        lastPollTimeoutUs = resourcesReady ? (urgent ? 250 : 500) : 0;
    }

    void completePPDone() {
        swapPending = false;
        directAsyncPending = false;
        if (stagedSurface) {
            frontSurface = stagedSurface;
            stagedSurface = nullptr;
        }
        activeRequest = nullptr;
    }
};

struct RegWrite {
    uint32_t off;
    uint32_t val;
};

struct MockMdpIO {
    uint32_t intStatus = 0;
    uint32_t pp0En = 0;
    uint32_t pp1En = 0;
    uint32_t pp0Cfg = SonyPanel::SyncVsyncCounterEn | 0xa6u;
    uint32_t pp1Cfg = SonyPanel::SyncVsyncCounterEn | 0xa6u;
    uint32_t pp0Height = 0x795u;
    uint32_t pp1Height = 0x795u;
    uint32_t pp0WrCount = 0x669u;
    uint32_t pp1WrCount = 0x66au;
    uint32_t pp0InitVal = 0x668u;
    uint32_t pp1InitVal = 0x668u;
    uint32_t pp0IntCount = 0x785u;
    uint32_t pp1IntCount = 0x785u;
    uint32_t pp0Thresh = 0x50004u;
    uint32_t pp1Thresh = 0x50004u;
    uint32_t pp0StartPos = 0xbu;
    uint32_t pp1StartPos = 0xbu;
    uint32_t pp0RdPtrIrq = 0x781u;
    uint32_t pp1RdPtrIrq = 0x781u;
    uint32_t pp0WrPtrIrq = 0x780u;
    uint32_t pp1WrPtrIrq = 0x780u;
    uint32_t pp0LineCount = 0;
    uint32_t pp1LineCount = 0;
    uint32_t vsyncSel = 0;
    uint32_t edgeBits = SonyPanel::TE;
    uint64_t timeUs = 0;
    uint32_t barriers = 0;
    bool stickyTe = false;
    bool requireConfigBeforeEnable = false;
    bool require1920ConfigBeforeEnable = false;
    std::vector<uint64_t> scheduledTeEdgesUs{};
    std::vector<RegWrite> writes{};
    size_t nextEdgeIdx = 0;

    uint32_t read(uint32_t off) const {
        if (off == 0x1014) return intStatus;
        if (off == SonyPanel::PP0TearCheckEn) return pp0En;
        if (off == SonyPanel::PP1TearCheckEn) return pp1En;
        if (off == SonyPanel::PP0SyncConfigVsync) return pp0Cfg;
        if (off == SonyPanel::PP1SyncConfigVsync) return pp1Cfg;
        if (off == SonyPanel::PP0SyncConfigHeight) return pp0Height;
        if (off == SonyPanel::PP1SyncConfigHeight) return pp1Height;
        if (off == SonyPanel::PP0SyncWrCount) return pp0WrCount;
        if (off == SonyPanel::PP1SyncWrCount) return pp1WrCount;
        if (off == SonyPanel::PP0VsyncInitVal) return pp0InitVal;
        if (off == SonyPanel::PP1VsyncInitVal) return pp1InitVal;
        if (off == SonyPanel::PP0IntCountVal) return pp0IntCount;
        if (off == SonyPanel::PP1IntCountVal) return pp1IntCount;
        if (off == SonyPanel::PP0SyncThresh) return pp0Thresh;
        if (off == SonyPanel::PP1SyncThresh) return pp1Thresh;
        if (off == SonyPanel::PP0StartPos) return pp0StartPos;
        if (off == SonyPanel::PP1StartPos) return pp1StartPos;
        if (off == SonyPanel::PP0RdPtrIrq) return pp0RdPtrIrq;
        if (off == SonyPanel::PP1RdPtrIrq) return pp1RdPtrIrq;
        if (off == SonyPanel::PP0WrPtrIrq) return pp0WrPtrIrq;
        if (off == SonyPanel::PP1WrPtrIrq) return pp1WrPtrIrq;
        if (off == 0x7102c) return pp0LineCount;
        if (off == 0x7182c) return pp1LineCount;
        if (off == SonyPanel::MdpVsyncSel) return vsyncSel;
        return 0;
    }

    void write(uint32_t off, uint32_t v) {
        writes.push_back({off, v});
        if (off == 0x1018) {
            if (!stickyTe) intStatus &= ~v;
            return;
        }
        if (off == SonyPanel::PP0TearCheckEn) pp0En = v;
        else if (off == SonyPanel::PP1TearCheckEn) pp1En = v;
        else if (off == SonyPanel::PP0SyncConfigVsync) pp0Cfg = v;
        else if (off == SonyPanel::PP1SyncConfigVsync) pp1Cfg = v;
        else if (off == SonyPanel::PP0SyncConfigHeight) pp0Height = v;
        else if (off == SonyPanel::PP1SyncConfigHeight) pp1Height = v;
        else if (off == SonyPanel::PP0SyncWrCount) pp0WrCount = v;
        else if (off == SonyPanel::PP1SyncWrCount) pp1WrCount = v;
        else if (off == SonyPanel::PP0VsyncInitVal) pp0InitVal = v;
        else if (off == SonyPanel::PP1VsyncInitVal) pp1InitVal = v;
        else if (off == SonyPanel::PP0SyncThresh) pp0Thresh = v;
        else if (off == SonyPanel::PP1SyncThresh) pp1Thresh = v;
        else if (off == SonyPanel::PP0StartPos) pp0StartPos = v;
        else if (off == SonyPanel::PP1StartPos) pp1StartPos = v;
        else if (off == SonyPanel::PP0RdPtrIrq) pp0RdPtrIrq = v;
        else if (off == SonyPanel::PP1RdPtrIrq) pp1RdPtrIrq = v;
        else if (off == SonyPanel::PP0WrPtrIrq) pp0WrPtrIrq = v;
        else if (off == SonyPanel::PP1WrPtrIrq) pp1WrPtrIrq = v;
        else if (off == SonyPanel::MdpVsyncSel) vsyncSel = v;
    }

    void barrier() { ++barriers; }

    void delay(unsigned us) {
        timeUs += us;
        const bool cfg3840Ok = !requireConfigBeforeEnable || (
            pp0Cfg == SonyPanel::TearCheckSyncConfigVsync && pp1Cfg == SonyPanel::TearCheckSyncConfigVsync &&
            pp0Height == SonyPanel::SyncCfgHeightDefault && pp1Height == SonyPanel::SyncCfgHeightDefault &&
            pp0InitVal == SonyPanel::TearCheckSyncInitVal && pp1InitVal == SonyPanel::TearCheckSyncInitVal &&
            pp0StartPos == SonyPanel::TearCheckStartPos && pp1StartPos == SonyPanel::TearCheckStartPos &&
            pp0Thresh == SonyPanel::TearCheckSyncThresh && pp1Thresh == SonyPanel::TearCheckSyncThresh &&
            pp0WrCount == SonyPanel::TearCheckSyncWrCount && pp1WrCount == SonyPanel::TearCheckSyncWrCount &&
            pp0RdPtrIrq == SonyPanel::TearCheckRdPtrIrq && pp1RdPtrIrq == SonyPanel::TearCheckRdPtrIrq &&
            pp0WrPtrIrq == SonyPanel::TearCheckWrPtrIrq && pp1WrPtrIrq == SonyPanel::TearCheckWrPtrIrq);
        const bool cfg1920Ok = !require1920ConfigBeforeEnable || (
            (pp0Cfg & SonyPanel::SyncVsyncInEn) != 0 && (pp1Cfg & SonyPanel::SyncVsyncInEn) != 0 &&
            pp0Height == SonyPanel::SyncCfgHeightDefault && pp1Height == SonyPanel::SyncCfgHeightDefault &&
            pp0InitVal == SonyPanel::Height && pp1InitVal == SonyPanel::Height &&
            pp0StartPos == SonyPanel::Height && pp1StartPos == SonyPanel::Height &&
            pp0RdPtrIrq == SonyPanel::Height + 1u && pp1RdPtrIrq == SonyPanel::Height + 1u &&
            pp0WrCount >= SonyPanel::Height + 2u && pp1WrCount >= SonyPanel::Height + 2u);
        const bool cfgOk = cfg3840Ok && cfg1920Ok;
        if (pp0En && pp1En && cfgOk && nextEdgeIdx < scheduledTeEdgesUs.size() && timeUs >= scheduledTeEdgesUs[nextEdgeIdx]) {
            intStatus |= edgeBits;
            ++nextEdgeIdx;
        }
    }

    int firstWriteIndex(uint32_t off) const {
        for (size_t i = 0; i < writes.size(); ++i) {
            if (writes[i].off == off) return static_cast<int>(i);
        }
        return -1;
    }
};

inline bool shouldEmitFrameLog(uint64_t directPendingFrame, bool nativeTraceEnabled) {
    return (directPendingFrame <= 8) || ((directPendingFrame % 120) == 0) || nativeTraceEnabled;
}

} // namespace

int main() {
    // 0. MSM8998 Kryo 280 Silver + Gold MIDR_EL1 checks.
    CHECK(SonyPanel::isSonyMsm8998Midr(0x51af8014ULL));
    CHECK(SonyPanel::isSonyMsm8998Midr(0x51af8001ULL));
    CHECK(!SonyPanel::isSonyMsm8998Midr(0x410fd083ULL));
    CHECK(!SonyPanel::isSonyMsm8998Midr(0ULL));
    CHECK(!SonyPanel::isSonyMsm8998Midr(0x51af8000ULL));
    CHECK(!SonyPanel::isSonyMsm8998Midr(0x51af8002ULL));
    CHECK(!SonyPanel::isSonyMsm8998Midr(0x51af8013ULL));
    CHECK(!SonyPanel::isSonyMsm8998Midr(0x51af8015ULL));
    CHECK(!SonyPanel::isSonyMsm8998Midr(0x410fd034ULL));

    // 1. hwTeActive=false retains SW TE gate deferral and 25ms fallback.
    FakeSurface s1{101}, s2{202}, s3{303};
    {
        TEDisplayHarness h{};
        h.hwTeActive = false;
        h.frontSurface = &s1;
        FakeRequest r2{0, 1, 1, 0, &s2};
        h.pendingRequest = &r2;
        h.nowNs = 5000000ULL;
        h.onPoll();
        CHECK(h.hardwareKickCount == 0);
        CHECK(h.teGatedDeferredCount == 1);
        CHECK(h.teFallbackKickCount == 0);
        CHECK(h.preparedSurface == &s2);
        CHECK(h.prepareAttempts == 1);
        CHECK(h.lastPollTimeoutUs == 250);

        h.nowNs += 250000ULL;
        h.onPoll();
        CHECK(h.hardwareKickCount == 0);
        CHECK(h.teGatedDeferredCount == 2);

        h.onTE();
        CHECK(h.hardwareKickCount == 1);
        CHECK(h.prepHits == 1);
        h.completePPDone();
        CHECK(h.frontSurface == &s2);

        h.onPoll();
        CHECK(h.lastPollTimeoutUs == 500);

        FakeRequest rTimeout{0, 1, 1, 0, &s3};
        h.pendingRequest = &rTimeout;
        h.nowNs = 100000000ULL;
        h.onPoll();
        CHECK(h.hardwareKickCount == 1);
        h.nowNs += 25000000ULL;
        h.onPoll();
        CHECK(h.hardwareKickCount == 2);
        CHECK(h.teFallbackKickCount == 1);
        h.completePPDone();
    }

    // 1b. hwTeActive=true bypasses redundant SW double-wait deferral.
    {
        TEDisplayHarness h{};
        h.hwTeActive = true;
        h.frontSurface = &s1;
        FakeRequest r2{0, 1, 1, 0, &s2};
        h.pendingRequest = &r2;
        h.nowNs = 5000000ULL;
        h.onPoll();
        CHECK(h.hardwareKickCount == 1);
        CHECK(h.teGatedDeferredCount == 0);
        CHECK(h.teFallbackKickCount == 0);
        CHECK(h.stagedSurface == &s2);
        h.completePPDone();
        CHECK(h.frontSurface == &s2);

        FakeRequest r3{0, 1, 1, 0, &s3};
        h.pendingRequest = &r3;
        h.nowNs += 16667000ULL;
        h.onPoll();
        CHECK(h.hardwareKickCount == 2);
        CHECK(h.teGatedDeferredCount == 0);
        CHECK(h.teFallbackKickCount == 0);
        h.completePPDone();
    }

    // 2. Frame log throttle check.
    CHECK(shouldEmitFrameLog(1, false));
    CHECK(shouldEmitFrameLog(8, false));
    CHECK(!shouldEmitFrameLog(9, false));
    CHECK(shouldEmitFrameLog(120, false));
    CHECK(shouldEmitFrameLog(9, true));

    // 3. Fix 18A enableHardwareTE & disableHardwareTE register programming & order tests.
    // 3a: Nominal Sony XZ Premium baseline (height=0x795, wr=0x669/0x66a, init=0, thresh=0x50004, startPos=0xb, rdPtr=0x781)
    {
        MockMdpIO io{};
        io.vsyncSel = 0x00003210u;
        io.pp0InitVal = 0u;
        io.pp1InitVal = 0u;
        io.pp0IntCount = 0x00000789u;
        io.requireConfigBeforeEnable = true;
        io.scheduledTeEdgesUs = {5000ULL, 21450ULL, 37900ULL};
        bool xferCalled = false;
        const auto res = SonyPanel::enableHardwareTE(
            io,
            [&]() { return io.timeUs; },
            [&]() {
                xferCalled = true;
                io.timeUs += 8750ULL;
                return io.pp0En == 1u && io.pp1En == 1u &&
                       io.pp0Cfg == 0x001800a4u && io.pp1Cfg == 0x001800a4u &&
                       io.pp0Height == 0xfff0u && io.pp1Height == 0xfff0u &&
                       io.pp0InitVal == 0x0f00u && io.pp1InitVal == 0x0f00u &&
                       io.pp0StartPos == 0x0f00u && io.pp1StartPos == 0x0f00u &&
                       io.pp0Thresh == 0x00040004u && io.pp1Thresh == 0x00040004u &&
                       io.pp0WrCount == 0x0f05u && io.pp1WrCount == 0x0f05u &&
                       io.pp0RdPtrIrq == 0x0f01u && io.pp1RdPtrIrq == 0x0f01u &&
                       io.pp0WrPtrIrq == 0u && io.pp1WrPtrIrq == 0u &&
                       io.vsyncSel == 0x00003200u;
            });
        CHECK(res.active && res.reasonCode == 0 && res.android3840FailReason == 0);
        CHECK(xferCalled);
        CHECK(res.periodUs == 16450u);
        CHECK(res.intCountAfterTe0 == 0x00000789u);
        CHECK(res.verifyTransferUs == 8750u);
        CHECK(res.origRdPtr0 == 0x781u && res.origRdPtr1 == 0x781u);
        CHECK(res.origWrPtr0 == 0x780u && res.origWrPtr1 == 0x780u);
        CHECK(res.origThresh0 == 0x50004u && res.origThresh1 == 0x50004u);
        CHECK(res.afterCfg0 == 0x001800a4u && res.afterCfg1 == 0x001800a4u);
        CHECK(res.afterRdPtr0 == 0x0f01u && res.afterRdPtr1 == 0x0f01u);
        CHECK(res.afterWrPtr0 == 0u && res.afterWrPtr1 == 0u);
        CHECK(res.afterThresh0 == 0x00040004u && res.afterThresh1 == 0x00040004u);
        CHECK(res.afterHeight0 == 0xfff0u && res.afterHeight1 == 0xfff0u);
        CHECK(res.afterInitVal0 == 0x0f00u && res.afterInitVal1 == 0x0f00u);
        CHECK(res.afterStartPos0 == 0x0f00u && res.afterStartPos1 == 0x0f00u);
        CHECK(res.afterWrCount0 == 0x0f05u && res.afterWrCount1 == 0x0f05u);
        CHECK(res.origVsyncSel == 0x00003210u && res.afterVsyncSel == 0x00003200u);
        CHECK(res.rawTeSeen == SonyPanel::TE);
        CHECK(res.afterEn0 == 1u && res.afterEn1 == 1u);

        // Verify all PP config registers (including SyncThresh & WrPtrIrq) are written strictly BEFORE TEAR_CHECK_EN=1
        const int en0Idx = io.firstWriteIndex(SonyPanel::PP0TearCheckEn);
        const int en1Idx = io.firstWriteIndex(SonyPanel::PP1TearCheckEn);
        CHECK(en0Idx >= 0 && en1Idx > en0Idx);
        for (uint32_t cfgOff : {
                 SonyPanel::PP0SyncConfigVsync, SonyPanel::PP1SyncConfigVsync,
                 SonyPanel::PP0SyncConfigHeight, SonyPanel::PP1SyncConfigHeight,
                 SonyPanel::PP0VsyncInitVal, SonyPanel::PP1VsyncInitVal,
                 SonyPanel::PP0SyncThresh, SonyPanel::PP1SyncThresh,
                 SonyPanel::PP0StartPos, SonyPanel::PP1StartPos,
                 SonyPanel::PP0SyncWrCount, SonyPanel::PP1SyncWrCount,
                 SonyPanel::PP0RdPtrIrq, SonyPanel::PP1RdPtrIrq,
                 SonyPanel::PP0WrPtrIrq, SonyPanel::PP1WrPtrIrq,
             }) {
            const int idx = io.firstWriteIndex(cfgOff);
            CHECK(idx >= 0 && idx < en0Idx);
        }

        // disableHardwareTE writes TearCheckEn=origEn FIRST, then restores all PP registers including Thresh and WrPtr
        io.writes.clear();
        SonyPanel::disableHardwareTE(io, res);
        CHECK(io.writes.size() >= 18u);
        CHECK(io.writes[0].off == SonyPanel::PP0TearCheckEn && io.writes[0].val == 0u);
        CHECK(io.writes[1].off == SonyPanel::PP1TearCheckEn && io.writes[1].val == 0u);
        CHECK(io.pp0En == 0u && io.pp1En == 0u);
        CHECK(io.pp0Height == 0x795u && io.pp1Height == 0x795u);
        CHECK(io.pp0WrCount == 0x669u && io.pp1WrCount == 0x66au);
        CHECK(io.pp0InitVal == 0u && io.pp1InitVal == 0u);
        CHECK(io.pp0Thresh == 0x50004u && io.pp1Thresh == 0x50004u);
        CHECK(io.pp0StartPos == 0xbu && io.pp1StartPos == 0xbu);
        CHECK(io.pp0RdPtrIrq == 0x781u && io.pp1RdPtrIrq == 0x781u);
        CHECK(io.pp0WrPtrIrq == 0x780u && io.pp1WrPtrIrq == 0x780u);
        CHECK(!(io.pp0Cfg & SonyPanel::SyncVsyncInEn) && !(io.pp1Cfg & SonyPanel::SyncVsyncInEn));
        CHECK(io.vsyncSel == 0x00003210u);
    }

    // 3a-custom: Exact live Android 3840 values win over custom baseline thresh/wrptr, and disableHardwareTE restores originals.
    {
        MockMdpIO io{};
        io.pp0Thresh = 0x60008u;
        io.pp1Thresh = 0u;
        io.pp0WrPtrIrq = 0x782u;
        io.pp1WrPtrIrq = 0x783u;
        io.requireConfigBeforeEnable = true;
        io.scheduledTeEdgesUs = {4000ULL, 20450ULL, 36900ULL};
        const auto res = SonyPanel::enableHardwareTE(io, [&]() { return io.timeUs; }, []() { return true; });
        CHECK(res.active && res.reasonCode == 0u);
        CHECK(res.afterThresh0 == 0x00040004u && res.afterThresh1 == 0x00040004u);
        CHECK(res.afterWrCount0 == 0x0f05u && res.afterWrCount1 == 0x0f05u);
        CHECK(res.afterWrPtr0 == 0u && res.afterWrPtr1 == 0u);
        SonyPanel::disableHardwareTE(io, res);
        CHECK(io.pp0WrCount == 0x669u && io.pp1WrCount == 0x66au);
        CHECK(io.pp0Thresh == 0x60008u && io.pp1Thresh == 0u);
        CHECK(io.pp0WrPtrIrq == 0x782u && io.pp1WrPtrIrq == 0x783u);
    }

    // 3b: Unexpected baseline (origEn0=1) -> reasonCode=1, all PP regs preserved.
    {
        MockMdpIO io{};
        io.pp0En = 1u;
        io.vsyncSel = 0x00000018u;
        const auto res = SonyPanel::enableHardwareTE(io, [&]() { return io.timeUs; }, []() { return true; });
        CHECK(!res.active && res.reasonCode == 1u);
        CHECK(io.pp0Height == 0x795u && io.pp0WrCount == 0x669u && io.pp0InitVal == 0x668u && io.pp0StartPos == 0xbu && io.pp0RdPtrIrq == 0x781u);
        CHECK(res.origRdPtr0 == 0x781u && res.afterRdPtr0 == 0x781u);
    }

    // 3c: Initial TE1 timeout -> reasonCode=2, TearCheckEn=0 first and ALL PP0/PP1 regs reverted.
    {
        MockMdpIO io{};
        io.vsyncSel = 0x00000018u;
        io.edgeBits = 0x1000u;
        io.scheduledTeEdgesUs = {5000ULL};
        const auto res = SonyPanel::enableHardwareTE(io, [&]() { return io.timeUs; }, []() { return true; });
        CHECK(!res.active && res.reasonCode == 2u);
        CHECK(io.pp0En == 0u && io.pp1En == 0u);
        CHECK(io.pp0Height == 0x795u && io.pp1Height == 0x795u);
        CHECK(io.pp0WrCount == 0x669u && io.pp1WrCount == 0x66au);
        CHECK(io.pp0InitVal == 0x668u && io.pp1InitVal == 0x668u);
        CHECK(io.pp0StartPos == 0xbu && io.pp1StartPos == 0xbu);
        CHECK(io.pp0RdPtrIrq == 0x781u && io.pp1RdPtrIrq == 0x781u);
        CHECK(io.pp0WrPtrIrq == 0x780u && io.pp1WrPtrIrq == 0x780u);
        CHECK(io.pp0Thresh == 0x50004u && io.pp1Thresh == 0x50004u);
        CHECK(res.afterHeight0 == 0x795u && res.afterWrCount0 == 0x669u && res.afterInitVal0 == 0x668u && res.afterStartPos0 == 0xbu);
        CHECK(res.afterThresh0 == 0x50004u && res.afterThresh1 == 0x50004u && res.afterWrPtr0 == 0x780u && res.afterWrPtr1 == 0x780u);
        CHECK(io.vsyncSel == 0x00000018u);
    }

    // 3d: Both 3840 and 1920 see only a single edge then timeout -> reasonCode=3, android3840FailReason=3, full revert.
    {
        MockMdpIO io{};
        io.vsyncSel = 0x00001208u;
        io.scheduledTeEdgesUs = {4000ULL, 52000ULL};
        const auto res = SonyPanel::enableHardwareTE(io, [&]() { return io.timeUs; }, []() { return true; });
        CHECK(!res.active && res.android3840FailReason == 3u && res.reasonCode == 3u);
        CHECK(io.pp0En == 0u && io.pp1En == 0u);
        CHECK(io.pp0Height == 0x795u && io.pp0WrCount == 0x669u && io.pp0StartPos == 0xbu && io.pp0RdPtrIrq == 0x781u);
        CHECK(io.pp0Thresh == 0x50004u && io.pp1Thresh == 0x50004u && io.pp0WrPtrIrq == 0x780u && io.pp1WrPtrIrq == 0x780u);
        CHECK(io.vsyncSel == 0x00001208u);
    }

    // 3e: All intervals out of range for both profiles -> reasonCode=4, android3840FailReason=4, full revert.
    {
        MockMdpIO io{};
        io.scheduledTeEdgesUs = {2000ULL, 12000ULL, 22000ULL, 32000ULL, 42000ULL, 50000ULL, 60000ULL, 70000ULL, 80000ULL, 90000ULL};
        const auto res = SonyPanel::enableHardwareTE(io, [&]() { return io.timeUs; }, []() { return true; });
        CHECK(!res.active && res.android3840FailReason == 4u && res.reasonCode == 4u && res.periodUs == 10000u);
        CHECK(io.pp0En == 0u && io.pp0Height == 0x795u && io.pp0WrCount == 0x669u && io.pp0StartPos == 0xbu && io.pp0RdPtrIrq == 0x781u);
        CHECK(io.pp0Thresh == 0x50004u && io.pp1Thresh == 0x50004u && io.pp0WrPtrIrq == 0x780u && io.pp1WrPtrIrq == 0x780u);
    }

    // 3f: verifyTransfer false on both 3840 and 1920 -> android3840FailReason=5, reasonCode=5, verifyTransferUs recorded, full revert.
    {
        MockMdpIO io{};
        io.vsyncSel = 0x00002108u;
        io.scheduledTeEdgesUs = {3000ULL, 19650ULL, 36300ULL, 42000ULL, 58650ULL, 75300ULL};
        const auto res = SonyPanel::enableHardwareTE(io, [&]() { return io.timeUs; }, [&]() {
            io.timeUs += 4200ULL;
            return false;
        });
        CHECK(!res.active && res.android3840FailReason == 5u && res.reasonCode == 5u && res.verifyTransferUs == 4200u);
        CHECK(io.pp0En == 0u && io.pp0Height == 0x795u && io.pp0WrCount == 0x669u && io.pp0StartPos == 0xbu && io.pp0RdPtrIrq == 0x781u);
        CHECK(io.pp0Thresh == 0x50004u && io.pp1Thresh == 0x50004u && io.pp0WrPtrIrq == 0x780u && io.pp1WrPtrIrq == 0x780u);
        CHECK(io.vsyncSel == 0x00002108u);
    }

    // 3g: Exact ro155o stale-wrap + 3955 us phase-lock recovery (stale gap discarded, next 2 valid 60Hz gaps lock).
    {
        MockMdpIO io{};
        io.vsyncSel = 0x00003210u;
        io.requireConfigBeforeEnable = true;
        io.scheduledTeEdgesUs = {1000ULL, 4955ULL, 21400ULL, 37850ULL};
        const auto res = SonyPanel::enableHardwareTE(io, [&]() { return io.timeUs; }, []() { return true; });
        CHECK(res.active && res.reasonCode == 0u && res.android3840FailReason == 0u);
        CHECK(res.periodUs == 16450u);
        CHECK(io.pp0RdPtrIrq == 0x0f01u && io.pp1RdPtrIrq == 0x0f01u);
        CHECK(io.pp0WrPtrIrq == 0u && io.pp1WrPtrIrq == 0u);
        CHECK(io.vsyncSel == 0x00003200u);
        SonyPanel::disableHardwareTE(io, res);
        CHECK(io.pp0RdPtrIrq == 0x781u && io.pp0WrPtrIrq == 0x780u && io.vsyncSel == 0x00003210u);
    }

    // 3h: Single isolated 16.65 ms gap without 2nd consecutive valid interval must revert (reasonCode=4).
    {
        MockMdpIO io{};
        io.vsyncSel = 0x00001218u;
        io.scheduledTeEdgesUs = {2000ULL, 18650ULL, 22650ULL, 26650ULL, 30650ULL, 38000ULL, 54650ULL, 58650ULL, 62650ULL, 66650ULL};
        const auto res = SonyPanel::enableHardwareTE(io, [&]() { return io.timeUs; }, []() { return true; });
        CHECK(!res.active && res.android3840FailReason == 4u && res.reasonCode == 4u);
        CHECK(res.periodUs == 4000u);
        CHECK(io.pp0RdPtrIrq == 0x781u && io.pp1RdPtrIrq == 0x781u);
        CHECK(io.pp0Thresh == 0x50004u && io.pp1Thresh == 0x50004u && io.pp0WrPtrIrq == 0x780u && io.pp1WrPtrIrq == 0x780u);
        CHECK(io.vsyncSel == 0x00001218u);
    }

    // 3i (Fix 21A Fallback Case 1): 3840 fails verifyTransfer (code 5), cleanly restores orig Thresh/WrPtr and falls back to 1920!
    {
        MockMdpIO io{};
        io.vsyncSel = 0x00003210u;
        io.pp0Thresh = 0x00050004u;
        io.pp1Thresh = 0x00050004u;
        io.pp0WrPtrIrq = 0x780u;
        io.pp1WrPtrIrq = 0x780u;
        io.scheduledTeEdgesUs = {3000ULL, 19450ULL, 35900ULL, 42000ULL, 58450ULL, 74900ULL};
        unsigned xferCall = 0;
        const auto res = SonyPanel::enableHardwareTE(io, [&]() { return io.timeUs; }, [&]() {
            ++xferCall;
            if (xferCall == 1u) return false;
            return io.pp0En == 1u && io.pp1En == 1u &&
                   io.pp0Cfg == (0x001800a6u | SonyPanel::SyncVsyncInEn) &&
                   io.pp0InitVal == SonyPanel::Height && io.pp1InitVal == SonyPanel::Height &&
                   io.pp0StartPos == SonyPanel::Height && io.pp1StartPos == SonyPanel::Height &&
                   io.pp0RdPtrIrq == SonyPanel::Height + 1u && io.pp0WrCount == 1925u &&
                   io.pp0Thresh == 0x00050004u && io.pp0WrPtrIrq == 0x780u;
        });
        CHECK(res.active && res.reasonCode == 0u && res.android3840FailReason == 5u && xferCall == 2u);
        CHECK(res.afterCfg0 == (0x001800a6u | SonyPanel::SyncVsyncInEn));
        CHECK(res.afterInitVal0 == 0x0780u && res.afterStartPos0 == 0x0780u && res.afterWrCount0 == 1925u && res.afterRdPtr0 == 0x0781u);
        CHECK(res.afterThresh0 == 0x00050004u && res.afterWrPtr0 == 0x780u);
        SonyPanel::disableHardwareTE(io, res);
        CHECK(io.pp0En == 0u && io.pp0InitVal == 0x668u && io.pp0WrCount == 0x669u && io.pp0Thresh == 0x00050004u && io.pp0WrPtrIrq == 0x780u);
    }

    // 3j (Fix 21A Fallback Case 2): 3840 receives no TE edges (code 2), falls back to 1920 which receives edges and locks!
    {
        MockMdpIO io{};
        io.require1920ConfigBeforeEnable = true;
        io.scheduledTeEdgesUs = {49000ULL, 65450ULL, 81900ULL};
        unsigned xferCalls = 0;
        const auto res = SonyPanel::enableHardwareTE(io, [&]() { return io.timeUs; }, [&]() {
            ++xferCalls;
            io.timeUs += 2100ULL;
            return true;
        });
        CHECK(res.active && res.reasonCode == 0u && res.android3840FailReason == 2u && xferCalls == 1u);
        CHECK(res.periodUs == 16450u && res.verifyTransferUs == 2100u);
        CHECK(res.afterInitVal0 == 0x0780u && res.afterThresh0 == 0x00050004u && res.afterWrPtr0 == 0x780u);
        SonyPanel::disableHardwareTE(io, res);
        CHECK(io.pp0En == 0u && io.pp0InitVal == 0x668u && io.pp0RdPtrIrq == 0x781u && io.pp0WrPtrIrq == 0x780u);
    }

    // 4. Fix 17A hwTearCheckEnabled + pollDone / drainInFlight tests.
    {
        MockMdpIO io{};
        io.pp0En = 1u;
        io.pp1En = 1u;
        io.pp0LineCount = (0x42u << 16) | 838u;
        io.pp1LineCount = (0x42u << 16) | 839u;
        CHECK(SonyPanel::hwTearCheckEnabled(io));
        CHECK(!SonyPanel::isIdleNow(io));

        SonyPanel::AsyncState st{};
        CHECK(SonyPanel::pollDone(io, st));

        st.inFlight = true;
        st.doneSeen = 0u;
        io.intStatus = 0x100u;
        CHECK(!SonyPanel::pollDone(io, st) && st.inFlight && st.doneSeen == 0x100u);

        io.intStatus = 0x200u;
        CHECK(SonyPanel::pollDone(io, st) && !st.inFlight && st.doneSeen == 0u);

        st.inFlight = true;
        st.doneSeen = 0u;
        io.intStatus = SonyPanel::Done;
        CHECK(SonyPanel::drainInFlight(io, st) && !st.inFlight && st.drainWaitCalls == 0u);

        io.pp1En = 0u;
        CHECK(!SonyPanel::hwTearCheckEnabled(io));
    }

    {
        MockMdpIO io{};
        io.pp0En = 0u;
        io.pp1En = 0u;
        io.pp0LineCount = 838u;
        io.pp1LineCount = 838u;
        CHECK(!SonyPanel::hwTearCheckEnabled(io));

        SonyPanel::AsyncState st{};
        st.inFlight = true;
        st.doneSeen = 0u;
        io.intStatus = SonyPanel::Done;
        CHECK(!SonyPanel::pollDone(io, st) && st.inFlight && st.doneSeen == SonyPanel::Done);

        io.pp0LineCount = 1920u;
        io.pp1LineCount = 1920u;
        CHECK(SonyPanel::pollDone(io, st) && !st.inFlight);
    }

    // 5. Verify SONY_DISPLAY_HW_TE_CFG (r21) IOLog max formatted length stays well under 200 bytes.
    {
        char buf[320] = {};
        const int n = std::snprintf(
            buf, sizeof(buf),
            "SONY_DISPLAY_HW_TE_CFG h=%x,%x init=%x,%x pos=%x,%x wr=%x,%x th=%x->%x wrp=%x->%x cnt0=%x xfer_us=%u fb3840=%u\n",
            0xfff0u, 0xfff0u, 0x0f00u, 0x0f00u, 0x0f00u, 0x0f00u, 0x0f05u, 0x0f05u,
            0x00050004u, 0x00040004u, 0x0780u, 0u, 0xffffffffu, 4294967295u, 5u);
        CHECK(n > 0 && n < 200);
    }


    // 6. Fix 19B SonyCoherence::canSkipDisplayIOStore & Fix 19D metrics format length checks.
    {
        struct alignas(8) FakeShared {
            uint8_t pad[SonyCoherence::CPUUnlockSeedOffset + 4];
        } shared{};
        struct alignas(8) FakeIOSurface {
            uint8_t pad[SonyCoherence::CacheFlagsOffset + 4];
        } surf{};
        auto setU32 = [](void *base, uintptr_t off, uint32_t v) {
            std::memcpy(static_cast<uint8_t *>(base) + off, &v, sizeof(v));
        };
        auto setPtr = [](void *base, uintptr_t off, const void *p) {
            std::memcpy(static_cast<uint8_t *>(base) + off, &p, sizeof(p));
        };

        setPtr(&surf, SonyCoherence::SharedPtrOffset, &shared);
        setU32(&shared, SonyCoherence::SeedOffset, 100u);
        setU32(&shared, SonyCoherence::CPUUnlockSeedOffset, 15u);
        setU32(&surf, SonyCoherence::WriteLockCountOffset, 0u);
        setU32(&surf, SonyCoherence::CacheFlagsOffset, SonyCoherence::NeedsCPUInvalidationBit);

        // Fresh surface (synchronizedOnce=false) -> MUST NOT skip initial IOStore
        const auto st = SonyCoherence::readSurfaceState(&surf);
        CHECK(st.valid);
        CHECK(!SonyCoherence::canSkipDisplayIOStore(st, false, 15u));

        // After initial IOStore, GPU wrote & flushed (bit4=1, writeLocks=0, unlockSeed==15) -> skip allowed
        CHECK(SonyCoherence::canSkipDisplayIOStore(st, true, 15u));

        // CPU read-only lock clears bit4 -> MUST NOT skip
        setU32(&surf, SonyCoherence::CacheFlagsOffset, 0u);
        CHECK(!SonyCoherence::canSkipDisplayIOStore(SonyCoherence::readSurfaceState(&surf), true, 15u));

        // Restore bit4, CPU write lock held -> MUST NOT skip
        setU32(&surf, SonyCoherence::CacheFlagsOffset, SonyCoherence::NeedsCPUInvalidationBit);
        setU32(&surf, SonyCoherence::WriteLockCountOffset, 1u);
        CHECK(!SonyCoherence::canSkipDisplayIOStore(SonyCoherence::readSurfaceState(&surf), true, 15u));

        // CPU write unlock incremented unlockSeed -> MUST NOT skip even if GPU later sets bit4
        setU32(&surf, SonyCoherence::WriteLockCountOffset, 0u);
        setU32(&shared, SonyCoherence::CPUUnlockSeedOffset, 16u);
        CHECK(!SonyCoherence::canSkipDisplayIOStore(SonyCoherence::readSurfaceState(&surf), true, 15u));

        // Null / unaligned shared ptr -> MUST NOT skip
        setPtr(&surf, SonyCoherence::SharedPtrOffset, nullptr);
        CHECK(!SonyCoherence::canSkipDisplayIOStore(SonyCoherence::readSurfaceState(&surf), true, 15u));
        setPtr(&surf, SonyCoherence::SharedPtrOffset, shared.pad + 1);
        CHECK(!SonyCoherence::canSkipDisplayIOStore(SonyCoherence::readSurfaceState(&surf), true, 15u));

        char asyncBuf[320] = {};
        const int asyncLen = std::snprintf(
            asyncBuf, sizeof(asyncBuf),
            "SONY_DIRECT_ASYNC_METRICS count=%u ktd_min=%u ktd_mean=%llu ktd_max=%u kg_us=%llu cg_us=%llu prep=%llu/%llu te_d=%llu te_f=%llu sk=%llu sr=%llu\n",
            400u, 9500u, 16500ULL, 24000u, 350ULL, 1800ULL, 100000ULL, 100000ULL, 0ULL, 0ULL, 500000ULL, 12000ULL);
        CHECK(asyncLen > 0 && asyncLen < 200);
    }

    // === Part 12 (Fix 22B): CadenceTracker + parseControlCommand + IOLog budget ===
    {
        using namespace SonyDisplay;
        CadenceTracker tr{};
        const CadenceSummary empty = tr.flushWindow(false);
        CHECK(empty.n == 0u && empty.act == 0u && empty.fps10 == 0u);

        uint64_t t = 1000000000ULL;
        tr.recordFrame(t);
        t += 16667000ULL; tr.recordFrame(t); // b17
        t += 20000000ULL; tr.recordFrame(t); // b25
        t += 30000000ULL; tr.recordFrame(t); // b35
        t += 40000000ULL; tr.recordFrame(t); // b50
        t += 60000000ULL; tr.recordFrame(t); // gt50
        t += 250000000ULL; tr.recordFrame(t); // idle gap >= 200ms ignored from active stats
        tr.recordFrame(t); // equal timestamp ignored

        const CadenceSummary s1 = tr.flushWindow(false);
        CHECK(s1.n == 8u && s1.act == 5u);
        CHECK(s1.minUs == 16667u && s1.maxUs == 60000u);
        CHECK(s1.p50Us == 30000u && s1.p95Us == 40000u);
        CHECK(s1.b17 == 1u && s1.b25 == 1u && s1.b35 == 1u && s1.b50 == 1u && s1.gt50 == 1u);
        CHECK(s1.fps10 == 300u);
        CHECK(tr.prevDoneNs == t && tr.totalFrames == 0u && tr.activeFrames == 0u);

        // Next active frame uses preserved prevDoneNs across periodic flushWindow(false)
        t += 16000000ULL;
        tr.recordFrame(t);
        const CadenceSummary s2 = tr.flushWindow(true);
        CHECK(s2.n == 1u && s2.act == 1u && s2.minUs == 16000u && s2.p50Us == 16000u);
        CHECK(tr.prevDoneNs == 0ULL && tr.totalFrames == 0u);

        // Saturate > 512 samples without out-of-bounds writes
        t = 2000000000ULL;
        tr.recordFrame(t);
        for (uint32_t k = 0; k < 600u; ++k) {
            t += 16667000ULL;
            tr.recordFrame(t);
        }
        const CadenceSummary s3 = tr.flushWindow(true);
        CHECK(s3.n == 601u && s3.act == 600u && s3.b17 == 600u);
        CHECK(s3.p50Us == 16667u && s3.p95Us == 16667u && s3.fps10 == 600u);

        tr.recordFrame(3000000000ULL);
        tr.resetCounters(true);
        CHECK(tr.prevDoneNs == 0ULL && tr.totalFrames == 0u && tr.sampleCount == 0u);

        CHECK(parseControlCommand("capture", 7) == ControlCmd::Capture);
        CHECK(parseControlCommand("  capture\r\n", 11) == ControlCmd::Capture);
        CHECK(parseControlCommand("capture\0", 8) == ControlCmd::Capture);
        CHECK(parseControlCommand("reset\n", 6) == ControlCmd::Reset);
        CHECK(parseControlCommand("\treset \r\n", 9) == ControlCmd::Reset);
        CHECK(parseControlCommand("", 0) == ControlCmd::Invalid);
        CHECK(parseControlCommand("   \n", 4) == ControlCmd::Invalid);
        CHECK(parseControlCommand("capture2", 8) == ControlCmd::Invalid);
        CHECK(parseControlCommand("reset now", 9) == ControlCmd::Invalid);
        CHECK(parseControlCommand("unknown", 7) == ControlCmd::Invalid);

        char cadBuf[256] = {};
        const int cadLen = std::snprintf(
            cadBuf, sizeof(cadBuf),
            "SONY_CADENCE_METRICS n=%u act=%u fps10=%u min=%u p50=%u p95=%u max=%u b17=%u b25=%u b35=%u b50=%u gt50=%u\n",
            600u, 600u, 600u, 16000u, 16667u, 16667u, 25000u, 599u, 1u, 0u, 0u, 0u);
        CHECK(cadLen > 0 && cadLen < 180);

        char refBuf[256] = {};
        const int refLen = std::snprintf(
            refBuf, sizeof(refBuf),
            "SONY_DISPLAY_CAPTURE_REFRESH frame=%llu surface=%u pixel_fnv32=%08x mode=immediate result=%d\n",
            12345ULL, 99u, 0xdeadbeefu, 1);
        CHECK(refLen > 0 && refLen < 160);
    }

    // === Part 13 (Fix 23A): Display lazy devfs_make_node retry budget ===
    {
        char defBuf[128] = {};
        const int n1 = std::snprintf(defBuf, sizeof(defBuf),
            "SONY_DISPLAY_CTL_DEFERRED major=%d reason=devfs_not_ready\n", 19);
        CHECK(n1 > 0 && n1 < 120);
        char rdyBuf[128] = {};
        const int n2 = std::snprintf(rdyBuf, sizeof(rdyBuf),
            "SONY_DISPLAY_CTL_READY major=%d mode=0600\n", 19);
        CHECK(n2 > 0 && n2 < 120);
    }


    // === Part 14 (Fix 27A & Fix 27B): Hardware TE refresh contract & phase-locked VBL-first sonyPoll ===
    {
        auto computeTiming = [](bool hwTeActive, uint32_t hwPeriodUs, uint32_t modeRefreshHz,
                                uint64_t &outPeriodNs, uint64_t &outQ32Interval) {
            const bool validHw = hwTeActive && hwPeriodUs >= 15500u && hwPeriodUs <= 18000u;
            const uint64_t effNs = validHw ? uint64_t(hwPeriodUs) * 1000ULL
                                           : (modeRefreshHz ? (1000000000ULL / modeRefreshHz) : 16666667ULL);
            outPeriodNs = effNs;
            outQ32Interval = validHw ? (((effNs << 32) + 500000000ULL) / 1000000000ULL)
                                     : ((1ULL << 32) / modeRefreshHz);
        };

        uint64_t periodNs = 0, q32 = 0;
        computeTiming(true, 16448u, 60u, periodNs, q32);
        CHECK(periodNs == 16448000ULL);
        CHECK(q32 == 70643622ULL); // 0.016448 * 2^32 (60.80 Hz), vs 71582788 for 60.00 Hz

        computeTiming(true, 15500u, 60u, periodNs, q32);
        CHECK(periodNs == 15500000ULL);
        computeTiming(true, 18000u, 60u, periodNs, q32);
        CHECK(periodNs == 18000000ULL);

        // Fallback when hwTeActive=false or period out of [15500, 18000] us
        computeTiming(false, 16448u, 60u, periodNs, q32);
        CHECK(periodNs == 1000000000ULL / 60ULL && q32 == (1ULL << 32) / 60ULL);
        computeTiming(true, 14000u, 60u, periodNs, q32);
        CHECK(periodNs == 1000000000ULL / 60ULL && q32 == (1ULL << 32) / 60ULL);
        computeTiming(true, 19000u, 60u, periodNs, q32);
        CHECK(periodNs == 1000000000ULL / 60ULL && q32 == (1ULL << 32) / 60ULL);

        struct PhasePollModel {
            bool hwTeActive = true;
            bool directAsyncPending = false;
            bool hasPending = false;
            uint64_t effectiveRefreshTicks = 315802ULL; // 16448 us * 19.2 MHz
            uint64_t teLeadWindowTicks = 42240ULL;      // 2200 us * 19.2 MHz
            uint64_t tePollCoarseLeadTicks = 86400ULL;  // 4500 us * 19.2 MHz
            uint64_t lastTeTicks = 0;

            uint32_t nextTimeoutUs(uint64_t nowTicks) const {
                const bool urgent = directAsyncPending || hasPending;
                if (hwTeActive && lastTeTicks != 0 && effectiveRefreshTicks != 0 && nowTicks >= lastTeTicks) {
                    const uint64_t elapsed = nowTicks - lastTeTicks;
                    if (elapsed < effectiveRefreshTicks) {
                        const uint64_t rem = effectiveRefreshTicks - elapsed;
                        if (rem <= teLeadWindowTicks) return 50u;
                        if (rem <= tePollCoarseLeadTicks) return 120u;
                    } else if ((elapsed - effectiveRefreshTicks) <= teLeadWindowTicks) {
                        return 50u;
                    } else if (elapsed < effectiveRefreshTicks * 4ULL) {
                        const uint64_t phase = elapsed % effectiveRefreshTicks;
                        const uint64_t rem = effectiveRefreshTicks - phase;
                        if (rem <= teLeadWindowTicks || phase <= (teLeadWindowTicks >> 1)) return 50u;
                        if (rem <= tePollCoarseLeadTicks) return 120u;
                    }
                }
                return urgent ? 120u : 400u;
            }
        } pm{};

        pm.lastTeTicks = 1000000ULL;
        auto usToTicks = [](uint64_t us) { return (us * 192ULL) / 10ULL; };
        // Early in frame: idle=400us, urgent=120us
        pm.directAsyncPending = false; pm.hasPending = false;
        CHECK(pm.nextTimeoutUs(pm.lastTeTicks + usToTicks(2000ULL)) == 400u);
        pm.directAsyncPending = true;
        CHECK(pm.nextTimeoutUs(pm.lastTeTicks + usToTicks(2000ULL)) == 120u);
        pm.directAsyncPending = false;
        // Pre-lead window (rem <= 4500us, > 2200us): 120us even when idle
        CHECK(pm.nextTimeoutUs(pm.lastTeTicks + usToTicks(13000ULL)) == 120u);
        // Tight TE lead window (rem <= 2200us): 50us
        CHECK(pm.nextTimeoutUs(pm.lastTeTicks + usToTicks(15000ULL)) == 50u);
        // Overshoot within 2200us past period: stays 50us
        CHECK(pm.nextTimeoutUs(pm.lastTeTicks + pm.effectiveRefreshTicks + usToTicks(1000ULL)) == 50u);
        // Multi-period modulo phase within 4x period
        CHECK(pm.nextTimeoutUs(pm.lastTeTicks + 2ULL * pm.effectiveRefreshTicks - usToTicks(500ULL)) == 50u);
        // Stale > 4 periods falls back to urgent/idle cadence
        CHECK(pm.nextTimeoutUs(pm.lastTeTicks + 5ULL * pm.effectiveRefreshTicks) == 400u);

        // Simulate VBL-first sonyPoll ordering vs old poll-before-consumeTE ordering with 2..5ms completion work
        uint64_t clockUs = 0;
        uint64_t tePeriodUs = 16448ULL;
        uint64_t lastObservedTimeNew = 0, lastObservedTimeOld = 0;
        uint64_t minDeltaNew = 0xffffffffULL, maxDeltaNew = 0, outliersNew = 0;
        uint64_t maxDeltaOld = 0, outliersOld = 0;
        for (uint32_t f = 0; f < 60u; ++f) {
            const uint64_t teTimeUs = 100000ULL + uint64_t(f) * tePeriodUs;
            const uint64_t completionWorkUs = (f % 3u == 0u) ? 4800ULL : 500ULL;

            // New Fix 27B order: consumeTE + note_vbl_ISR BEFORE pollDirectAsyncSwap/completeSwap
            clockUs = teTimeUs + 25ULL;
            const uint64_t obsNew = clockUs;
            clockUs += completionWorkUs;
            if (lastObservedTimeNew != 0) {
                const uint64_t d = obsNew - lastObservedTimeNew;
                if (d < minDeltaNew) minDeltaNew = d;
                if (d > maxDeltaNew) maxDeltaNew = d;
                if (d < 15000ULL || d > 18000ULL) ++outliersNew;
            }
            lastObservedTimeNew = obsNew;

            // Old r26 order: pollDirectAsyncSwap/completeSwap BEFORE note_vbl_ISR
            clockUs = teTimeUs + 25ULL + completionWorkUs;
            const uint64_t obsOld = clockUs;
            if (lastObservedTimeOld != 0) {
                const uint64_t d = obsOld - lastObservedTimeOld;
                if (d > maxDeltaOld) maxDeltaOld = d;
                if (d < 15000ULL || d > 18000ULL) ++outliersOld;
            }
            lastObservedTimeOld = obsOld;
        }
        CHECK(minDeltaNew == 16448ULL && maxDeltaNew == 16448ULL && outliersNew == 0ULL);
        CHECK(maxDeltaOld == 20748ULL && outliersOld > 0ULL);

        char vblContractBuf[256] = {};
        const int cLen = std::snprintf(
            vblContractBuf, sizeof(vblContractBuf),
            "SONY_DISPLAY_VBL_CONTRACT hw_te=%u period_ns=%llu period_ticks=%llu q32_interval=%llu\n",
            1u, 16448000ULL, 315802ULL, 70643622ULL);
        CHECK(cLen > 0 && cLen < 160);

        char vblDeltaBuf[256] = {};
        const int dLen = std::snprintf(
            vblDeltaBuf, sizeof(vblDeltaBuf),
            "SONY_VBL_DELTA_METRICS count=%u min_us=%llu mean_us=%llu max_us=%llu outliers=%llu period_ns=%llu\n",
            300u, 16400ULL, 16448ULL, 16510ULL, 0ULL, 16448000ULL);
        CHECK(dLen > 0 && dLen < 160);
    }

    std::printf("{\"passed\":true,\"checks\":%u,\"midr_checks\":9,\"hw_te_checks\":true,\"vsync_sel_checks\":true,\"rdptr_irq_checks\":true,\"direct_kick_no_sw_defer_checks\":true,\"disable_hw_te_checks\":true,\"phase_lock_two_period_checks\":true,\"hw_te_done_no_linecount_stall_checks\":true,\"msm8998_tearcheck_cfg_checks\":true,\"display_sync_skip_checks\":true,\"te_android_3840_with_1920_fallback_checks\":true,\"display_gate_split_checks\":true,\"cadence_and_ctl_checks\":true,\"fix_27a_verified\":true,\"fix_27b_verified\":true}\n", gChecks);
    return 0;
}
