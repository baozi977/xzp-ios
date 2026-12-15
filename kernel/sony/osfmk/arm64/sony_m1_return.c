/* Sony M1 bring-up return channel.
 * Adapted from the tested HackiOS loader_return.c TTBR0 return mechanism.
 * Reference: work/ios18/legacy-reference/osfmk/arm64/loader_return.c.
 * M1 scope is one CPU, no kernel-owned storage/GPU/display hardware.
 */
#include <mach/mach_types.h>
#include <kern/startup.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <kern/misc_protos.h>
#include <arm64/proc_reg.h>
#include <pexpert/pexpert.h>
#include "SonyReturnMap.h"
#include "SonyRetainedAksLog.h"

volatile uint64_t xzpios_m1_slot[4] __attribute__((used,aligned(8))) = {
    0x545352444c554e58ULL, 0, 0, 0
};
char xzpios_m1_log[4 * 1024 * 1024];
uint32_t xzpios_m1_log_len;
static uint64_t xzpios_log_total, xzpios_log_dropped;
static bool xzpios_m1_returned;
static unsigned char sony_log_lock;
extern void sony_smp_return_prepare(void);
void sony_emergency_note(unsigned reason, unsigned tick);
static uint64_t xzpios_m1_l1[512] __attribute__((aligned(4096)));
static uint64_t xzpios_m1_l2[512] __attribute__((aligned(4096)));

void xzpios_m1_log_putc(char c);
void xzpios_m1_return(void);
extern void redwood_ufs_quiesce(void);
extern void sony_m2_persist_flush_for_return(void);
extern bool sony_watchdog_restore_for_return(void);
extern void sony_boot_record_export_for_return(void);

static struct SonyRetainedAksLog retained_aks;

static void xzpios_retained_emit(char c)
{
    ++xzpios_log_total;
    if (xzpios_m1_log_len < sizeof(xzpios_m1_log) - 160) xzpios_m1_log[xzpios_m1_log_len++] = c;
    else ++xzpios_log_dropped;
}

