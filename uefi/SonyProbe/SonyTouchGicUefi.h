/* Sony UEFI backend for the TLMM summary IRQ lease. */
#pragma once
#include "SonyTouchGicLease.h"

#define SONY_TOUCH_GICD 0x17a00000ULL

STATIC uint32_t SonyTouchGicRead32(VOID *Context, unsigned Register)
{
    return SonySessionLoad(Context, SONY_TOUCH_GICD + Register);
}

STATIC VOID SonyTouchGicWrite32(VOID *Context, unsigned Register, uint32_t Value)
{
    SonySessionWrite(Context, SONY_TOUCH_GICD + Register, Value);
}

STATIC uint64_t SonyTouchGicRead64(VOID *Context, unsigned Register)
{
    (VOID)Context;
    uint64_t Value = *(volatile uint64_t *)(UINTN)(SONY_TOUCH_GICD + Register);
    __asm__ volatile("dmb sy" ::: "memory");
    return Value;
}

STATIC uint8_t SonyTouchGicRead8(VOID *Context, unsigned Register)
{
    (VOID)Context;
    uint8_t Value = *(volatile uint8_t *)(UINTN)(SONY_TOUCH_GICD + Register);
    __asm__ volatile("dmb sy" ::: "memory");
    return Value;
}

STATIC VOID SonyTouchGicWrite64(VOID *Context, unsigned Register, uint64_t Value)
{
    (VOID)Context;
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint64_t *)(UINTN)(SONY_TOUCH_GICD + Register) = Value;
    __asm__ volatile("dsb sy" ::: "memory");
}

STATIC VOID SonyTouchGicWrite8(VOID *Context, unsigned Register, uint8_t Value)
{
    (VOID)Context;
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint8_t *)(UINTN)(SONY_TOUCH_GICD + Register) = Value;
    __asm__ volatile("dsb sy" ::: "memory");
}

STATIC CONST SONY_TOUCH_GIC_OPS SonyTouchGicOps = {
    &SonyNativeTouchContext, SonyTouchGicRead32, SonyTouchGicRead64, SonyTouchGicRead8,
    SonyTouchGicWrite32, SonyTouchGicWrite64, SonyTouchGicWrite8, SonySessionWait,
};
STATIC SONY_TOUCH_GIC_LEASE SonyTouchGicLease;
STATIC BOOLEAN SonyTouchGicNativeEntered;
STATIC BOOLEAN SonyTouchGicNativeMasked;

/* Run after PrepareGicForKernel and before the actual jump. */
STATIC EFI_STATUS SonyTouchGicPrepare(VOID)
{
    if (SonyNativeTouchLease.phase != SONY_TOUCH_LEASE_READY ||
        (SonyNativeTouchLease.irq_config & 1) ||
        (SonyTouchGicRead32(NULL, 0) & 0x12) != 0x12) {
        return EFI_NOT_READY;
    }
    int Result = sony_touch_gic_open(&SonyTouchGicLease, &SonyTouchGicOps);
    DEBUG((DEBUG_INFO, "SONY_TOUCH_GIC_READY intid=240 rc=%d\n", Result));
    return Result ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

STATIC EFI_STATUS SonyTouchGicMaskReturned(VOID)
{
    if (!SonyTouchGicNativeEntered || SonyTouchGicNativeMasked) {
        return EFI_SUCCESS;
    }
    if (SonyNativeTouchLease.phase != SONY_TOUCH_LEASE_RETURNED) {
        return EFI_NOT_READY;
    }
    int Result = sony_touch_gic_mask(&SonyTouchGicLease, &SonyTouchGicOps);
    SonyTouchGicNativeMasked = Result == 0;
    DEBUG((DEBUG_INFO, "SONY_TOUCH_GIC_MASKED intid=240 rc=%d\n", Result));
    return Result ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

/* Return the parent only after the child has been disabled and restored. */
STATIC EFI_STATUS SonyTouchGicFinish(VOID)
{
    if (!SonyTouchGicNativeEntered) {
        SonyTouchGicLease.owned = 0; /* No native register writes took place. */
        return EFI_SUCCESS;
    }
    if (!SonyTouchGicNativeMasked || sony_touch_native_owned(&SonyNativeTouchLease)) {
        return EFI_NOT_READY;
    }
    int Result = sony_touch_gic_close(&SonyTouchGicLease, &SonyTouchGicOps);
    DEBUG((DEBUG_INFO, "SONY_TOUCH_GIC_CLOSED intid=240 rc=%d still_owned=%u\n",
        Result, SonyTouchGicLease.owned));
    return Result ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}
