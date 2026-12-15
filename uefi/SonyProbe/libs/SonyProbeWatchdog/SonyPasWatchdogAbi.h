/* SPDX-License-Identifier: MIT */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    void *context;
    unsigned int (*read)(void *,unsigned int);
    void (*write)(void *,unsigned int,unsigned int);
} SonyPasWatchdogIo;
typedef struct {
    unsigned int version,size,status,flags,sequence,completed;
    unsigned int saved_enable,saved_bark,saved_bite,bite_ticks;
    unsigned long long epoch;
} SonyPasWatchdogReport;
enum {SONY_PAS_WDOG_OK,SONY_PAS_WDOG_INPUT,SONY_PAS_WDOG_BINDING,SONY_PAS_WDOG_NOT_READY,SONY_PAS_WDOG_UNRESOLVED};
enum {SONY_PAS_WDOG_ACTIVE=1,SONY_PAS_WDOG_PINNED=2,SONY_PAS_WDOG_OWNED=4,SONY_PAS_WDOG_ARMED=8,SONY_PAS_WDOG_RESTORED=16};
unsigned int sony_pas_watchdog_begin(const SonyPasWatchdogIo *,unsigned long long,unsigned int,SonyPasWatchdogReport *);
unsigned int sony_pas_watchdog_ready(unsigned long long,unsigned int,SonyPasWatchdogReport *);
unsigned int sony_pas_watchdog_end(unsigned long long,unsigned int,unsigned int,SonyPasWatchdogReport *);
#ifdef __cplusplus
}
static_assert(sizeof(SonyPasWatchdogIo)==24,"watchdog IO ABI");
static_assert(sizeof(SonyPasWatchdogReport)==48,"watchdog report ABI");
#endif
