/* SPDX-License-Identifier: MIT
 * Sony kernel-owned boot records. Real input is retained and read back;
 * normal/panic loader return exports it through the existing m1 log channel.
 * This backend does not promise persistence through a hardware bite reset.
 */
#include <arm/machine_routines.h>
#include <kern/processor.h>
#include <kern/startup.h>
#include <kern/clock.h>
#include <kern/misc_protos.h>
#include <pexpert/pexpert.h>
#include "SonyBootRecordStore.h"

static struct SonyBootRecordStore sony_boot_records;
static unsigned char sony_boot_record_lock;
static char sony_boot_record_hex[2*SonyBootRecordAppCapacity+1];
static char sony_boot_record_line[2*SonyBootRecordAppCapacity+512];
extern void xzpios_m1_log_putc(char c);
void sony_boot_record_export_for_return(void);
static uint64_t SonyBootRecordGuardEnter(void)
{
    uint64_t daif=__builtin_arm_rsr64("DAIF");
    __asm__ volatile("msr daifset,#15\nisb":::"memory");
    while (__atomic_test_and_set(&sony_boot_record_lock, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");
    return daif;
}
static void SonyBootRecordGuardLeave(uint64_t daif)
{
    __atomic_clear(&sony_boot_record_lock, __ATOMIC_RELEASE);
    __builtin_arm_wsr64("DAIF",daif);__asm__ volatile("isb":::"memory");
}
static void SonyBootRecordExportLocked(const struct SonyBootRecordSnapshot *s,const char *event)
{
    static const char hex[]="0123456789abcdef";
    unsigned bytes=s->app_bytes?s->app_bytes-1:0;
    uint32_t hash=2166136261u;
    for(unsigned i=0;i<bytes;i++) {
        unsigned ch=(unsigned char)s->app_name[i];hash=(hash^ch)*16777619u;
        sony_boot_record_hex[2*i]=hex[ch>>4];sony_boot_record_hex[2*i+1]=hex[ch&15];
    }
    sony_boot_record_hex[2*bytes]=0;
    /* Console I/O takes locks and requires interrupts enabled. This path is
     * also called during panic/loader return; append only to resident RAM. */
    int count=snprintf(sony_boot_record_line,sizeof(sony_boot_record_line),"SONY_BOOT_RECORD_%s seq=%llu time_ns=%llu flags=%x stage=%u kind=%u app_bytes=%u app_fnv32=%x app_hex=%s durability=KernelLifetime+ReturnExport\n",
        event,s->sequence,s->time_ns,s->valid_flags,s->stage,s->last_kind,s->app_bytes,hash,sony_boot_record_hex);
    if(count>0 && (unsigned)count<sizeof(sony_boot_record_line))
        for(int i=0;i<count;i++)xzpios_m1_log_putc(sony_boot_record_line[i]);
}
int sony_boot_record_copy(struct SonyBootRecordSnapshot *out)
{
    uint64_t daif=SonyBootRecordGuardEnter();
    int status=SonyBootRecordStoreCopy(&sony_boot_records,out);
    SonyBootRecordGuardLeave(daif);return status;
}
int sony_boot_record_commit(const struct SonyBootRecordInput *in,struct SonyBootRecordSnapshot *out)
{
    uint64_t daif=SonyBootRecordGuardEnter(),ns=0;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    int status=SonyBootRecordStoreCommit(&sony_boot_records,in,ns,out);
    if(status==SonyBootRecordOK) {
        if(memcmp(out,&sony_boot_records.value,sizeof(*out)))status=SonyBootRecordIOError;
        else SonyBootRecordExportLocked(&sony_boot_records.value,"COMMIT");
    }
    SonyBootRecordGuardLeave(daif);return status;
}
void sony_boot_record_export_for_return(void)
{
    uint64_t daif=SonyBootRecordGuardEnter();
    if(sony_boot_records.ready)SonyBootRecordExportLocked(&sony_boot_records.value,"RETURN");
    SonyBootRecordGuardLeave(daif);
}
static void SonyBootRecordInit(void) {SonyBootRecordStoreInit(&sony_boot_records);}
STARTUP(EARLY_BOOT,STARTUP_RANK_LAST,SonyBootRecordInit);
