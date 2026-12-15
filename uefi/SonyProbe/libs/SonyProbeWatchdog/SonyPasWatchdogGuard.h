/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "SonyWatchdogHardware.h"
/* A separate disabled-owner lease brackets one complete secure transaction.
 * It is not fed during SMC execution, BUSY retries or interrupted re-entry.
 * The native XNU watchdog sees its original disabled register state before
 * kernel entry; the EFI guard is used again only after XNU has returned. */
struct SonyPasWatchdogGuard {
    struct SonyWdogLease lease;
    uint64_t epoch;
    uint32_t sequence,completed;
    bool active,pinned;
};
static inline bool SonyPasWatchdogReady(struct SonyPasWatchdogGuard *s,const struct SonyWdogIO *io,
                                        uint64_t epoch,uint32_t sequence)
{
    if(!s || !io || !io->read || !s->active || s->pinned || s->epoch!=epoch || s->sequence!=sequence)return false;
    bool ready=io->read(io->context,SonyWdogEnable)==3 &&
        io->read(io->context,SonyWdogBark)==SonyWdogMaxThreshold &&
        io->read(io->context,SonyWdogBite)==SonyWdogFrequency*31u &&
        io->read(io->context,SonyWdogEnable)==3;
    if(!ready)s->pinned=true;
    return ready;
}
static inline bool SonyPasWatchdogBegin(struct SonyPasWatchdogGuard *s,const struct SonyWdogIO *io,
                                        uint64_t epoch,uint32_t sequence)
{
    if(!s || !io || !io->read || !io->write || !epoch || !sequence || s->active || s->pinned ||
       (s->epoch && s->epoch!=epoch) || s->sequence==UINT32_MAX || sequence!=s->sequence+1)return false;
    struct SonyWdogLease fresh={0};
    if(!SonyWdogAdopt(&fresh,io))return false;
    s->lease=fresh;s->epoch=epoch;s->sequence=sequence;s->active=true;
    if(!SonyWdogArm(&s->lease,io,31)) {s->pinned=true;return false;}
    return SonyPasWatchdogReady(s,io,epoch,sequence);
}
static inline bool SonyPasWatchdogEnd(struct SonyPasWatchdogGuard *s,const struct SonyWdogIO *io,
                                      uint64_t epoch,uint32_t sequence,bool unresolved)
{
    if(!s || !s->active)return false;
    if(s->pinned || s->epoch!=epoch || s->sequence!=sequence || unresolved) {
        s->pinned=true;return false; /* Keep the hardware bite and all PAS buffers. */
    }
    if(!SonyPasWatchdogReady(s,io,epoch,sequence) || !SonyWdogRestoreForReturn(&s->lease,io)) {
        s->pinned=true;return false;
    }
    s->active=false;++s->completed;
    return true;
}
