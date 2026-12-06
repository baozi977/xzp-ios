/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once

/* Include after the platform debug/clock helpers and before XnuBoot.h.
 * This resident firmware does not load any USB or RPM transport DXE driver.
 * These are the same device mappings exercised in the ro97a return test.
 */
STATIC UINT32 SonyUsbHandoff[7];
STATIC BOOLEAN SonyUsbResetOwned;
STATIC BOOLEAN SonyUsbEnteredKernel;
STATIC UINT32 SonyUsbSpmiTrigger;

STATIC UINT32
SonyUsbRead32(UINTN Address)
{
    CONST UINT32 Value = *(volatile UINT32 *)Address;
    __asm__ volatile("dmb sy" ::: "memory");
    return Value;
}

STATIC VOID
SonyUsbWrite32(UINTN Address, UINT32 Value)
{
    *(volatile UINT32 *)Address = Value;
    __asm__ volatile("dsb sy" ::: "memory");
}

STATIC VOID
SonyUsbWriteReset(UINT32 Value)
{
    SonyUsbWrite32(0x0010f000, Value);
}

STATIC BOOLEAN
SonyUsbCoreClocked(VOID)
{
    CONST UINTN Branches[] = {0x0010f008, 0x0010f00c, 0x0010f010, 0x00105018, 0x00182024};
    if ((SonyUsbRead32(0x0010f004) & 0x80000001u) != 0x80000000u)
        return FALSE;
    for (UINTN Index = 0; Index < ARRAY_SIZE(Branches); ++Index)
        if ((SonyUsbRead32(Branches[Index]) & 0x80000001u) != 1)
            return FALSE;
    return TRUE;
}

STATIC EFI_STATUS
SonyUsbTakeReset(VOID)
{
    CONST UINTN Bcr = 0x0010f000;
    UINT64 Midr, Frequency, Start, Now;
    __asm__ volatile("mrs %0,midr_el1" : "=r"(Midr));
    __asm__ volatile("mrs %0,cntfrq_el0" : "=r"(Frequency));
    if (Midr != 0x51af8014 || Frequency != 19200000 || SonyUsbResetOwned)
        return EFI_UNSUPPORTED;
    if (SonyUsbRead32(Bcr) != 0 || !SonyUsbCoreClocked())
        return EFI_NOT_READY;
#if SONY_USB_RETAINED
    const UINT32 Power = SonyUsbRead32(0x0c012210);
    const UINT32 Pll = SonyUsbRead32(0x0c0121a0);
    DEBUG((DEBUG_INFO, "SONY_USB_FIRMWARE_PHY power=%x pll=%x\n", Power, Pll));
    /* The stock bootloader may shut down QUSB2 when it drops Fastboot.
     * The native Sony PHY service powers and calibrates it under USB30_BCR. */
    if (Power == 0xffffffffu || Pll == 0xffffffffu)
        return EFI_NOT_READY;
#endif

    SonyUsbHandoff[1] = SonyUsbRead32(0x0a80c120);
    SonyUsbHandoff[2] = SonyUsbRead32(0x0a80c110);
    SonyUsbHandoff[3] = SonyUsbRead32(0x0a80c704);
    SonyUsbHandoff[4] = SonyUsbRead32(0x0a80c70c);
    if (SonyUsbHandoff[1] != 0x5533300a ||
        (SonyUsbHandoff[2] & (3u << 12)) != (2u << 12) ||
        (SonyUsbHandoff[3] & (1u << 31)) ||
        SonyUsbHandoff[4] == 0xffffffffu || !(SonyUsbHandoff[4] & (1u << 22)))
        return EFI_NOT_READY;
    if (SonyUsbRead32(0x0a80c110) != SonyUsbHandoff[2] ||
        SonyUsbRead32(0x0a80c704) != SonyUsbHandoff[3] ||
        !(SonyUsbRead32(0x0a80c70c) & (1u << 22)) || SonyUsbRead32(Bcr) != 0)
        return EFI_NOT_READY;

    /* The Android tree leaves the parent trigger unspecified. Preserve the
     * installed GIC type for the SPMI parent instead of borrowing Mi6's type. */
    CONST UINT32 SpmiIcfg = SonyUsbRead32(0x17a00c00 + (358 / 16) * 4);
    if (SpmiIcfg == 0xffffffffu) return EFI_DEVICE_ERROR;
    SonyUsbSpmiTrigger = (SpmiIcfg & (2u << ((358 % 16) * 2))) ? 0 : 1;

    SonyUsbResetOwned = TRUE;
    SonyUsbWriteReset(1);
    __asm__ volatile("mrs %0,cntpct_el0" : "=r"(Start));
    do {
        __asm__ volatile("mrs %0,cntpct_el0" : "=r"(Now));
    } while (Now - Start < 19200);
    SonyUsbHandoff[6] = SonyUsbRead32(Bcr);
    if (SonyUsbHandoff[6] != 1) return EFI_DEVICE_ERROR;
    SonyUsbHandoff[0] = 1;
    DEBUG((DEBUG_INFO, "SONY_USB_FIRMWARE_HANDOFF reset=1 id=%x gctl=%x dctl=%x dsts=%x\n",
        SonyUsbHandoff[1], SonyUsbHandoff[2], SonyUsbHandoff[3], SonyUsbHandoff[4]));
    return EFI_SUCCESS;
}

