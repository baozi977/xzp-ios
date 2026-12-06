/* Return the Sony TLMM summary interrupt to firmware after XNU. */
#pragma once

#define SONY_TOUCH_GIC_INTID 240u
#define SONY_TOUCH_GIC_WORD ((SONY_TOUCH_GIC_INTID / 32u) * 4u)
#define SONY_TOUCH_GIC_BIT (1u << (SONY_TOUCH_GIC_INTID % 32u))
#define SONY_TOUCH_GIC_CONFIG (0xc00u + (SONY_TOUCH_GIC_INTID / 16u) * 4u)
#define SONY_TOUCH_GIC_EDGE (2u << ((SONY_TOUCH_GIC_INTID % 16u) * 2u))
#define SONY_TOUCH_GIC_PRIORITY (0x400u + SONY_TOUCH_GIC_INTID)
#define SONY_TOUCH_GIC_ROUTE (0x6000u + SONY_TOUCH_GIC_INTID * 8u)

typedef struct {
    void *context;
    uint32_t (*read32)(void *, unsigned);
    uint64_t (*read64)(void *, unsigned);
    uint8_t (*read8)(void *, unsigned);
    void (*write32)(void *, unsigned, uint32_t);
    void (*write64)(void *, unsigned, uint64_t);
    void (*write8)(void *, unsigned, uint8_t);
    int (*delay_us)(void *, unsigned);
} SONY_TOUCH_GIC_OPS;

typedef struct {
    unsigned owned;
    uint32_t config;
    uint64_t route;
    uint8_t priority;
} SONY_TOUCH_GIC_LEASE;

static inline int
sony_touch_gic_wait(const SONY_TOUCH_GIC_OPS *ops)
{
    for (unsigned i = 0; i < 20000; ++i) {
        if (!(ops->read32(ops->context, 0) & (1u << 31))) {
            return 0;
        }
        if (ops->delay_us(ops->context, 1)) {
            break;
        }
    }
    return -1;
}

static inline int
sony_touch_gic_open(SONY_TOUCH_GIC_LEASE *lease, const SONY_TOUCH_GIC_OPS *ops)
{
    if (!lease || lease->owned || !ops || !ops->read32 || !ops->read64 || !ops->read8 ||
        !ops->write32 || !ops->write64 || !ops->write8 || !ops->delay_us) {
        return -2;
    }
    void *context = ops->context;
    const uint32_t intids = ((ops->read32(context, 4) & 31u) + 1u) * 32u;
    if (intids <= SONY_TOUCH_GIC_INTID || sony_touch_gic_wait(ops)) {
        return -3;
    }
    /* The handoff requires a quiescent SPI. Never consume firmware's IRQ. */
    uint32_t busy = ops->read32(context, 0x100u + SONY_TOUCH_GIC_WORD) |
        ops->read32(context, 0x200u + SONY_TOUCH_GIC_WORD) |
        ops->read32(context, 0x300u + SONY_TOUCH_GIC_WORD);
    if (busy & SONY_TOUCH_GIC_BIT) {
        return -4;
    }
    lease->config = ops->read32(context, SONY_TOUCH_GIC_CONFIG) & SONY_TOUCH_GIC_EDGE;
    lease->route = ops->read64(context, SONY_TOUCH_GIC_ROUTE);
    lease->priority = ops->read8(context, SONY_TOUCH_GIC_PRIORITY);
    lease->owned = 1;
    return 0;
}

/* Mask the owned SPI before restoring GPIO125 and the RMI controls. */
static inline int
sony_touch_gic_mask(SONY_TOUCH_GIC_LEASE *lease, const SONY_TOUCH_GIC_OPS *ops)
{
    if (!lease->owned) {
        return -2;
    }
    void *context = ops->context;
    ops->write32(context, 0x180u + SONY_TOUCH_GIC_WORD, SONY_TOUCH_GIC_BIT);
    if (sony_touch_gic_wait(ops) ||
        ((ops->read32(context, 0x100u + SONY_TOUCH_GIC_WORD) |
        ops->read32(context, 0x300u + SONY_TOUCH_GIC_WORD)) & SONY_TOUCH_GIC_BIT)) {
        return -5;
    }
    return 0;
}

/* Caller has masked the SPI and stopped the TLMM/RMI source before this call. */
static inline int
sony_touch_gic_close(SONY_TOUCH_GIC_LEASE *lease, const SONY_TOUCH_GIC_OPS *ops)
{
    if (!lease->owned) {
        return -2;
    }
    void *context = ops->context;
    uint32_t busy = ops->read32(context, 0x100u + SONY_TOUCH_GIC_WORD) |
        ops->read32(context, 0x300u + SONY_TOUCH_GIC_WORD);
    if (busy & SONY_TOUCH_GIC_BIT) {
        return -5;
    }
    ops->write32(context, 0x280u + SONY_TOUCH_GIC_WORD, SONY_TOUCH_GIC_BIT);
    uint32_t config = ops->read32(context, SONY_TOUCH_GIC_CONFIG);
    ops->write32(context, SONY_TOUCH_GIC_CONFIG,
        (config & ~SONY_TOUCH_GIC_EDGE) | lease->config);
    ops->write8(context, SONY_TOUCH_GIC_PRIORITY, lease->priority);
    ops->write64(context, SONY_TOUCH_GIC_ROUTE, lease->route);
    if (sony_touch_gic_wait(ops) ||
        (ops->read32(context, 0x200u + SONY_TOUCH_GIC_WORD) & SONY_TOUCH_GIC_BIT) ||
        (ops->read32(context, SONY_TOUCH_GIC_CONFIG) & SONY_TOUCH_GIC_EDGE) != lease->config ||
        ops->read8(context, SONY_TOUCH_GIC_PRIORITY) != lease->priority ||
        ops->read64(context, SONY_TOUCH_GIC_ROUTE) != lease->route) {
        return -6;
    }
    lease->owned = 0;
    return 0;
}
