// SPDX-License-Identifier: MIT
// Retained Sony SO-04J BGR888 dual-PP path, measured in S5G/S6B.
#pragma once
#include <stdint.h>
#include "SonyPixels.h"
namespace SonyPanel {
constexpr uint32_t Width=1080,Height=1920,Stride=3240,Bytes=6220800;
constexpr uint32_t Done=0x300,TE=0x3000;
constexpr uint32_t PP0TearCheckEn = 0x71000, PP0SyncConfigVsync = 0x71004, PP0RdPtrIrq = 0x71020, PP0WrPtrIrq = 0x71024;
constexpr uint32_t PP0SyncConfigHeight = 0x71008, PP0SyncWrCount = 0x7100c, PP0VsyncInitVal = 0x71010, PP0IntCountVal = 0x71014, PP0SyncThresh = 0x71018, PP0StartPos = 0x7101c;
constexpr uint32_t PP1TearCheckEn = 0x71800, PP1SyncConfigVsync = 0x71804, PP1RdPtrIrq = 0x71820, PP1WrPtrIrq = 0x71824;
constexpr uint32_t PP1SyncConfigHeight = 0x71808, PP1SyncWrCount = 0x7180c, PP1VsyncInitVal = 0x71810, PP1IntCountVal = 0x71814, PP1SyncThresh = 0x71818, PP1StartPos = 0x7181c;
constexpr uint32_t SyncCfgHeightDefault = 0xfff0u;
constexpr uint32_t TearCheckSyncConfigVsync = 0x001800a4u;
constexpr uint32_t TearCheckSyncInitVal = 0x0f00u;
constexpr uint32_t TearCheckStartPos = 0x0f00u;
constexpr uint32_t TearCheckRdPtrIrq = 0x0f01u;
constexpr uint32_t TearCheckSyncThresh = 0x00040004u;
constexpr uint32_t TearCheckSyncWrCount = 0x0f05u;
constexpr uint32_t TearCheckWrPtrIrq = 0u;
constexpr uint32_t MdpVsyncSel = 0x1414, MdpVsyncSelDualMask = 0xffu;
constexpr uint32_t SyncVsyncCounterEn = 1u << 19, SyncVsyncInEn = 1u << 20;
constexpr uint64_t TlmmGpio10PhysBase = 0x03d0a000ULL;
constexpr uint32_t TlmmGpio10MdpVsyncCfg = 0x5u;
constexpr uint64_t Kryo280SilverMidr = 0x51af8014ULL;
constexpr uint64_t Kryo280GoldMidr   = 0x51af8001ULL;
inline constexpr bool isSonyMsm8998Midr(uint64_t midr) {
    return midr == Kryo280SilverMidr || midr == Kryo280GoldMidr;
}

struct AsyncState {
    bool inFlight = false;
    bool directFormat = false;
    uint32_t bootUnpack[2] = {};
    uint32_t doneSeen = 0;

