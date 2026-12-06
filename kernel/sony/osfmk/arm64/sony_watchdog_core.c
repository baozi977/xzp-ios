/* SPDX-License-Identifier: BSD-2-Clause
 * Sony MSM8998 watchdog owner. All hardware writes stay in this resident
 * kernel object so panic return never depends on an IOKit gate or Kext map.
 */
#include <arm/machine_routines.h>
#include <kern/processor.h>
#include <kern/startup.h>
#include <kern/misc_protos.h>
#include <pexpert/pexpert.h>
#include <vm/memory_types.h>
#include "SonyWatchdogHardware.h"
#include "SonyWatchdogAPI.h"

static volatile uint8_t *sony_wdog_regs;
static struct SonyWdogLease sony_wdog_lease;
static bool sony_wdog_hook_ready;
static uint64_t sony_wdog_feeds;
static unsigned char sony_wdog_lock;
extern void xzpios_m1_log_putc(char c);

static uint32_t SonyWdogRead(void *unused, uint32_t offset)
{
    (void)unused;
    uint32_t value = *(volatile uint32_t *)(sony_wdog_regs + offset);
    __asm__ volatile("dmb oshld" ::: "memory");
    return value;
}
static void SonyWdogWrite(void *unused, uint32_t offset, uint32_t value)
{
    (void)unused;
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint32_t *)(sony_wdog_regs + offset) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
static const struct SonyWdogIO sony_wdog_io = {0, SonyWdogRead, SonyWdogWrite};
static uint64_t SonyWdogGuardEnter(void)
{
    uint64_t daif = __builtin_arm_rsr64("DAIF");
    __asm__ volatile("msr daifset,#15\nisb" ::: "memory");
    while (__atomic_test_and_set(&sony_wdog_lock, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");
    return daif;
}
static void SonyWdogGuardLeave(uint64_t daif)
{
    __atomic_clear(&sony_wdog_lock, __ATOMIC_RELEASE);
    __builtin_arm_wsr64("DAIF", daif);
    __asm__ volatile("isb" ::: "memory");
}
static bool SonyWdogSupportedTopology(void)
{
    unsigned int count = ml_get_cpu_count();
    return count == 1 || count == 4 || count == 8;
}
static bool SonyWdogMsm8998Midr(uint64_t midr)
{
    return midr == 0x51af8014ULL || midr == 0x51af8001ULL;
}
bool sony_watchdog_claim(void)
{
    uint64_t midr=__builtin_arm_rsr64("MIDR_EL1");
    uint32_t requested=0;
    PE_parse_boot_argn("sony_watchdog",&requested,sizeof(requested));
    if(!sony_wdog_hook_ready || requested!=1 || !SonyWdogMsm8998Midr(midr) || !SonyWdogSupportedTopology())return false;
    if(!sony_wdog_regs)
        sony_wdog_regs=(volatile uint8_t *)ml_io_map_unmappable(0x17817000,0x1000,VM_WIMG_IO);
    if(!sony_wdog_regs)return false;
    uint64_t daif=SonyWdogGuardEnter();
    bool ok=SonyWdogSupportedTopology() && SonyWdogAdopt(&sony_wdog_lease,&sony_wdog_io);
    uint32_t enable=SonyWdogRead(0,SonyWdogEnable),bark=SonyWdogRead(0,SonyWdogBark),bite=SonyWdogRead(0,SonyWdogBite);
    SonyWdogGuardLeave(daif);
    printf("SONY_WATCHDOG_CLAIM accepted=%u enable=%x bark=%x bite=%x online=%u possible=%u\n",ok,enable,bark,bite,processor_avail_count,ml_get_cpu_count());
    return ok;
}
bool sony_watchdog_arm(uint32_t seconds)
{
    uint64_t daif=SonyWdogGuardEnter();
    bool ok=SonyWdogArm(&sony_wdog_lease,&sony_wdog_io,seconds);
    SonyWdogGuardLeave(daif);
    return ok;
}
bool sony_watchdog_feed(void)
{
    uint64_t daif=SonyWdogGuardEnter();
    bool ok=SonyWdogFeed(&sony_wdog_lease,&sony_wdog_io);
    if(ok)++sony_wdog_feeds;
    SonyWdogGuardLeave(daif);
    return ok;
}
bool sony_watchdog_disable(void)
{
    uint64_t daif=SonyWdogGuardEnter();
    bool ok=SonyWdogDisable(&sony_wdog_lease,&sony_wdog_io);
    SonyWdogGuardLeave(daif);
    return ok;
}
bool sony_watchdog_snapshot(uint32_t values[4])
{
    if(!sony_wdog_regs || !values)return false;
    uint64_t daif=SonyWdogGuardEnter();
    values[0]=SonyWdogRead(0,SonyWdogEnable);values[1]=SonyWdogRead(0,SonyWdogBark);values[2]=SonyWdogRead(0,SonyWdogBite);
    values[3]=sony_wdog_lease.owned | (sony_wdog_lease.armed<<1) | (sony_wdog_lease.returning<<2) | (sony_wdog_lease.restored<<3) | (sony_wdog_lease.faulted<<4);
    SonyWdogGuardLeave(daif);return true;
}
bool sony_watchdog_restore_for_return(void)
{
    uint64_t daif=SonyWdogGuardEnter();
    bool owned=sony_wdog_lease.owned;
    bool ok=SonyWdogRestoreForReturn(&sony_wdog_lease,&sony_wdog_io);
    if(owned) {
        char line[384];
        int count=snprintf(line,sizeof(line),"SONY_WATCHDOG_RETURN restored=%u enable=%x bark=%x bite=%x expected_enable=%x expected_bark=%x expected_bite=%x feeds=%llu faulted=%u\n",
            ok,SonyWdogRead(0,SonyWdogEnable),SonyWdogRead(0,SonyWdogBark),SonyWdogRead(0,SonyWdogBite),
            sony_wdog_lease.enable,sony_wdog_lease.bark,sony_wdog_lease.bite,sony_wdog_feeds,sony_wdog_lease.faulted);
        if(count>0 && (unsigned)count<sizeof(line))
            for(int i=0;i<count;i++)xzpios_m1_log_putc(line[i]);
    }
    SonyWdogGuardLeave(daif);return ok;
}
static void SonyWdogReturnHookReady(void)
{
    sony_wdog_hook_ready=true;
}
STARTUP(EARLY_BOOT,STARTUP_RANK_LAST,SonyWdogReturnHookReady);