void xzpios_m1_log_putc(char c)
{
    uint64_t daif = __builtin_arm_rsr64("DAIF");
    __asm__ volatile("msr daifset,#15" ::: "memory");
    while (__atomic_test_and_set(&sony_log_lock, __ATOMIC_ACQUIRE)) {
        __builtin_arm_wsr64("DAIF", daif);
        __asm__ volatile("isb\nyield\nmsr daifset,#15" ::: "memory");
    }
    sony_retained_aks_putc(&retained_aks, c, xzpios_retained_emit);
    __atomic_clear(&sony_log_lock, __ATOMIC_RELEASE);
    __builtin_arm_wsr64("DAIF", daif);
}
static uint64_t xzpios_m1_pa(const void *va)
{
    return (uint64_t)va + xzpios_m1_slot[3];
}
void xzpios_m1_return(void)
{
#if ARM_PGSHIFT == 12
    uint64_t stub = xzpios_m1_slot[1];
    uint64_t tcr = __builtin_arm_rsr64("TCR_EL1");
    uint64_t t0sz = tcr & 63;
    if (!stub || xzpios_m1_returned || t0sz < 25 || t0sz > 33 ||
        (stub >> (64 - t0sz)) != 0) return;
    SONY_RETURN_PLAN plan;
    if(!sony_return_plan(stub,xzpios_m1_slot[2],&plan))return;
    sony_emergency_note(2, 0);
    extern void sony_rt_memory_dump(void);
    sony_rt_memory_dump();
    sony_smp_return_prepare();
    xzpios_m1_returned = true;
    if (!sony_watchdog_restore_for_return()) {
        const char *message="\nSONY_WATCHDOG_RETURN_HALTED restore_readback_failed\n";
        while (*message) xzpios_m1_log_putc(*message++);
        __asm__ volatile("msr daifset,#15\nisb" ::: "memory");
        for (;;) __asm__ volatile("wfi" ::: "memory");
    }
    sony_boot_record_export_for_return();
    redwood_ufs_quiesce();
    __asm__ volatile("msr daifset,#15\nmsr cntv_ctl_el0,xzr\nmsr cntp_ctl_el0,xzr\nisb" ::: "memory");
    xzpios_m1_l1[stub >> 30] = xzpios_m1_pa(xzpios_m1_l2) | ARM_TTE_TYPE_TABLE | ARM_TTE_VALID;
    for(unsigned i=0;i<plan.count;++i)
    xzpios_m1_l2[(plan.blocks[i] >> 21) & 511] = plan.blocks[i] | ARM_TTE_VALID | ARM_TTE_TYPE_BLOCK |
        ARM_TTE_BLOCK_AF | ARM_TTE_BLOCK_SH(SH_OUTER_MEMORY) | ARM_TTE_BLOCK_AP(AP_RWNA) |
        ARM_TTE_BLOCK_ATTRINDX(CACHE_ATTRINDX_WRITEBACK);
    /* XZPIOS_LOG_ACCOUNTING: report saturation even when the log is full. */
    sony_retained_aks_flush(&retained_aks, xzpios_retained_emit);
    char coalesced[128];
    int count = snprintf(coalesced, sizeof(coalesced),
        "\nXZPIOS_LOG_COALESCED source=AppleSEPKeyStore repeated_lines=%llu\n",
        retained_aks.suppressed);
    if (count > 0 && (unsigned)count < sizeof(coalesced)) {
        for (int i = 0; i < count; ++i) xzpios_retained_emit(coalesced[i]);
    }
    char footer[160];
    int footer_len=snprintf(footer,sizeof(footer),"\nXZPIOS_LOG_ACCOUNTING capacity=%lu total=%llu dropped=%llu\n",(unsigned long)sizeof(xzpios_m1_log),xzpios_log_total,xzpios_log_dropped);
    if (footer_len > 0 && (unsigned)footer_len < sizeof(footer)) {
        unsigned pos=xzpios_m1_log_len;
        if (pos+(unsigned)footer_len > sizeof(xzpios_m1_log)) pos=sizeof(xzpios_m1_log)-(unsigned)footer_len;
        for (int i=0;i<footer_len;i++) xzpios_m1_log[pos+i]=footer[i];
        xzpios_m1_log_len=pos+(unsigned)footer_len;
    }
    uint64_t ctr = __builtin_arm_rsr64("CTR_EL0"), line = 4ULL << ((ctr >> 16) & 15);
    for (uintptr_t p = (uintptr_t)xzpios_m1_log & ~(line - 1);
         p < (uintptr_t)xzpios_m1_log + xzpios_m1_log_len; p += line)
        __asm__ volatile("dc cvac,%0" :: "r"(p) : "memory");
    for (uintptr_t p = (uintptr_t)xzpios_m1_l1; p < (uintptr_t)xzpios_m1_l1 + 4096; p += line)
        __asm__ volatile("dc cvac,%0" :: "r"(p) : "memory");
    for (uintptr_t p = (uintptr_t)xzpios_m1_l2; p < (uintptr_t)xzpios_m1_l2 + 4096; p += line)
        __asm__ volatile("dc cvac,%0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    register uint64_t table __asm__("x0") = xzpios_m1_pa(xzpios_m1_l1);
    register uint64_t log __asm__("x2") = xzpios_m1_pa(xzpios_m1_log);
    register uint64_t length __asm__("x3") = xzpios_m1_log_len;
    register uint64_t control __asm__("x4") = tcr;
    register uint64_t dest __asm__("x5") = stub;
    __asm__ volatile(
        "bic x4,x4,#0x80\nmsr tcr_el1,x4\nmsr ttbr0_el1,x0\nisb\n"
        "tlbi vmalle1\ndsb sy\nisb\nmov x0,x2\nmov x1,x3\nmov x2,xzr\nmov x3,xzr\nbr x5\n"
        :: "r"(table), "r"(log), "r"(length), "r"(control), "r"(dest) : "memory");
    __builtin_unreachable();
#endif
}
static void xzpios_m1_timeout(__unused thread_call_param_t a, __unused thread_call_param_t b)
{
    sony_m2_persist_flush_for_return();
    const char *s = "\nXZPIOS M1 TIMER EXPIRED\n";
    while (*s) xzpios_m1_log_putc(*s++);
    xzpios_m1_return();
}
static void sony_loader_control_init(void);
static void xzpios_m1_timer_init(void)
{
    sony_loader_control_init();
    uint32_t seconds = 90;
    uint64_t deadline;
    PE_parse_boot_argn("loader_return_after", &seconds, sizeof(seconds));
    if (seconds < 65 || seconds > 1800) seconds = 90;
    thread_call_t call = thread_call_allocate(xzpios_m1_timeout, NULL);
    if (!call) return;
    clock_interval_to_deadline(seconds, NSEC_PER_SEC, &deadline);
    thread_call_enter_delayed(call, deadline);
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, xzpios_m1_timer_init);

/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#include <stddef.h>
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error Sony emergency records require little-endian storage
#endif

enum { SonyEmergencyBankBytes = 4096, SonyEmergencyHeaderBytes = 32,
       SonyEmergencyTailBytes = 1952, SonyEmergencyRecordBytes = 2000,
       SonyEmergencyPayloadBytes = 4032, SonyEmergencyCommit = 0x314d4552 };

struct SonyEmergencyRecord {
    uint64_t sequence, time_ns;
    uint32_t reason, cpu, log_bytes, tail_bytes, flags, tick;
    unsigned char tail[SonyEmergencyTailBytes];
    uint32_t checksum, commit;
};
#ifdef __cplusplus
static_assert(sizeof(struct SonyEmergencyRecord) == SonyEmergencyRecordBytes, "emergency record ABI");
static_assert(offsetof(struct SonyEmergencyRecord, checksum) == 1992, "emergency checksum ABI");
#else
_Static_assert(sizeof(struct SonyEmergencyRecord) == SonyEmergencyRecordBytes, "emergency record ABI");
_Static_assert(offsetof(struct SonyEmergencyRecord, checksum) == 1992, "emergency checksum ABI");
#endif

static inline uint32_t SonyEmergencyHash(const unsigned char *data, unsigned length)
{
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < length; ++i) hash = (hash ^ data[i]) * 16777619u;
    return hash;
}

