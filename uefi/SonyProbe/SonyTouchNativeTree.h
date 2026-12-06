/* Apple DT encoding for the Sony QUP5 touch providers. Include after Dt*(). */
#pragma once

#define SONY_TOUCH_DT_GIC_HANDLE 0x200u
#define SONY_TOUCH_DT_TLMM_HANDLE 0x201u
#define SONY_TOUCH_DT_GCC_CHILD 0x00200000ULL
#define SONY_TOUCH_DT_GCC_PHYS 0x00100000ULL
#define SONY_TOUCH_DT_GCC_BYTES 0x00094000ULL
#define SONY_TOUCH_DT_TLMM_PHYS 0x03400000ULL
#define SONY_TOUCH_DT_TLMM_BYTES 0x00c00000ULL
#define SONY_TOUCH_DT_QUP_PHYS 0x0c179000ULL
#define SONY_TOUCH_DT_QUP_BYTES 0x600ULL

/* The first entry still supplies XNU's SoC base and both GIC mappings. */
STATIC VOID
SonyTouchEmitArmIoRanges(CONST UINT64 GicRange[3])
{
    CONST UINT64 Ranges[][3] = {
        {GicRange[0], GicRange[1], GicRange[2]},
        {SONY_TOUCH_DT_GCC_CHILD, SONY_TOUCH_DT_GCC_PHYS, SONY_TOUCH_DT_GCC_BYTES},
        {SONY_TOUCH_DT_TLMM_PHYS, SONY_TOUCH_DT_TLMM_PHYS, SONY_TOUCH_DT_TLMM_BYTES},
        {SONY_TOUCH_DT_QUP_PHYS, SONY_TOUCH_DT_QUP_PHYS, SONY_TOUCH_DT_QUP_BYTES},
    };
    DtProp("ranges", Ranges, sizeof(Ranges));
}

STATIC VOID
SonyTouchEmitGicProperties(VOID)
{
    /* IODTCompareNubName compares whole, case-sensitive strings. */
    STATIC CONST CHAR8 Compatible[] = "arm,gic-v3\0ARM,gicv3";
    CONST UINT32 Present = 0;
    DtProp("compatible", Compatible, sizeof(Compatible));
    DtProp("interrupt-controller", &Present, 0);
    DtU32("#interrupt-cells", 2);
    DtU32("AAPL,phandle", SONY_TOUCH_DT_GIC_HANDLE);
}

/* Caller has verified the Sony touch and quiescent INTID 240 leases. */
STATIC VOID
SonyTouchEmitProviders(BOOLEAN EmitGcc)
{
    CONST UINT64 Gcc[] = {SONY_TOUCH_DT_GCC_CHILD, SONY_TOUCH_DT_GCC_BYTES};
    CONST UINT32 GccClocks[] = {37, 0, 46, 0}; /* retain only, no root reprogramming */
    CONST UINT64 Tlmm[] = {SONY_TOUCH_DT_TLMM_PHYS, SONY_TOUCH_DT_TLMM_BYTES};
    CONST UINT32 TlmmParent[] = {240, 1}; /* Apple INTID and level interrupt type */
    CONST UINT64 Qup[] = {SONY_TOUCH_DT_QUP_PHYS, SONY_TOUCH_DT_QUP_BYTES};
    /* 100 kHz uses the same 0x35d clock control as the measured firmware PIO. */
    CONST UINT32 QupHandoff[] = {1, 7, 19200000, 100000};
    CONST UINT32 TouchHandoff[] = {1, 7, 0};
    CONST UINT32 TouchIrq[] = {125, 2}; /* Sony GPIO125 falling edge */

    if (EmitGcc) {
        DtBegin("gcc");
        DtString("compatible", "qcom,gcc-msm8998");
        DtProp("reg", Gcc, sizeof(Gcc));
        DtU32("qcom,gcc-handoff-version", 1);
        DtProp("qcom,owned-clocks", GccClocks, sizeof(GccClocks));
        DtEnd();
    }

    DtBegin("tlmm");
    DtString("compatible", "qcom,msm8998-pinctrl");
    DtProp("reg", Tlmm, sizeof(Tlmm));
    DtU32("interrupt-parent", SONY_TOUCH_DT_GIC_HANDLE);
    DtProp("interrupts", TlmmParent, sizeof(TlmmParent));
    DtProp("interrupt-controller", TlmmParent, 0);
    DtU32("#interrupt-cells", 2);
    DtU32("AAPL,phandle", SONY_TOUCH_DT_TLMM_HANDLE);
    DtU32("qcom,owned-gpios", 125);
    DtEnd();

    DtBegin("qup5");
    DtString("compatible", "qcom,i2c-qup-v2.2.1");
    DtProp("reg", Qup, sizeof(Qup));
    DtU32("#address-cells", 2);
    DtU32("#size-cells", 0);
    DtProp("qcom,i2c-handoff", QupHandoff, sizeof(QupHandoff));
    DtBegin("touchscreen");
    DtString("compatible", "sony,s3500-rmi-hid");
    DtU64("reg", 0x2c);
    DtU32("interrupt-parent", SONY_TOUCH_DT_TLMM_HANDLE);
    DtProp("interrupts", TouchIrq, sizeof(TouchIrq));
    DtProp("synaptics,touch-handoff", TouchHandoff, sizeof(TouchHandoff));
    DtEnd();
    DtEnd();
}
