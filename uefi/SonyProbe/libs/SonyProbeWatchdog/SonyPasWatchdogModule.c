/* SPDX-License-Identifier: BSD-2-Clause */
#include "SonyPasWatchdogAbi.h"
#include "SonyPasWatchdogGuard.h"
_Static_assert(sizeof(SonyPasWatchdogIo)==24,"watchdog IO ABI");
_Static_assert(sizeof(SonyPasWatchdogReport)==48,"watchdog report ABI");
static struct SonyPasWatchdogGuard guard;
static struct SonyWdogIO access;
static SonyPasWatchdogIo owner;
static bool bound;
static unsigned report(unsigned status,SonyPasWatchdogReport *out) {
    if(out) {
        out->version=1;out->size=sizeof(*out);out->status=status;
        out->flags=(guard.active?SONY_PAS_WDOG_ACTIVE:0)|(guard.pinned?SONY_PAS_WDOG_PINNED:0)|
            (guard.lease.owned?SONY_PAS_WDOG_OWNED:0)|(guard.lease.armed?SONY_PAS_WDOG_ARMED:0)|
            (guard.lease.restored?SONY_PAS_WDOG_RESTORED:0);
        out->sequence=guard.sequence;out->completed=guard.completed;
        out->saved_enable=guard.lease.enable;out->saved_bark=guard.lease.bark;out->saved_bite=guard.lease.bite;
        out->bite_ticks=SonyWdogFrequency*31u;out->epoch=guard.epoch;
    }
    return status;
}
unsigned int sony_pas_watchdog_begin(const SonyPasWatchdogIo *io,unsigned long long epoch,unsigned int sequence,SonyPasWatchdogReport *out) {
    if(!io || !out || !io->read || !io->write || !epoch || !sequence)return report(SONY_PAS_WDOG_INPUT,out);
    if(bound && (io->context!=owner.context || io->read!=owner.read || io->write!=owner.write))return report(SONY_PAS_WDOG_BINDING,out);
    if(!bound) {owner=*io;access.context=io->context;access.read=io->read;access.write=io->write;bound=true;}
    return report(SonyPasWatchdogBegin(&guard,&access,epoch,sequence)?SONY_PAS_WDOG_OK:SONY_PAS_WDOG_NOT_READY,out);
}
unsigned int sony_pas_watchdog_ready(unsigned long long epoch,unsigned int sequence,SonyPasWatchdogReport *out) {
    if(!bound || !out)return report(SONY_PAS_WDOG_INPUT,out);
    return report(SonyPasWatchdogReady(&guard,&access,epoch,sequence)?SONY_PAS_WDOG_OK:SONY_PAS_WDOG_NOT_READY,out);
}
unsigned int sony_pas_watchdog_end(unsigned long long epoch,unsigned int sequence,unsigned int unresolved,SonyPasWatchdogReport *out) {
    if(!bound || !out || unresolved>1)return report(SONY_PAS_WDOG_INPUT,out);
    bool ok=SonyPasWatchdogEnd(&guard,&access,epoch,sequence,unresolved!=0);
    return report(ok?SONY_PAS_WDOG_OK:unresolved?SONY_PAS_WDOG_UNRESOLVED:SONY_PAS_WDOG_NOT_READY,out);
}
