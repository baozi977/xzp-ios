/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#define SONY_USB_GIC_HANDLE 0x200u
#define SONY_USB_SPMI_HANDLE 0x202u
#include "SonyGpuProviders.h"

STATIC VOID
SonyUsbEmitRanges(CONST UINT64 GicRange[3], BOOLEAN TouchReady)
{
    CONST UINT64 Ranges[][3] = {
        {GicRange[0], GicRange[1], GicRange[2]},
        {0x0c900000,0x0c900000,0x90000},
        {0x0cd00000,0x0cd00000,0x40000},
        {0x0c8c0000,0x0c8c0000,0x40000},
        {0x00200000, 0x00100000, 0x00094000},
        {0x00778000, 0x00778000, 0x7000},
        {0x00784238, 0x00784238, 4},
        {0x01660000, 0x01660000, 0x60000},
        {0x01fcb24c, 0x01fcb24c, 4},
        {0x0800a000, 0x0800a000, 0x3000},
        {0x0800f000, 0x0800f000, 0x1000},
        {0x08400000, 0x08400000, 0x1000000},
        {0x09400000, 0x09400000, 0x1000000},
        {0x0a400000, 0x0a400000, 0x220000},
        {0x0a800000, 0x0a800000, 0xf8c00},
        {0x0c012000, 0x0c012000, 0x2a8},
        {0x17911000, 0x17911000, 0x1000},
        {0x05000000,0x05000000,0x40000},
        {0x05040000,0x05040000,0x10000},
        {0x01000000,0x01000000,0x80000},
        {0x05065000,0x05065000,0x9000},
        {0x179c0000, 0x179c0000, 0x4000},
        {SONY_TOUCH_DT_TLMM_PHYS, SONY_TOUCH_DT_TLMM_PHYS, SONY_TOUCH_DT_TLMM_BYTES},
        {SONY_TOUCH_DT_QUP_PHYS, SONY_TOUCH_DT_QUP_PHYS, SONY_TOUCH_DT_QUP_BYTES},
    };
    DtProp("ranges", Ranges, TouchReady ? sizeof(Ranges) : sizeof(Ranges) - 2 * sizeof(Ranges[0]));
}

