// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#ifdef SONY_NPA_UEFI_ABI
typedef UINT32 SonyNpaUint32;
typedef UINT64 SonyNpaUint64;
#else
#include <stdint.h>
typedef uint32_t SonyNpaUint32;
typedef uint64_t SonyNpaUint64;
#endif
#define SONY_NPA_CACHE_BYTES 20544u
typedef struct {
    SonyNpaUint32 version,bytes,stage,pages,candidates,complete,cache_bytes,cache_fnv32;
    SonyNpaUint64 base;
} SonyNpaCaptureReport;
#ifdef __cplusplus
static_assert(sizeof(SonyNpaCaptureReport)==40,"Sony NPA capture report ABI");
extern "C" {
#endif
SonyNpaUint32 sony_npa_capture(void *cache,SonyNpaCaptureReport *report);
#ifdef __cplusplus
}
#endif
