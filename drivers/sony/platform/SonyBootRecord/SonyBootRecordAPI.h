/* SPDX-License-Identifier: MIT
 * Private, kernel-to-Kext platform boot-record API. Not a userspace ABI.
 */
#ifndef XZPIOS_SONY_BOOT_RECORD_API_H
#define XZPIOS_SONY_BOOT_RECORD_API_H
#include <stdint.h>

enum {
    SonyBootRecordVersion = 1,
    SonyBootRecordAppCapacity = 4096, /* Sony backend limit, including NUL. */
    SonyBootRecordStage = 1, SonyBootRecordAppName = 2,
    SonyBootRecordHasStage = 1, SonyBootRecordHasAppName = 2,
    SonyBootRecordOK = 0, SonyBootRecordBadArgument = 1,
    SonyBootRecordNotReady = 2, SonyBootRecordIOError = 3
};
struct SonyBootRecordInput {
    uint32_t version, size, kind, stage, app_bytes, reserved;
    /* Borrowed kernel UTF-8 input, NUL included in app_bytes. Stage input:
     * app_name=NULL/app_bytes=0. App input: stage=0 and 1<=app_bytes<=4096.
     * The implementation copies the bytes before returning; it never retains
     * this pointer. No structure is copied directly from a userspace address.
     */
    const char *app_name;
};
struct SonyBootRecordSnapshot {
    uint32_t version, size;
    uint64_t sequence, time_ns; /* Actual successful commit order and time. */
    uint32_t valid_flags, stage, app_bytes, last_kind;
    char app_name[SonyBootRecordAppCapacity];
};
/* The kernel serializes the atomic current snapshot, stores the real input,
 * then copies that stored state to observed. Unused bytes must be zero so a
 * subsequent copy can be compared byte-for-byte. State survives Kext teardown.
 * Durability: KernelLifetime + ReturnExport only; no bite-reset guarantee.
 */
#ifdef __cplusplus
extern "C" {
#endif
int sony_boot_record_commit(const struct SonyBootRecordInput *input,
    struct SonyBootRecordSnapshot *observed);
int sony_boot_record_copy(struct SonyBootRecordSnapshot *observed);
#ifdef __cplusplus
}
static_assert(sizeof(SonyBootRecordInput)==32, "arm64 private input ABI");
static_assert(sizeof(SonyBootRecordSnapshot)==4136, "arm64 private snapshot ABI");
#endif
#endif