static inline void SonyEmergencyBarrier(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __sync_synchronize();
#endif
}

static inline int SonyEmergencyOverlap(uintptr_t first, unsigned count, uintptr_t other, unsigned bytes)
{
    return first > UINTPTR_MAX - count || other > UINTPTR_MAX - bytes ||
           (count && bytes && first < other + bytes && other < first + count);
}

// Called by one nonblocking owner. Slot 191 is scratch only during XNU's
// lifetime. After all CPUs stop, the normal exporter may use all 192 slots.
static inline int SonyEmergencyWrite(volatile unsigned char *bank, unsigned bank_bytes,
                                    const unsigned char run[16], uint32_t epoch,
                                    struct SonyEmergencyRecord *record)
{
    static const unsigned char magic[8] = {'X','Z','P','E','M','R','1',0};
    if (!bank || bank_bytes != SonyEmergencyBankBytes || (uintptr_t)bank % 4 || !run || !record || !epoch ||
        (uintptr_t)record % __alignof__(struct SonyEmergencyRecord) ||
        SonyEmergencyOverlap((uintptr_t)bank, bank_bytes, (uintptr_t)run, 16) ||
        SonyEmergencyOverlap((uintptr_t)bank, bank_bytes, (uintptr_t)record, sizeof(*record))) return 0;
    if (
        !record->sequence || !record->time_ns || record->cpu >= 8 || record->reason < 1 || record->reason > 4 ||
        record->tail_bytes > SonyEmergencyTailBytes || record->tail_bytes > record->log_bytes || record->flags > 1) return 0;
    unsigned nonzero = 0;
    for (unsigned i = 0; i < 16; ++i) nonzero |= run[i];
    if (!nonzero) return 0;