    uint64_t drainCalls = 0;
    uint64_t drainWaitCalls = 0;
    uint64_t drainWaitSpins = 0;
};

template<class IO> bool configured(IO &io) {
    const auto left = io.read(0x5030), right = io.read(0x7030);
    return io.read(0)==0x30000001 && left==right &&
        (left==0x2243f || (left==0x236ff && io.read(0x5034)==0x03020001 &&
         io.read(0x7034)==0x03020001)) && !io.read(0x71030) && !io.read(0x71830);
}
template<class IO> bool retained(IO &io) {
    return configured(io) && io.read(0x5030)==0x2243f && io.read(0x5014)==0x9d400000 &&
        io.read(0x7014)==0x9d400000 && (io.read(0x5024)&65535)==Stride &&
        (io.read(0x7024)&65535)==Stride;
}
template<class IO> bool isIdleNow(IO &io) {
    // PP_LINE_COUNT packs other state above its 16-bit line counter.
    uint32_t a=io.read(0x7102c)&0xffff,b=io.read(0x7182c)&0xffff;
    return (!a||a>=Height)&&(!b||b>=Height);
}
template<class IO> bool idle(IO &io) {
    for(unsigned i=0;i<10000;i++) {
        if(isIdleNow(io))return true;
        io.delay(10);
    }
    return false;
}
template<class IO> inline bool hwTearCheckEnabled(IO &io) {
    return ((io.read(PP0TearCheckEn) & 1u) != 0u) && ((io.read(PP1TearCheckEn) & 1u) != 0u);
}
template<class IO> bool pollDone(IO &io, AsyncState &state) {
    if (!state.inFlight) return hwTearCheckEnabled(io) ? true : isIdleNow(io);
    state.doneSeen |= io.read(0x1014) & Done;
    if (state.doneSeen != Done) return false;
    if (!hwTearCheckEnabled(io) && !isIdleNow(io)) return false;
    state.inFlight = false;
    state.doneSeen = 0;
    return true;
}
template<class IO> bool drainInFlight(IO &io, AsyncState &state) {
    ++state.drainCalls;
    if (state.inFlight) {
        uint32_t seen = state.doneSeen;
        bool waited = false;
        bool ok = false;
        for (unsigned i = 0; i < 10000; ++i) {
            seen |= io.read(0x1014) & Done;
            if (seen == Done) { ok = true; break; }
            waited = true;
            ++state.drainWaitSpins;
            io.delay(10);
        }
        if (waited) ++state.drainWaitCalls;
        state.inFlight = false;
        state.doneSeen = 0;
        if (!ok) return false;
    }
    return hwTearCheckEnabled(io) ? true : idle(io);
}
// Ensure previous dual-PP DMA has finished before touching 0x9d400000, burst-copy
// from cached BGR888 staging (or burst-zero when blanked), and kick DMA without
// blocking completeSwap() on post-kick PP_DONE spin.
template<class IO> bool kickStaged(IO &io, AsyncState &state, uint8_t *panelWc, const uint8_t *stagingBgr, bool visible) {
    if (!panelWc || (visible && !stagingBgr) || !configured(io) || !drainInFlight(io, state)) return false;
    // The staged path owns the physical panel buffer and restores the panel
    // fetch address after a direct IOSurface transfer.
    if (state.directFormat) {
        io.write(0x5030, 0x2243f); io.write(0x7030, 0x2243f);
        io.write(0x5034, state.bootUnpack[0]); io.write(0x7034, state.bootUnpack[1]);
        state.directFormat = false;
    }
    io.write(0x5014, 0x9d400000); io.write(0x7014, 0x9d400000);
    io.write(0x5024, Stride); io.write(0x7024, Stride);
    if (!retained(io)) return false;
    if (visible) SonyBurstCopyPanel(panelWc, stagingBgr, Bytes);
    else SonyBurstZeroPanel(panelWc, Bytes);
    io.barrier();
    io.write(0x1018, Done);
    if (io.read(0x1014) & Done) return false; // Reject stale/stuck W1C completion.
    io.write(0x2018, 0x20001);
    io.write(0x2218, 0x20002);
    io.write(0x201c, 1);
    state.inFlight = true;
    state.doneSeen = 0;
    return true;
}
template<class IO> bool kickDirect(IO &io, AsyncState &state, uint64_t source, uint32_t stride, bool visible) {
    if (!source || !visible || stride > 65535 || source > UINT32_MAX ||
        uint64_t(stride) * Height > (1ULL << 32) - source || stride < Width * 4 || !configured(io) || !drainInFlight(io, state)) return false;
    // The retained DPU fetches through the MMSS mapping. The source is an
    // IOSurface GPU address, so no CPU readback or BGR staging is performed.
    if (!state.directFormat) {
        if (!retained(io)) return false;
        state.bootUnpack[0] = io.read(0x5034); state.bootUnpack[1] = io.read(0x7034);
        state.directFormat = true;
    }
    io.write(0x5030, 0x236ff); io.write(0x7030, 0x236ff);
    io.write(0x5034, 0x03020001); io.write(0x7034, 0x03020001);
    io.write(0x5014, uint32_t(source)); io.write(0x7014, uint32_t(source));
    io.write(0x5024, stride); io.write(0x7024, stride);
    io.barrier();
    io.write(0x1018, Done);
    if (io.read(0x1014) & Done) return false;
    io.write(0x2018, 0x20001);
    io.write(0x2218, 0x20002);
    io.write(0x201c, 1);
    state.inFlight = true;
    state.doneSeen = 0;
    return true;
}
template<class IO> bool transfer(IO &io) {
    io.barrier();io.write(0x1018,Done);
    if(io.read(0x1014)&Done)return false; // Reject stale completion.
    io.write(0x2018,0x20001);io.write(0x2218,0x20002);io.write(0x201c,1);
    uint32_t seen=0;
    for(unsigned i=0;i<10000;i++) {
        seen|=io.read(0x1014)&Done;
        if(seen==Done)return true;
        io.delay(10);
    }
    return false;
}
template<class IO> bool present(IO &io,uint8_t *panel,const uint8_t *bgra,uint64_t bytes,uint32_t stride) {
    if(!retained(io)||!idle(io)||SonyConvertBgr(panel,Bytes,Stride,bgra,bytes,stride,Width,Height))return false;
    return transfer(io);
}
template<class IO> bool blank(IO &io,uint8_t *panel) {
    if(!retained(io)||!idle(io))return false;
    SonyBurstZeroPanel(panel,Bytes);
    return transfer(io);
}
template<class IO> bool presentVisible(IO &io,uint8_t *panel,const uint8_t *bgra,uint64_t bytes,uint32_t stride,bool visible) {
    return visible?present(io,panel,bgra,bytes,stride):blank(io,panel);
}

template<class IO> bool consumeTE(IO &io) {
    if((io.read(0x1014)&TE)!=TE)return false;
    io.write(0x1018,TE);
    return !(io.read(0x1014)&TE); // A stuck W1C must not manufacture VBLs.
}
struct HwTeProbeResult {
    bool active = false;
    uint32_t periodUs = 0;
    uint32_t origEn0 = 0, origEn1 = 0, origCfg0 = 0, origCfg1 = 0, origRdPtr0 = 0, origRdPtr1 = 0;
    uint32_t afterEn0 = 0, afterEn1 = 0, afterCfg0 = 0, afterCfg1 = 0, afterRdPtr0 = 0, afterRdPtr1 = 0;
    uint32_t origHeight0 = 0, origHeight1 = 0, origWrCount0 = 0, origWrCount1 = 0;
    uint32_t origInitVal0 = 0, origInitVal1 = 0, origThresh0 = 0, origThresh1 = 0, origStartPos0 = 0, origStartPos1 = 0;
    uint32_t origWrPtr0 = 0, origWrPtr1 = 0;
    uint32_t afterHeight0 = 0, afterHeight1 = 0, afterWrCount0 = 0, afterWrCount1 = 0;
    uint32_t afterInitVal0 = 0, afterInitVal1 = 0, afterThresh0 = 0, afterThresh1 = 0, afterStartPos0 = 0, afterStartPos1 = 0;
    uint32_t afterWrPtr0 = 0, afterWrPtr1 = 0;
    uint32_t intCountAfterTe0 = 0, verifyTransferUs = 0;
    uint32_t origVsyncSel = 0, afterVsyncSel = 0, rawTeSeen = 0;
    uint32_t reasonCode = 0, android3840FailReason = 0;
};
template<class IO, class ClockFn, class TransferFn>
HwTeProbeResult enableHardwareTE(IO &io, ClockFn nowUs, TransferFn verifyTransfer) {
    HwTeProbeResult res{};
    res.origEn0 = io.read(PP0TearCheckEn);
    res.origEn1 = io.read(PP1TearCheckEn);
    res.origCfg0 = io.read(PP0SyncConfigVsync);
    res.origCfg1 = io.read(PP1SyncConfigVsync);
    res.origHeight0 = io.read(PP0SyncConfigHeight);
    res.origHeight1 = io.read(PP1SyncConfigHeight);
    res.origWrCount0 = io.read(PP0SyncWrCount);
    res.origWrCount1 = io.read(PP1SyncWrCount);
    res.origInitVal0 = io.read(PP0VsyncInitVal);
    res.origInitVal1 = io.read(PP1VsyncInitVal);
    res.origThresh0 = io.read(PP0SyncThresh);
    res.origThresh1 = io.read(PP1SyncThresh);
    res.origStartPos0 = io.read(PP0StartPos);
    res.origStartPos1 = io.read(PP1StartPos);
    res.origRdPtr0 = io.read(PP0RdPtrIrq);
    res.origRdPtr1 = io.read(PP1RdPtrIrq);
    res.origWrPtr0 = io.read(PP0WrPtrIrq);
    res.origWrPtr1 = io.read(PP1WrPtrIrq);
    res.origVsyncSel = io.read(MdpVsyncSel);
    auto recordAfter = [&]() {
        res.afterEn0 = io.read(PP0TearCheckEn);
        res.afterEn1 = io.read(PP1TearCheckEn);
        res.afterCfg0 = io.read(PP0SyncConfigVsync);
        res.afterCfg1 = io.read(PP1SyncConfigVsync);
        res.afterHeight0 = io.read(PP0SyncConfigHeight);
        res.afterHeight1 = io.read(PP1SyncConfigHeight);
        res.afterWrCount0 = io.read(PP0SyncWrCount);
        res.afterWrCount1 = io.read(PP1SyncWrCount);
        res.afterInitVal0 = io.read(PP0VsyncInitVal);
        res.afterInitVal1 = io.read(PP1VsyncInitVal);
        res.afterThresh0 = io.read(PP0SyncThresh);
        res.afterThresh1 = io.read(PP1SyncThresh);
        res.afterStartPos0 = io.read(PP0StartPos);
        res.afterStartPos1 = io.read(PP1StartPos);
        res.afterRdPtr0 = io.read(PP0RdPtrIrq);
        res.afterRdPtr1 = io.read(PP1RdPtrIrq);
        res.afterWrPtr0 = io.read(PP0WrPtrIrq);
        res.afterWrPtr1 = io.read(PP1WrPtrIrq);
        res.afterVsyncSel = io.read(MdpVsyncSel);
    };
    auto restoreOrig = [&]() {
        io.write(PP0TearCheckEn, res.origEn0);
        io.write(PP1TearCheckEn, res.origEn1);
        io.barrier();
        io.write(PP0SyncConfigVsync, res.origCfg0);
        io.write(PP1SyncConfigVsync, res.origCfg1);
        io.write(PP0SyncConfigHeight, res.origHeight0);
        io.write(PP1SyncConfigHeight, res.origHeight1);
        io.write(PP0SyncWrCount, res.origWrCount0);
        io.write(PP1SyncWrCount, res.origWrCount1);
        io.write(PP0VsyncInitVal, res.origInitVal0);
        io.write(PP1VsyncInitVal, res.origInitVal1);
        io.write(PP0SyncThresh, res.origThresh0);
        io.write(PP1SyncThresh, res.origThresh1);
        io.write(PP0StartPos, res.origStartPos0);
        io.write(PP1StartPos, res.origStartPos1);
        io.write(PP0RdPtrIrq, res.origRdPtr0);
        io.write(PP1RdPtrIrq, res.origRdPtr1);
        io.write(PP0WrPtrIrq, res.origWrPtr0);
        io.write(PP1WrPtrIrq, res.origWrPtr1);
        if ((res.origVsyncSel & MdpVsyncSelDualMask) != 0u) {
            io.write(MdpVsyncSel, res.origVsyncSel);
        }
        io.barrier();
    };
    auto revert = [&](uint32_t code) -> HwTeProbeResult {
        restoreOrig();
        recordAfter();
        res.active = false;
        res.reasonCode = code;
        return res;
    };
    if (res.origEn0 != 0 || res.origEn1 != 0 ||
        !(res.origCfg0 & SyncVsyncCounterEn) || !(res.origCfg1 & SyncVsyncCounterEn)) {
        recordAfter();
        res.reasonCode = 1;
        return res;
    }
    auto waitEdgeUs = [&](uint64_t &edgeUs) -> bool {
        for (unsigned i = 0; i < 900; ++i) {
            io.delay(50);
            res.rawTeSeen |= (io.read(0x1014) & TE);
            if (consumeTE(io)) {
                edgeUs = nowUs();
                return true;
            }
        }
        return false;
    };
    auto tryProfile = [&](uint32_t cfg0, uint32_t cfg1, uint32_t initVal,
                          uint32_t startPos, uint32_t wrCount0, uint32_t wrCount1,
                          uint32_t rdPtrIrq, bool writeThreshAndWrPtr,
                          uint32_t threshVal, uint32_t wrPtrVal) -> uint32_t {
        res.periodUs = 0;
        res.intCountAfterTe0 = 0;
        res.verifyTransferUs = 0;
        if ((res.origVsyncSel & MdpVsyncSelDualMask) != 0u) {
            io.write(MdpVsyncSel, res.origVsyncSel & ~MdpVsyncSelDualMask);
        }
        io.write(PP0SyncConfigVsync, cfg0);
        io.write(PP1SyncConfigVsync, cfg1);
        io.write(PP0SyncConfigHeight, SyncCfgHeightDefault);
        io.write(PP1SyncConfigHeight, SyncCfgHeightDefault);
        io.write(PP0VsyncInitVal, initVal);
        io.write(PP1VsyncInitVal, initVal);
        io.write(PP0StartPos, startPos);
        io.write(PP1StartPos, startPos);
        if (writeThreshAndWrPtr) {
            io.write(PP0SyncThresh, threshVal);
            io.write(PP1SyncThresh, threshVal);
        }
        io.write(PP0SyncWrCount, wrCount0);
        io.write(PP1SyncWrCount, wrCount1);
        io.write(PP0RdPtrIrq, rdPtrIrq);
        io.write(PP1RdPtrIrq, rdPtrIrq);
        if (writeThreshAndWrPtr) {
            io.write(PP0WrPtrIrq, wrPtrVal);
            io.write(PP1WrPtrIrq, wrPtrVal);
        }
        io.barrier();
        io.write(PP0TearCheckEn, 1u);
        io.write(PP1TearCheckEn, 1u);
        io.barrier();
        io.write(0x1018, TE);
        uint64_t prevUs = 0;
        if (!waitEdgeUs(prevUs)) return 2u;
        unsigned validStreak = 0;
        for (unsigned attempt = 0; attempt < 4; ++attempt) {
            uint64_t nextUs = 0;
            if (!waitEdgeUs(nextUs)) return 3u;
            if (nextUs <= prevUs || (nextUs - prevUs) > 0xffffffffULL) {
                res.periodUs = 0;
                validStreak = 0;
            } else {
                const uint32_t dt = uint32_t(nextUs - prevUs);
                res.periodUs = dt;
                if (dt >= 15500u && dt <= 18000u) {
                    if (++validStreak >= 2u) break;
                } else {
                    validStreak = 0;
                }
            }
            prevUs = nextUs;
        }
        if (validStreak < 2u) return 4u;
        res.intCountAfterTe0 = io.read(PP0IntCountVal);
        const uint64_t verifyStartUs = nowUs();
        const bool verifyOk = verifyTransfer();
        const uint64_t verifyEndUs = nowUs();
        const uint64_t verifySpanUs = verifyEndUs >= verifyStartUs ? (verifyEndUs - verifyStartUs) : 0ULL;
        res.verifyTransferUs = verifySpanUs > 0xffffffffULL ? 0xffffffffu : uint32_t(verifySpanUs);
        return verifyOk ? 0u : 5u;
    };
    uint32_t code = tryProfile(
        TearCheckSyncConfigVsync, TearCheckSyncConfigVsync,
        TearCheckSyncInitVal, TearCheckStartPos,
        TearCheckSyncWrCount, TearCheckSyncWrCount,
        TearCheckRdPtrIrq, true, TearCheckSyncThresh, TearCheckWrPtrIrq);
    if (code != 0u) {
        restoreOrig();
        res.android3840FailReason = code;
        const uint32_t startThresh0 = (res.origThresh0 & 0xffffu) ? (res.origThresh0 & 0xffffu) : 4u;
        const uint32_t startThresh1 = (res.origThresh1 & 0xffffu) ? (res.origThresh1 & 0xffffu) : 4u;
        code = tryProfile(
            res.origCfg0 | SyncVsyncInEn, res.origCfg1 | SyncVsyncInEn,
            Height, Height,
            Height + startThresh0 + 1u, Height + startThresh1 + 1u,
            Height + 1u, false, 0u, 0u);
    }
    if (code != 0u) return revert(code);
    recordAfter();
    res.active = true;
    res.reasonCode = 0;
    return res;
}
template<class IO> inline void disableHardwareTE(IO &io, const HwTeProbeResult &res) {
    io.write(PP0TearCheckEn, res.origEn0);
    io.write(PP1TearCheckEn, res.origEn1);
    io.barrier();
    io.write(PP0SyncConfigVsync, res.origCfg0);
    io.write(PP1SyncConfigVsync, res.origCfg1);
    io.write(PP0SyncConfigHeight, res.origHeight0);
    io.write(PP1SyncConfigHeight, res.origHeight1);
    io.write(PP0SyncWrCount, res.origWrCount0);
    io.write(PP1SyncWrCount, res.origWrCount1);
    io.write(PP0VsyncInitVal, res.origInitVal0);
    io.write(PP1VsyncInitVal, res.origInitVal1);
    io.write(PP0SyncThresh, res.origThresh0);
    io.write(PP1SyncThresh, res.origThresh1);
    io.write(PP0StartPos, res.origStartPos0);
    io.write(PP1StartPos, res.origStartPos1);
    io.write(PP0RdPtrIrq, res.origRdPtr0);
    io.write(PP1RdPtrIrq, res.origRdPtr1);
    io.write(PP0WrPtrIrq, res.origWrPtr0);
    io.write(PP1WrPtrIrq, res.origWrPtr1);
    if ((res.origVsyncSel & MdpVsyncSelDualMask) != 0u) {
        io.write(MdpVsyncSel, res.origVsyncSel);
    }
    io.barrier();
}
}
