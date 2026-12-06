// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Included after Sony's Dt helpers in XnuBoot.h.
// Emits /arm-io/performance-controller@179c0000 with an uncommitted 80-byte
// qcom,cpu-osm-handoff mailbox that SonyOsmBridge populates after verifying
// CPRh calibration, OSM LUTs, ACD, and live local PLL boot clocks.
STATIC VOID SonyOsmEmitProviders(VOID)
{
    CONST UINT64 Reg[] = {0x179c0000ULL, 0x4000ULL};
    UINT32 Handoff[20];
    ZeroMem(Handoff, sizeof(Handoff));
    Handoff[1] = sizeof(Handoff);
    DtBegin("performance-controller@179c0000");
    DtString("compatible", "qcom,cpu-clock-osm-msm8998-v2");
    DtProp("reg", Reg, sizeof(Reg));
    DtProp("qcom,cpu-osm-handoff", Handoff, sizeof(Handoff));
    DtEnd();
}
