/* SPDX-License-Identifier: BSD-2-Clause
 * Review draft: MSM8998 watchdog_v2 with a reversible disabled-owner lease.
 * Caller serializes every operation, including return, against all other
 * hardware writers. No IOKit, allocation, logging, or timer APIs are used here.
 */
#ifndef XZPIOS_SONY_WATCHDOG_HARDWARE_H
#define XZPIOS_SONY_WATCHDOG_HARDWARE_H
#include <stdbool.h>
#include <stdint.h>

enum {
    SonyWdogReset = 0x04, SonyWdogEnable = 0x08,
    SonyWdogBark = 0x10, SonyWdogBite = 0x14,
    SonyWdogFrequency = 32765, SonyWdogMaxSeconds = 31,
    SonyWdogMaxThreshold = 0xfffff
};
struct SonyWdogIO {
    void *context;
    uint32_t (*read)(void *, uint32_t);
    void (*write)(void *, uint32_t, uint32_t);
};
struct SonyWdogLease {
    uint32_t enable, bark, bite;
    bool owned, armed, returning, restored, faulted;
};
static inline bool SonyWdogAdopt(struct SonyWdogLease *s, const struct SonyWdogIO *io)
{
    if (!s || !io || !io->read || !io->write || s->owned || s->returning || s->faulted) return false;
    uint32_t enable = io->read(io->context, SonyWdogEnable);
    if (enable != 0) return false; /* Do not disable another owner's active dog. */
    uint32_t bark = io->read(io->context, SonyWdogBark);
    uint32_t bite = io->read(io->context, SonyWdogBite);
    if (io->read(io->context, SonyWdogEnable) != 0) return false;
    s->enable = enable; s->bark = bark; s->bite = bite;
    s->owned = true; s->armed = false; s->restored = false;
    return true; /* Adoption performs no MMIO writes. */
}
static inline bool SonyWdogArm(struct SonyWdogLease *s, const struct SonyWdogIO *io, uint32_t seconds)
{
    if (!s->owned || s->returning || s->faulted || !seconds || seconds > SonyWdogMaxSeconds) return false;
    uint32_t threshold = seconds * SonyWdogFrequency;
    s->armed = false;
    io->write(io->context, SonyWdogEnable, 0);
    if (io->read(io->context, SonyWdogEnable) != 0) {s->faulted=true;return false;}
    io->write(io->context, SonyWdogReset, 1);
    io->write(io->context, SonyWdogBark, SonyWdogMaxThreshold);
    io->write(io->context, SonyWdogBite, threshold);
    if (io->read(io->context, SonyWdogBark) != SonyWdogMaxThreshold ||
        io->read(io->context, SonyWdogBite) != threshold) {s->faulted=true;return false;}
    io->write(io->context, SonyWdogEnable, 3);
    if (io->read(io->context, SonyWdogEnable) != 3) {s->faulted=true;return false;}
    io->write(io->context, SonyWdogReset, 1);
    s->armed = true;
    return true;
}
static inline bool SonyWdogFeed(struct SonyWdogLease *s, const struct SonyWdogIO *io)
{
    if (!s->owned || !s->armed || s->returning || s->faulted) return false;
    io->write(io->context, SonyWdogReset, 1);
    return true;
}
static inline bool SonyWdogDisable(struct SonyWdogLease *s, const struct SonyWdogIO *io)
{
    if (!s->owned || s->returning) return false;
    s->armed = false; /* Further feeds stop even when the disable readback fails. */
    io->write(io->context, SonyWdogEnable, 0);
    bool ok=io->read(io->context, SonyWdogEnable) == 0;
    if(!ok)s->faulted=true;
    return ok;
}
static inline bool SonyWdogRestoreForReturn(struct SonyWdogLease *s, const struct SonyWdogIO *io)
{
    if (!s->owned) return true; /* A rejected, untouched claim has nothing to restore. */
    if (s->restored) return true;
    s->returning = true; s->armed = false; /* Linearization point: no future arm/feed. */
    io->write(io->context, SonyWdogEnable, 0);
    if (io->read(io->context, SonyWdogEnable) != 0) {s->faulted=true;return false;}
    io->write(io->context, SonyWdogBark, s->bark);
    io->write(io->context, SonyWdogBite, s->bite);
    /* The original enable was required to be exactly zero; never re-arm it. */
    io->write(io->context, SonyWdogEnable, s->enable);
    s->restored = io->read(io->context, SonyWdogEnable) == s->enable &&
        io->read(io->context, SonyWdogBark) == s->bark &&
        io->read(io->context, SonyWdogBite) == s->bite;
    if(!s->restored)s->faulted=true;
    return s->restored;
}
#endif