    volatile uint32_t *ram_header = (volatile uint32_t *)(void *)bank;
    volatile unsigned char *payload = bank + 12 + 32;
    volatile uint32_t *format = (volatile uint32_t *)(void *)(payload + 24);
    int fresh = ram_header[0] != 0x43474244u ||
                ram_header[1] != 32 + SonyEmergencyPayloadBytes ||
                ram_header[2] != 32 + SonyEmergencyPayloadBytes ||
                format[0] != 1 || format[1] != SonyEmergencyRecordBytes;
    for (unsigned i = 0; i < 8; ++i) fresh |= payload[i] != magic[i];
    for (unsigned i = 0; i < 16; ++i) fresh |= payload[8 + i] != run[i];
    if (fresh) {
        ram_header[0] = 0;
        unsigned char digits[10];
        unsigned count = 0, value = epoch, offset = 0;
        do { digits[count++] = (unsigned char)('0' + value % 10); value /= 10; } while (value);
        for (unsigned i = 0; i < 4; ++i) bank[12 + offset++] = '=';
        while (count) bank[12 + offset++] = digits[--count];
        bank[12 + offset++] = '.';
        while (offset < 29) bank[12 + offset++] = '0';
        bank[12 + offset++] = '-'; bank[12 + offset++] = 'D'; bank[12 + offset] = '\n';
        for (unsigned i = 0; i < SonyEmergencyPayloadBytes; ++i) payload[i] = 0;
        for (unsigned i = 0; i < 8; ++i) payload[i] = magic[i];
        for (unsigned i = 0; i < 16; ++i) payload[8 + i] = run[i];
        format[0] = 1; format[1] = SonyEmergencyRecordBytes;
    }
    record->checksum = SonyEmergencyHash((const unsigned char *)record, offsetof(struct SonyEmergencyRecord, checksum));
    record->commit = SonyEmergencyCommit;
    volatile unsigned char *target = payload + SonyEmergencyHeaderBytes +
                                     (record->sequence & 1u) * SonyEmergencyRecordBytes;
    volatile uint32_t *commit = (volatile uint32_t *)(void *)(target + offsetof(struct SonyEmergencyRecord, commit));
    *commit = 0;
    SonyEmergencyBarrier();
    const unsigned char *input = (const unsigned char *)record;
    for (unsigned i = 0; i < offsetof(struct SonyEmergencyRecord, commit); ++i) target[i] = input[i];
    SonyEmergencyBarrier();
    *commit = SonyEmergencyCommit;
    ram_header[1] = 32 + SonyEmergencyPayloadBytes;
    ram_header[2] = 32 + SonyEmergencyPayloadBytes;
    SonyEmergencyBarrier();
    ram_header[0] = 0x43474244u;
    SonyEmergencyBarrier();
    return 1;
}

/* Reset breadcrumbs use one reserved, device-mapped ramoops bank. */
#include <arm/machine_routines.h>

static volatile unsigned char *sony_emergency_bank;
static unsigned char sony_emergency_run[16];
static uint32_t sony_emergency_epoch;
static unsigned char sony_emergency_lock;
static bool sony_emergency_initialized;
static struct SonyEmergencyRecord sony_emergency_record;

static void
sony_emergency_init(void)
{
    if (sony_emergency_initialized) return;
    sony_emergency_initialized = true; /* Only the process monitor initializes. */
    uint32_t enabled = 0, address = 0, bytes = 0;
    /* The loader emits this opt-in only after its Sony boot-CPU check. The
     * callback itself may run on either CPU cluster, whose MIDRs differ. */
    if (!PE_get_default("sony-emergency-enabled", &enabled, sizeof(enabled)) || enabled != 1 ||
        !PE_get_default("sony-emergency-address", &address, sizeof(address)) || address != 0xffcbf000u ||
        !PE_get_default("sony-emergency-bytes", &bytes, sizeof(bytes)) || bytes != 4096 ||
        !PE_get_default("sony-emergency-run", sony_emergency_run, sizeof(sony_emergency_run)) ||
        !PE_get_default("sony-emergency-epoch", &sony_emergency_epoch, sizeof(sony_emergency_epoch)) ||
        !sony_emergency_epoch) return;
    unsigned nonzero = 0;
    for (unsigned i = 0; i < sizeof(sony_emergency_run); ++i) nonzero |= sony_emergency_run[i];
    if (!nonzero) return;
    volatile unsigned char *mapped = (volatile unsigned char *)ml_io_map(address, bytes);
    __atomic_store_n(&sony_emergency_bank, mapped, __ATOMIC_RELEASE);
    printf("SONY_EMERGENCY_READY address=%x bytes=%u mapped=%u normal_aux_banks=192\n",
           address, bytes, mapped != NULL);
}