STATIC VOID
SonyUsbEmitProviders(UINT32 SpmiTrigger, UINT32 Vid, UINT32 Pid, BOOLEAN TouchReady)
{
    CONST UINT64 Gcc[] = {0x00200000, 0x94000};
    CONST UINT64 Rpm[] = {0x778000, 0x7000, 0x17911000, 0x1000};
    CONST UINT64 Spmi[] = {0x800f000, 0x1000, 0x8400000, 0x1000000,
        0x9400000, 0x1000000, 0xa400000, 0x220000, 0x800a000, 0x3000};
    CONST UINT64 Phy[] = {0x0c012000, 0x2a8, 0x01fcb24c, 4, 0x00784238, 4};
    /* Use the existing GCC child alias. The low child range belongs to GIC. */
    CONST UINT64 Core[] = {0x0a800000, 0xcd00, 0x0a8f8800, 0x400, 0x01680000, 0x10000,
        0x0020f000, 0x1000, 0x00205000, 0x1000, 0x00282000, 0x1000, 0x0c012000, 0x2a8};
    CONST UINT32 SpmiIrq[] = {358, 1};
    (VOID)SpmiTrigger;
    CONST UINT32 Clocks[] = {75,0,77,0,176,0,185,0,186,0,116, 0, 117, 0, 118, 0, 121, 0, 170, 0, 37, 0, 46, 0};
    CONST UINT32 Domains[] = {2};
    CONST UINT32 Resets[] = {18, 106};
    CONST UINT32 Supplies[] = {257, 880000, 258, 1200000, 268, 1800000, 280, 3088000};
    CONST UINT32 Rails[] = {257, 880000, 880000, 880000, 258, 1200000, 1200000, 1200000,
        268, 1800000, 1800000, 1800000, 280, 1848000, 3088000, 3088000};
    CONST UINT32 Tune[] = {0x4, 0x13, 0x18c, 0x7c, 0x2c, 0x80, 0x184, 0x0a,
        0x23c, 0x05, 0x240, 0x0f, 0x244, 0xd4, 0x248, 0x04, 0xb4, 0x19};
    CONST UINT32 Connector[] = {2, 0x4500, 0, 0};
    CONST UINT32 PmicIrqs[] = {2, 0x11, 0, 3, 2, 0x11, 1, 3, 2, 0x11, 2, 3,
        2, 0x13, 3, 3, 2, 0x13, 4, 3, 2, 0x13, 7, 1,
        0, 0x08, 0, 3, 0, 0x08, 1, 3, 0, 0x08, 5, 1,
        0, 0xc5, 0, 3, 0, 0xc4, 0, 3};
    CONST UINT32 ButtonMap[] = {0x30, 0, 0, 0, 15, 0xe9, 1, 0, 6, 15, 0xea, 1, 0, 5, 15};
    CONST UINT32 UsbIrq[] = {163, 0};
    CONST UINT32 Controller[] = {60000000, 32, 3};
    CONST UINT32 Identity[] = {Vid, Pid};

    DtBegin("gcc");
    DtString("compatible", "qcom,gcc-msm8998");
    DtProp("reg", Gcc, sizeof(Gcc));
    DtU32("qcom,gcc-handoff-version", 1);
    DtProp("qcom,owned-clocks", Clocks, TouchReady ? sizeof(Clocks) : sizeof(Clocks) - 4 * sizeof(Clocks[0]));
    DtProp("qcom,owned-domains", Domains, sizeof(Domains));
    DtProp("qcom,owned-resets", Resets, sizeof(Resets));
    DtEnd();

    /* Full Sony boot policy is freshly ACKed by the Resident producer. */
    DtBegin("power-controller@778000");
    DtString("compatible", "qcom,glink-rpm");
    DtProp("reg", Rpm, sizeof(Rpm));
    DtProp("qcom,regulator-limits", Rails, sizeof(Rails));
    SonyGpuEmitRpmPolicy();
    DtEnd();

    DtBegin("power-controller@800f000");
    DtString("compatible", "qcom,spmi-pmic-arb");
    const UINT32 BatteryObserver[]={1,2,0x4000,0x4100,0x1000,0x1600,5000};
    DtProp("qcom,battery-observer",BatteryObserver,sizeof(BatteryObserver));
    DtProp("reg", Spmi, sizeof(Spmi));
    DtU32("interrupt-parent", SONY_USB_GIC_HANDLE);
    DtProp("interrupts", SpmiIrq, sizeof(SpmiIrq));
    DtProp("interrupt-controller", SpmiIrq, 0);
    DtU32("#interrupt-cells", 4);
    DtU32("AAPL,phandle", SONY_USB_SPMI_HANDLE);
    SonyGpuEmitSpmiPolicy();
    DtProp("qcom,owned-irqs", PmicIrqs, sizeof(PmicIrqs));
    DtProp("qcom,button-map", ButtonMap, sizeof(ButtonMap));
    DtProp("qcom,usb-connector", Connector, sizeof(Connector));
    {
        CONST UINT32 PmicRtc[] = {0, 0x6000};
        CONST UINT64 PmicRtcUtcOffset = 1767456576ULL;
        DtProp("qcom,pmic-rtc", PmicRtc, sizeof(PmicRtc));
        DtProp("qcom,pmic-rtc-utc-offset", &PmicRtcUtcOffset, sizeof(PmicRtcUtcOffset));
    }
    DtEnd();

    DtBegin("phy@c012000");
    DtString("compatible", "qcom,msm8998-qusb2-phy");
    DtProp("reg", Phy, sizeof(Phy));
    DtProp("qcom,usb-phy-supplies", Supplies, sizeof(Supplies));
    DtU32("qcom,usb-phy-differential-ref", 0);
    DtProp("qcom,usb-phy-device-init", Tune, sizeof(Tune));
    DtU32("qcom,usb-phy-otp-trim-offset", 5);
    DtEnd();

    DtBegin("usb@a800000");
    DtString("compatible", "sony,maple-dwc3");
    DtProp("reg", Core, sizeof(Core));
    DtU32("interrupt-parent", SONY_USB_GIC_HANDLE);
    DtProp("interrupts", UsbIrq, sizeof(UsbIrq));
    DtProp("qcom,usb-controller-resources", Controller, sizeof(Controller));
    DtU32("qcom,usb-resource-handoff", 1);
    DtU32("sony,maple-usb-physical32", 1);
    DtProp("sony,maple-usb-cdc-identity", Identity, sizeof(Identity));
    DtString("configuration-string", "sonyComposite");
    DtEnd();
}