/* Called before XNU only, when BCR is still ours and no ring was submitted. */
STATIC EFI_STATUS
SonyUsbCancelReset(VOID)
{
    if (!SonyUsbResetOwned) return EFI_SUCCESS;
    SonyUsbWriteReset(0);
    if (SonyUsbRead32(0x0010f000) != 0) return EFI_DEVICE_ERROR;
    SonyUsbResetOwned = FALSE;
    SonyUsbHandoff[0] = 0;
    return EFI_SUCCESS;
}

/* On return XNU might have published DMA. Fence before UEFI diagnostics
 * reclaim anything. Leave the controller in BCR until the cold Android boot.
 */
STATIC BOOLEAN
SonyUsbDeviceStopped(UINT64 TimeoutTicks)
{
    UINT64 Start, Now;
    __asm__ volatile("mrs %0,cntpct_el0" : "=r"(Start));
    do {
        const UINT32 Control = SonyUsbRead32(0x0a80c704);
        const UINT32 Status = SonyUsbRead32(0x0a80c70c);
        if (Control == 0xffffffffu || Status == 0xffffffffu) return FALSE;
        if (!(Control & ((1u << 31) | (1u << 30))) && (Status & (1u << 22))) return TRUE;
        __asm__ volatile("mrs %0,cntpct_el0" : "=r"(Now));
    } while (Now - Start < TimeoutTicks);
    return FALSE;
}

STATIC EFI_STATUS
SonyUsbFenceOnReturn(VOID)
{
    if (!SonyUsbResetOwned) return EFI_SUCCESS;
    UINT32 Reset = SonyUsbRead32(0x0010f000);
    if (Reset == 0) {
        const UINTN DevControl = 0x0a80c704;
        const UINTN DevStatus = 0x0a80c70c;
        const UINT32 Global = SonyUsbCoreClocked() ? SonyUsbRead32(0x0a80c110) : 0xffffffffu;
        if (Global == 0xffffffffu || SonyUsbRead32(0x0a80c120) != 0x5533300a ||
            (Global & (3u << 12)) != (2u << 12)) {
            DEBUG((DEBUG_ERROR, "SONY_USB_FIRMWARE_RETURN clock-or-role gctl=%x reset=0\n", Global));
            return EFI_NOT_READY;
        }
        const UINT32 Dctl = SonyUsbRead32(DevControl);
        if (Dctl == 0xffffffffu) return EFI_DEVICE_ERROR;
        const UINT32 RunKeep = (1u << 31) | (1u << 19);
        SonyUsbWrite32(0x0a80c708, 0); /* DEVTEN */
        if (Dctl & RunKeep) SonyUsbWrite32(DevControl, Dctl & ~RunKeep);
        BOOLEAN Halted = SonyUsbDeviceStopped(960000); /* 50 ms at 19.2 MHz */
        if (!Halted) {
            /* Native device endpoints can still own a transfer at handoff.
             * Use the Sony DWC3 device reset and wait for its hardware ACK. */
            const UINT32 Before = SonyUsbRead32(DevControl);
            const UINT32 Dsts = SonyUsbRead32(DevStatus);
            DEBUG((DEBUG_INFO, "SONY_USB_FIRMWARE_RESET_FALLBACK dctl=%x dsts=%x\n", Before, Dsts));
            if (Before == 0xffffffffu || Dsts == 0xffffffffu) return EFI_DEVICE_ERROR;
            if (!(Before & (1u << 30))) SonyUsbWrite32(DevControl, 1u << 30);
            Halted = SonyUsbDeviceStopped(9600000); /* 500 ms, vendor reset bound */
        }
        if (Halted) {
            SonyUsbWriteReset(1);
            Reset = SonyUsbRead32(0x0010f000);
        } else {
            DEBUG((DEBUG_ERROR, "SONY_USB_FIRMWARE_STOP_TIMEOUT dctl=%x dsts=%x\n",
                SonyUsbRead32(DevControl), SonyUsbRead32(DevStatus)));
        }
    }
    DEBUG((DEBUG_INFO, "SONY_USB_FIRMWARE_RETURN reset=%x\n", Reset));
    return Reset == 1 ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}