void sony_emergency_note(unsigned reason, unsigned tick);

void
sony_emergency_note(unsigned reason, unsigned tick)
{
    if (reason == 1) sony_emergency_init();
    volatile unsigned char *bank = __atomic_load_n(&sony_emergency_bank, __ATOMIC_ACQUIRE);
    if (!bank || reason < 1 || reason > 4 ||
        __atomic_test_and_set(&sony_emergency_lock, __ATOMIC_ACQUIRE)) return;
    struct SonyEmergencyRecord *record = &sony_emergency_record;
    if (record->sequence == UINT64_MAX) goto done;
    ++record->sequence;
    uint64_t now;
    clock_get_uptime(&now);
    absolutetime_to_nanoseconds(now, &record->time_ns);
    uint32_t affinity = __builtin_arm_rsr64("MPIDR_EL1") & 0xffffff;
    record->cpu = ((affinity >> 8) & 0xff) * 4 + (affinity & 0xff);
    record->reason = reason;
    if (reason == 1) record->tick = tick;
    record->flags = 1; /* Keep the preceding tail if the logger is busy. */
    uint64_t daif = __builtin_arm_rsr64("DAIF");
    __asm__ volatile("msr daifset,#15" ::: "memory");
    if (!__atomic_test_and_set(&sony_log_lock, __ATOMIC_ACQUIRE)) {
        unsigned length = xzpios_m1_log_len;
        if (length <= sizeof(xzpios_m1_log)) {
            unsigned count = length < SonyEmergencyTailBytes ? length : SonyEmergencyTailBytes;
            record->log_bytes = length;
            record->tail_bytes = count;
            for (unsigned i = 0; i < SonyEmergencyTailBytes; ++i)
                record->tail[i] = i < count ? xzpios_m1_log[length - count + i] : 0;
            record->flags = 0;
        }
        __atomic_clear(&sony_log_lock, __ATOMIC_RELEASE);
    }
    __builtin_arm_wsr64("DAIF", daif);
    (void)SonyEmergencyWrite(bank, 4096, sony_emergency_run, sony_emergency_epoch, record);
done:
    __atomic_clear(&sony_emergency_lock, __ATOMIC_RELEASE);
}

/* OSFMK side: BSD sysctl registration stays in kern_sysctl.c. */

static thread_call_t sony_explicit_return_call;
static unsigned sony_explicit_return_requested;

static void
sony_explicit_return(__unused thread_call_param_t first, __unused thread_call_param_t second)
{
    const char *message = "\nSONY_EXPLICIT_LOADER_RETURN source=root-sysctl\n";
    while (*message) xzpios_m1_log_putc(*message++);
    sony_m2_persist_flush_for_return();
    sony_emergency_note(4, 0);
    xzpios_m1_return();
}

kern_return_t sony_loader_return_request(void);
kern_return_t sony_loader_return_request(void)
{
    if (!sony_explicit_return_call || !__atomic_load_n(&sony_emergency_bank, __ATOMIC_ACQUIRE))
        return KERN_NOT_SUPPORTED;
    unsigned previous = 0;
    if (!__atomic_compare_exchange_n(&sony_explicit_return_requested, &previous, 1, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return KERN_FAILURE;
    uint64_t deadline;
    clock_interval_to_deadline(2, NSEC_PER_SEC, &deadline);
    thread_call_enter_delayed(sony_explicit_return_call, deadline);
    return KERN_SUCCESS;
}

static void
sony_loader_control_init(void)
{
    uint32_t enabled = 0;
    if (PE_get_default("sony-emergency-enabled", &enabled, sizeof(enabled)) && enabled == 1)
        sony_explicit_return_call = thread_call_allocate(sony_explicit_return, NULL);
}
