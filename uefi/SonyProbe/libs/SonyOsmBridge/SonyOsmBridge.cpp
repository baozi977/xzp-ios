// SPDX-License-Identifier: GPL-2.0-only
// Sony XZ Premium (MSM8998 v2.1, boardID 8, TZ.BF.4.0.6-00095) OSM/CPRh/ACD bridge.
#include <Uefi.h>
extern "C" {
#include <Library/ArmMmuLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include "SonyOsmBridge.h"
}
#include "osm_firmware.h"
#include "osm_mmio.h"
#include "osm_peer.h"
#include "../osm/QcomOSM/CPRhInitialization.h"
#include "../osm/QcomOSM/OSMInitialization.h"
#include "../osm/QcomOSM/OSMHandoff.h"
#include "../osm/QcomOSM/OSMSecureIO.h"
#include "../osm/QcomOSM/OSMController.h"
#include "../osm/QcomOSM/SMCCC.h"

// PSCI CPU_ON target for temporary performance core bring-up (MMU & D-cache off).
extern "C" VOID bridge_osm_peer_entry(VOID);
__asm__(".text\n.balign 64\n.global bridge_osm_peer_entry\nbridge_osm_peer_entry:\n"
        "msr daifset,#15\nic iallu\ndsb sy\nisb\nmov x19,x0\nmrs x2,mpidr_el1\nstr x2,[x19,#128]\n"
        "dsb sy\nmov x2,#1\nstr x2,[x19,#64]\ndsb sy\n"
        "1: ldr x2,[x19]\ncmp x2,#1\nb.ne 1b\n"
        "mov x0,#2\nmovk x0,#0x8400,lsl #16\nmov x1,#0\nsmc #0\n"
        "str x0,[x19,#136]\nmov x2,#2\nstr x2,[x19,#64]\ndsb sy\n"
        "2: wfe\nb 2b\n");

namespace {

constexpr uint64_t kMaxDtBytes = 0x14000ULL;
constexpr struct { uint64_t address, bytes; } kMmioWindows[] = {
    {0x00100000ULL, 0x94000ULL},
    {0x00784000ULL, 0x1000ULL},
    {0x179c0000ULL, 0xc000ULL},
    {0x179d1000ULL, 0x1000ULL},
    {0x17910000ULL, 0x8000ULL},
    {0x17810000ULL, 0x8000ULL},
};

struct CPRAccess {
    uint32_t cluster, offset, value, write;
};

struct SessionState {
    QcomCPRh::Identity identity;
    QcomCPRh::Plan plans[2];
    CPRAccess cprTrace[32];
    uint64_t peerMailbox;
    uint32_t cprAccesses;
    bool timerFailure;
};

// Zero-initialized POD avoids any .init_array entries in freestanding EDK2.
SessionState gState{};

void sonyPuts(const char *s) {
    DEBUG((DEBUG_INFO, "%a", s));
}

void sonyHex(uint64_t v) {
    DEBUG((DEBUG_INFO, "%lx", v));
}

void sonyClean(uint64_t first, uint64_t end) {
    if (end > first) {
        WriteBackDataCacheRange(reinterpret_cast<void *>(static_cast<uintptr_t>(first)),
                                static_cast<UINTN>(end - first));
    }
}

void copyBytes(void *dst, const void *src, size_t n) {
    auto *d = static_cast<volatile uint8_t *>(dst);
    const auto *s = static_cast<const uint8_t *>(src);
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

void zeroBytes(void *dst, size_t n) {
    auto *d = static_cast<volatile uint8_t *>(dst);
    for (size_t i = 0; i < n; ++i) d[i] = 0;
}

uint32_t readLe32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

bool cstrEqual(const char *a, const char *b, unsigned maxLen) {
    for (unsigned i = 0; i < maxLen; ++i) {
        if (a[i] != b[i]) return false;
        if (!a[i]) return true;
    }
    return false;
}

const uint8_t *walkDt(const uint8_t *p, const uint8_t *first, const uint8_t *end,
                      unsigned depth, const char *node, const char *prop,
                      uint8_t **outPtr, uint32_t *outBytes) {
    if (depth > 31 || p < first || p > end || static_cast<size_t>(end - p) < 8) return nullptr;
    const uint32_t count = readLe32(p);
    const uint32_t children = readLe32(p + 4);
    p += 8;
    if (count > 512 || children > 512) return nullptr;
    const uint8_t *props = p;
    const char *name = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        if (static_cast<size_t>(end - p) < 36) return nullptr;
        const uint32_t n = readLe32(p + 32);
        if (n > 0x400000U) return nullptr;
        const uint32_t aligned = (n + 3U) & ~3U;
        if (aligned < n || aligned > static_cast<size_t>(end - p) - 36U) return nullptr;
        const char *pname = reinterpret_cast<const char *>(p);
        if (cstrEqual(pname, "name", 32)) {
            name = reinterpret_cast<const char *>(p + 36);
            if (!n || name[n - 1] != '\0') return nullptr;
        }
        p += 36 + aligned;
    }
    if (name && node && cstrEqual(name, node, 64)) {
        const uint8_t *q = props;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t n = readLe32(q + 32);
            const uint32_t aligned = (n + 3U) & ~3U;
            if (cstrEqual(reinterpret_cast<const char *>(q), prop, 32)) {
                if (*outPtr) return nullptr;
                *outPtr = const_cast<uint8_t *>(q + 36);
                *outBytes = n;
            }
            q += 36 + aligned;
        }
    }
    for (uint32_t i = 0; i < children; ++i) {
        p = walkDt(p, first, end, depth + 1, node, prop, outPtr, outBytes);
        if (!p) return nullptr;
    }
    return p;
}

void *findDtProperty(void *tree, uint32_t treeBytes, const char *node, const char *prop, uint32_t *outBytes) {
    if (!tree || !treeBytes || treeBytes > kMaxDtBytes || !node || !prop || !outBytes) return nullptr;
    const auto *first = static_cast<const uint8_t *>(tree);
    const auto *end = first + treeBytes;
    uint8_t *found = nullptr;
    uint32_t bytes = 0;
    if (walkDt(first, first, end, 0, node, prop, &found, &bytes) != end) {
        *outBytes = 0;
        return nullptr;
    }
    *outBytes = bytes;
    return found;
}

bool insideRange(uint64_t a, uint64_t n, uint64_t b, uint64_t l) {
    return n && a >= b && (a - b) < l && n <= l - (a - b);
}

bool allowedMmioWindow(uint64_t address, uint64_t bytes) {
    for (const auto &w : kMmioWindows) {
        if (insideRange(address, bytes, w.address, w.bytes)) return true;
    }
    return false;
}

EFI_STATUS attributesMmio(void *, uint64_t address, uint64_t bytes, uint64_t attributes) {
    if (!BridgeOSMMMIO::validRange(address, bytes) || !allowedMmioWindow(address, bytes)) {
        return EFI_ACCESS_DENIED;
    }
    if (attributes != BridgeOSMMMIO::Attributes &&
        attributes != (BridgeOSMMMIO::Attributes | EFI_MEMORY_RO)) {
        return EFI_ACCESS_DENIED;
    }
    const EFI_STATUS status = ArmSetMemoryAttributes(
        static_cast<EFI_PHYSICAL_ADDRESS>(address), static_cast<UINT64>(bytes), static_cast<UINT64>(attributes));
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
    return status;
}

uint64_t translateMmio(void *, uint64_t address, bool write) {
    uint64_t par = 0;
    if (write) __asm__ volatile("at s1e1w,%1\n\tisb\n\tmrs %0,par_el1" : "=r"(par) : "r"(address) : "memory");
    else __asm__ volatile("at s1e1r,%1\n\tisb\n\tmrs %0,par_el1" : "=r"(par) : "r"(address) : "memory");
    return par;
}

void logMmio(const BridgeOSMMMIO::Evidence &e, bool ready, bool finalCheck) {
    sonyPuts("[OSM MMIO] final="); sonyHex(finalCheck ? 1 : 0);
    sonyPuts(" ready="); sonyHex(ready ? 1 : 0);
    sonyPuts(" address="); sonyHex(e.address);
    sonyPuts(" read="); sonyHex(e.read);
    sonyPuts(" write="); sonyHex(e.write);
    sonyPuts(" status="); sonyHex(static_cast<uint64_t>(e.status));
    sonyPuts(" calls="); sonyHex(e.calls);
    sonyPuts(" retry="); sonyHex(e.retry ? 1 : 0); sonyPuts("\n");
}

uint32_t read32(uint64_t address) {
    uint32_t value = *reinterpret_cast<volatile const uint32_t *>(static_cast<uintptr_t>(address));
    __asm__ volatile("uxtw %x0,%w0\n\tdmb oshld" : "+r"(value) :: "memory");
    return value;
}

void write32(uint64_t address, uint32_t value) {
    __asm__ volatile("dmb oshst" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(static_cast<uintptr_t>(address)) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

uint64_t counter() {
    uint64_t v = 0;
    __asm__ volatile("mrs %0,cntpct_el0" : "=r"(v));
    return v;
}

void waitUS(unsigned us) {
    if (gState.timerFailure) return;
    const uint64_t start = counter();
    const uint64_t ticks = (uint64_t(us) * 19200000ULL + 999999ULL) / 1000000ULL;
    uint64_t remaining = 2000000ULL + uint64_t(us) * 512ULL;
    while (counter() - start < ticks) {
        if (!remaining--) { gState.timerFailure = true; return; }
        __asm__ volatile("yield");
    }
}

void traceCpr(unsigned cluster, uint32_t offset, uint32_t value, bool write) {
    gState.cprTrace[gState.cprAccesses++ % 32] = {cluster, offset, value, write ? 1U : 0U};
}

void logCpr() {
    const unsigned begin = gState.cprAccesses > 32 ? gState.cprAccesses - 32 : 0;
    for (unsigned i = begin; i < gState.cprAccesses; ++i) {
        const auto &r = gState.cprTrace[i % 32];
        sonyPuts("[OSM CPR] cluster="); sonyHex(r.cluster);
        sonyPuts(" offset="); sonyHex(r.offset);
        sonyPuts(" value="); sonyHex(r.value);
        sonyPuts(" write="); sonyHex(r.write); sonyPuts("\n");
    }
}

struct PeerIO {
    int32_t psci(uint64_t function, uint64_t a, uint64_t b, uint64_t c) {
        QcomSecure::Registers r{};
        r.x[0] = function; r.x[1] = a; r.x[2] = b; r.x[3] = c;
        QcomSecure::smc(r);
        return static_cast<int32_t>(r.x[0]);
    }
    uint64_t read(unsigned offset) {
        const auto address = gState.peerMailbox + offset;
        __asm__ volatile("dc ivac,%0\n\tdsb sy" :: "r"(address) : "memory");
        const auto value = *reinterpret_cast<volatile const uint64_t *>(static_cast<uintptr_t>(address));
        __asm__ volatile("dmb sy" ::: "memory");
        return value;
    }
    void stop() {
        *reinterpret_cast<volatile uint64_t *>(static_cast<uintptr_t>(gState.peerMailbox)) = 1ULL;
        __asm__ volatile("dc cvac,%0\n\tdsb sy\n\tsev" :: "r"(gState.peerMailbox) : "memory");
    }
    void delay(unsigned us) { waitUS(us); }
};

void logPeer(const BridgeOSMPeer::Result &r) {
    sonyPuts("[OSM peer] status="); sonyHex(static_cast<uint64_t>(int64_t(r.status)));
    sonyPuts(" affinity="); sonyHex(r.observedAffinity);
    sonyPuts(" owned="); sonyHex(r.owned ? 1 : 0);
    sonyPuts(" ready="); sonyHex(r.ready ? 1 : 0);
    sonyPuts(" stopped="); sonyHex(r.stopped ? 1 : 0); sonyPuts("\n");
}

void barrier(void *) { __asm__ volatile("dsb sy\n\tisb" ::: "memory"); }
void delayCb(void *, unsigned us) { waitUS(us); }
uint32_t firmwareRead(void *, uint64_t address) { return gState.timerFailure ? UINT32_MAX : read32(address); }
void firmwareWrite(void *, uint64_t address, uint32_t value) { if (!gState.timerFailure) write32(address, value); }
const BridgeOSMFirmware::IO kClockIO{nullptr, firmwareRead, firmwareWrite, delayCb};

struct Monitor {
    void smc(QcomSecure::Registers &r) {
        if (gState.timerFailure) { r.x[0] = static_cast<uint64_t>(-12); return; }
        QcomSecure::smc(r);
    }
    void sleep(unsigned ms) { waitUS(ms * 1000U); }
};
using Secure = QcomOSMInit::SecureIO<Monitor>;

bool osmRead(void *, unsigned region, uint32_t offset, uint32_t &value) {
    if (gState.timerFailure || region > 3 || (offset & 3U) || offset >= (region < 2 ? 0x2000U : 0x800U)) return false;
    const uint64_t base = region < 2 ? QcomOSMInit::osmBase(region) : QcomOSMInit::acdBase(region - 2);
    value = read32(base + offset);
    return true;
}

bool osmWrite(void *, unsigned region, uint32_t offset, uint32_t value) {
    if (gState.timerFailure || region > 3 || (offset & 3U) || offset >= (region < 2 ? 0x2000U : 0x800U)) return false;
    const uint64_t base = region < 2 ? QcomOSMInit::osmBase(region) : QcomOSMInit::acdBase(region - 2);
    write32(base + offset, value);
    return true;
}

bool secureRead(void *context, uint32_t physical, uint32_t &value) {
    return !gState.timerFailure && QcomOSMInit::permittedSecureRead(physical) &&
           static_cast<Secure *>(context)->read(physical, value);
}

bool secureWrite(void *context, uint32_t physical, uint32_t value) {
    return !gState.timerFailure && QcomOSMInit::permittedSecureWrite(physical) &&
           static_cast<Secure *>(context)->write(physical, value);
}

bool cprRead(void *, unsigned cluster, uint32_t offset, uint32_t &value) {
    if (gState.timerFailure || cluster > 1 || (offset & 3U) || offset >= 0x4000U) return false;
    value = read32((cluster ? 0x179c4000ULL : 0x179c8000ULL) + offset);
    traceCpr(cluster, offset, value, false);
    return true;
}

bool cprWrite(void *, unsigned cluster, uint32_t offset, uint32_t value) {
    if (gState.timerFailure || cluster > 1 || (offset & 3U) || offset >= 0x4000U) return false;
    traceCpr(cluster, offset, value, true);
    write32((cluster ? 0x179c4000ULL : 0x179c8000ULL) + offset, value);
    return true;
}

uint32_t runtimeRead(void *, unsigned, uint32_t offset) { return read32(0x179c0000ULL + offset); }
void runtimeWrite(void *, unsigned, uint32_t offset, uint32_t value) { write32(0x179c0000ULL + offset, value); }

void logOsm(const QcomOSMInit::Result &r) {
    sonyPuts("[OSM init] stage="); sonyHex(static_cast<unsigned>(r.stage));
    sonyPuts(" error="); sonyHex(static_cast<unsigned>(r.error));
    sonyPuts(" cluster="); sonyHex(r.cluster);
    sonyPuts(" offset="); sonyHex(r.offset);
    sonyPuts(" expected="); sonyHex(r.expected);
    sonyPuts(" observed="); sonyHex(r.observed);
    sonyPuts(" writes="); sonyHex(r.writes);
    sonyPuts(" enabled="); sonyHex(r.enabledMask); sonyPuts("\n");
}

void logClocks(const BridgeOSMFirmware::Evidence &e) {
    sonyPuts("[OSM clocks] failure="); sonyHex(static_cast<unsigned>(e.failure));
    sonyPuts(" address="); sonyHex(e.address);
    sonyPuts(" observed="); sonyHex(e.raw);
    sonyPuts(" expected="); sonyHex(e.expected); sonyPuts("\n");
}

bool qualifyCpu(unsigned cluster, uint32_t &outHz) {
    QcomOSMClock::State state{};
    const bool ready = QcomOSMClock::awaitBootRate(
        cluster,
        [&](uint32_t off) { return read32(QcomOSMClock::base(cluster) + off); },
        [](unsigned us) { waitUS(us); },
        state);
    outHz = state.localPLLHz();
    sonyPuts("[OSM CPU clock] cluster="); sonyHex(cluster);
    sonyPuts(" ready="); sonyHex(ready && !gState.timerFailure ? 1 : 0);
    sonyPuts(" configured-hz="); sonyHex(outHz);
    sonyPuts(" expected-hz="); sonyHex(QcomOSMClock::BootHz[cluster]);
    sonyPuts(" stable="); sonyHex(state.stable ? 1 : 0);
    for (unsigned i = 0; i < 7; ++i) { sonyPuts(" raw="); sonyHex(state.words[i]); }
    sonyPuts("\n");
    return ready && !gState.timerFailure;
}

void logCpuFailure() {
    for (unsigned c = 0; c < 2; ++c) {
        const uint64_t base = QcomOSMInit::osmBase(c);
        const uint32_t trace = read32(base + 0x1f38);
        write32(base + 0x1f38, trace | (1U << 30));
        waitUS(100);
        constexpr uint32_t offsets[] = {
            0x1004, 0x1020, 0x1028, 0x1034, 0x1b04,
            0x1f00, 0x1f04, 0x1f10, 0x1f14, 0x1f20, 0x1f2c, 0x1f38, 0x1c00, 0x1c74};
        for (uint32_t off : offsets) {
            sonyPuts("[OSM CPU failure] cluster="); sonyHex(c);
            sonyPuts(" offset="); sonyHex(off);
            sonyPuts(" value="); sonyHex(read32(base + off)); sonyPuts("\n");
        }
        write32(base + 0x1f38, trace);
        const uint64_t cpr = c ? 0x179c4000ULL : 0x179c8000ULL;
        constexpr uint32_t cprOffsets[] = {0x4, 0x8, 0x140, 0x7f8, 0x810, 0x814, 0x818, 0x824, 0x3aa0, 0x3aa4};
        for (uint32_t off : cprOffsets) {
            sonyPuts("[OSM CPR failure] cluster="); sonyHex(c);
            sonyPuts(" offset="); sonyHex(off);
            sonyPuts(" value="); sonyHex(read32(cpr + off)); sonyPuts("\n");
        }
        sonyPuts("[OSM SAW failure] cluster="); sonyHex(c);
        sonyPuts(" pmic-status="); sonyHex(read32(QcomOSMClock::base(c) + 0x2c18));
        sonyPuts("\n");
    }
}

bool verifyTzParametersReadOnly(Secure &secure) {
    for (unsigned c = 0; c < 2; ++c) {
        const uint32_t osmBase = QcomOSMInit::osmBase(c);
        for (unsigned i = 0; i < sizeof(QcomOSMTZ::BootParameters) / sizeof(QcomOSMTZ::BootParameters[0]); ++i) {
            const auto &p = QcomOSMTZ::BootParameters[i];
            const uint32_t addr = osmBase + QcomOSMTZ::seq(p.number);
            uint32_t observed = 0;
            if (!secure.read(addr, observed) || observed != p.initial[c]) {
                sonyPuts("[OSM TZ skip] cluster="); sonyHex(c);
                sonyPuts(" seq="); sonyHex(p.number);
                sonyPuts(" expected="); sonyHex(p.initial[c]);
                sonyPuts(" observed="); sonyHex(observed); sonyPuts("\n");
                return false;
            }
        }
    }
    return true;
}

int skipPreMutation(EFI_BOOT_SERVICES *bs, int code) {
    if (gState.peerMailbox && bs && bs->FreePages) {
        bs->FreePages(static_cast<EFI_PHYSICAL_ADDRESS>(gState.peerMailbox), 1);
        gState.peerMailbox = 0;
    }
    DEBUG((DEBUG_ERROR, "SONY_CPU_OSM_SKIP reason=%d\n", code));
    sonyClean(0xffcc0000ULL, 0xffd00000ULL);
    return 0;
}

int failPostMutation(EFI_BOOT_SERVICES *bs, PeerIO &peerIO, BridgeOSMPeer::Result &peer,
                     uint64_t savedDaif, int code) {
    if (peer.owned) {
        (void)BridgeOSMPeer::stop(peerIO, peer);
        logPeer(peer);
    }
    logCpuFailure();
    __asm__ volatile("msr daif,%0\n\tisb" :: "r"(savedDaif) : "memory");
    if (gState.peerMailbox && bs && bs->FreePages) {
        bs->FreePages(static_cast<EFI_PHYSICAL_ADDRESS>(gState.peerMailbox), 1);
        gState.peerMailbox = 0;
    }
    DEBUG((DEBUG_ERROR, "SONY_CPU_OSM_FAIL rc=%d\n", code));
    sonyClean(0xffcc0000ULL, 0xffd00000ULL);
    return code;
}

} // namespace

extern "C" INT32 bridge_sony_osm_handoff(
    EFI_BOOT_SERVICES *bs,
    VOID *tree,
    UINT32 treeBytes,
    UINT32 *outPostMutation
) {
    if (outPostMutation) *outPostMutation = 0;

    uint64_t midr = 0;
    __asm__ volatile("mrs %0,midr_el1" : "=r"(midr));
    if (midr != 0x51af8014ULL) {
        DEBUG((DEBUG_INFO, "SONY_CPU_OSM hardware=not-executed\n"));
        return 0;
    }

    zeroBytes(&gState, sizeof(gState));
    if (!bs || !bs->AllocatePages || !bs->FreePages || !tree) return skipPreMutation(bs, -1);

    uint64_t frequency = 0, el = 0;
    __asm__ volatile("mrs %0,cntfrq_el0" : "=r"(frequency));
    __asm__ volatile("mrs %0,CurrentEL" : "=r"(el));
    if (frequency != 19200000ULL || el != 4ULL) return skipPreMutation(bs, -2);

    uint32_t propBytes = 0;
    void *recordProperty = findDtProperty(tree, treeBytes, "performance-controller@179c0000",
                                          "qcom,cpu-osm-handoff", &propBytes);
    if (!recordProperty || propBytes != sizeof(QcomOSMHandoff::Record)) return skipPreMutation(bs, -3);
    uint32_t words[sizeof(QcomOSMHandoff::Record) / 4]{};
    copyBytes(words, recordProperty, sizeof(words));
    for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        if (words[i] != (i == 1 ? sizeof(words) : 0U)) return skipPreMutation(bs, -4);
    }

    // Sony XZ Premium (MSM8998 v2.1, boardID 8, subtype 0) verified via Android/TZ audit.
    gState.identity = {292U, 0x20001U, 8U};
    if (!QcomCPRh::supported(gState.identity)) return skipPreMutation(bs, -5);

    const BridgeOSMMMIO::IO mapping{nullptr, attributesMmio, translateMmio};
    for (const auto &w : kMmioWindows) {
        BridgeOSMMMIO::Evidence ev{};
        const bool ok = BridgeOSMMMIO::prepare(mapping, w.address, w.bytes, ev);
        logMmio(ev, ok, false);
        if (!ok) return skipPreMutation(bs, -6);
    }

    // Pre-mutation read-only check of SAW version registers and disabled OSM banks.
    for (unsigned c = 0; c < 2; ++c) {
        const uint32_t sawVer = read32(BridgeOSMFirmware::sawBase(c) + 0xfd0);
        if ((sawVer & 0xffff0000U) != 0x40010000U) return skipPreMutation(bs, -7);
        if (read32(QcomOSMInit::osmBase(c) + 0x1004) & 1U) return skipPreMutation(bs, -8);
    }

    EFI_PHYSICAL_ADDRESS mailbox = 0;
    if (EFI_ERROR(bs->AllocatePages(AllocateAnyPages, EfiLoaderData, 1, &mailbox)) || !mailbox) {
        return skipPreMutation(bs, -9);
    }
    gState.peerMailbox = static_cast<uint64_t>(mailbox);
    const uint64_t entry = reinterpret_cast<uint64_t>(&bridge_osm_peer_entry);
    const uint64_t sharedPages[] = {gState.peerMailbox, entry & ~4095ULL};
    for (uint64_t addr : sharedPages) {
        const uint64_t par = translateMmio(nullptr, addr, false);
        if ((par & 1ULL) || (par & BridgeOSMMMIO::PhysicalMask) != addr) {
            return skipPreMutation(bs, -10);
        }
    }
    for (unsigned i = 0; i < 4096 / 8; ++i) {
        reinterpret_cast<volatile uint64_t *>(static_cast<uintptr_t>(gState.peerMailbox))[i] = 0ULL;
    }
    sonyClean(gState.peerMailbox, gState.peerMailbox + 4096ULL);
    sonyClean(entry & ~63ULL, (entry + 256ULL + 63ULL) & ~63ULL);

    uint64_t fuseRows[8]{};
    for (unsigned i = 0; i < 8; ++i) {
        const uint64_t addr = QcomCPRh::kFuseBase + QcomCPRh::kFuseRowOffsets[i];
        fuseRows[i] = uint64_t(read32(addr)) | (uint64_t(read32(addr + 4ULL)) << 32);
    }
    const QcomCPRh::FuseRows fuses{fuseRows[0], fuseRows[1], fuseRows[2], fuseRows[3],
                                   fuseRows[4], fuseRows[5], fuseRows[6], fuseRows[7]};
    for (unsigned c = 0; c < 2; ++c) {
        if (!QcomCPRh::calibrate(gState.identity, fuses, c, gState.plans[c]) ||
            !QcomOSMInit::Engine::validPlan(gState.plans[c], c)) {
            return skipPreMutation(bs, -11 - int(c));
        }
        sonyPuts("[OSM calibration] cluster="); sonyHex(c);
        sonyPuts(" speed-bin="); sonyHex(gState.plans[c].speedBin);
        sonyPuts(" CPR-revision="); sonyHex(gState.plans[c].cprRevision);
        sonyPuts(" active-corners="); sonyHex(gState.plans[c].activeCount); sonyPuts("\n");
    }

    Monitor monitor;
    Secure secure(monitor);
    if (!secure.probe()) return skipPreMutation(bs, -13);
    if (!verifyTzParametersReadOnly(secure)) return skipPreMutation(bs, -14);

    // Read-only pre-mutation check on CPRh registers and GPLL0.
    BridgeOSMFirmware::Evidence clockEv{};
    if (!BridgeOSMFirmware::pllInspect(kClockIO, clockEv)) {
        logClocks(clockEv);
        return skipPreMutation(bs, -15);
    }
    const QcomCPRh::RegisterIO cprIO{nullptr, cprRead, cprWrite, barrier, delayCb};
    const QcomCPRh::Ownership ownership{true, true, true, true};
    for (unsigned c = 0; c < 2; ++c) {
        if (!QcomCPRh::inspect(gState.plans[c], cprIO, ownership)) {
            logCpr();
            return skipPreMutation(bs, -16 - int(c));
        }
    }

    // Begin hardware mutations: mask IRQ/FIQ cleanly and mark post-mutation fail-closed.
    if (outPostMutation) *outPostMutation = 1;
    uint64_t savedDaif = 0;
    __asm__ volatile("mrs %0,daif\n\tmsr daifset,#3\n\tisb" : "=r"(savedDaif) :: "memory");

    PeerIO peerIO;
    BridgeOSMPeer::Result peer{};

    if (!BridgeOSMFirmware::clocksPrepare(kClockIO, clockEv)) {
        logClocks(clockEv);
        return failPostMutation(bs, peerIO, peer, savedDaif, -20);
    }
    if (!BridgeOSMPeer::start(peerIO, entry, gState.peerMailbox, peer)) {
        logPeer(peer);
        return failPostMutation(bs, peerIO, peer, savedDaif, -21);
    }
    logPeer(peer);
    if (!BridgeOSMFirmware::clocksInspect(kClockIO, clockEv)) {
        logClocks(clockEv);
        return failPostMutation(bs, peerIO, peer, savedDaif, -22);
    }

    QcomOSMInit::IO osmIO{&secure, osmRead, osmWrite, secureRead, secureWrite, barrier, delayCb};
    const QcomOSMInit::Clocks osmClocks{clockEv.auxHz, clockEv.osmHz, clockEv.xoHz, clockEv.ready};
    QcomOSMInit::Engine engine;
    QcomOSMInit::Result osmRes{};
    if (!engine.inspect(osmIO, gState.identity, osmClocks, gState.plans, osmRes)) {
        logOsm(osmRes);
        return failPostMutation(bs, peerIO, peer, savedDaif, -23);
    }
    BridgeOSMFirmware::Evidence sawEv{};
    if (!BridgeOSMFirmware::sawPrepare(kClockIO, sawEv)) {
        logClocks(sawEv);
        return failPostMutation(bs, peerIO, peer, savedDaif, -24);
    }
    for (unsigned c = 0; c < 2; ++c) {
        if (!QcomCPRh::apply(gState.plans[c], cprIO, ownership)) {
            logCpr();
            return failPostMutation(bs, peerIO, peer, savedDaif, -25 - int(c));
        }
    }
    if (!engine.prepare(osmIO, gState.identity, osmClocks, gState.plans, osmRes)) {
        logOsm(osmRes);
        return failPostMutation(bs, peerIO, peer, savedDaif, -27);
    }
    if (!BridgeOSMFirmware::clocksInspect(kClockIO, clockEv)) {
        logClocks(clockEv);
        return failPostMutation(bs, peerIO, peer, savedDaif, -28);
    }
    if (!engine.enable()) {
        logOsm(osmRes);
        return failPostMutation(bs, peerIO, peer, savedDaif, -29);
    }
    logOsm(osmRes);

    QcomPower::OSMController runtime;
    if (runtime.initialize({nullptr, runtimeRead, runtimeWrite, delayCb, nullptr}) != QcomPower::OK ||
        !runtime.stateCount(0) || !runtime.stateCount(1) || !runtime.rate(0) || !runtime.rate(1)) {
        return failPostMutation(bs, peerIO, peer, savedDaif, -30);
    }
    for (unsigned c = 0; c < 2; ++c) {
        if (runtime.setRate(c, QcomOSMClock::BootHz[c]) != QcomPower::OK) {
            return failPostMutation(bs, peerIO, peer, savedDaif, -31 - int(c));
        }
    }
    uint32_t c0Hz = 0, c1Hz = 0;
    const bool c0Ready = qualifyCpu(0, c0Hz);
    const bool c1Ready = qualifyCpu(1, c1Hz);
    if (!c0Ready || !c1Ready) {
        return failPostMutation(bs, peerIO, peer, savedDaif, -33);
    }
    if (!BridgeOSMPeer::stop(peerIO, peer)) {
        logPeer(peer);
        return failPostMutation(bs, peerIO, peer, savedDaif, -34);
    }
    logPeer(peer);
    if (!qualifyCpu(0, c0Hz)) {
        return failPostMutation(bs, peerIO, peer, savedDaif, -35);
    }
    if (!BridgeOSMFirmware::clocksInspect(kClockIO, clockEv, true)) {
        logClocks(clockEv);
        return failPostMutation(bs, peerIO, peer, savedDaif, -36);
    }
    for (unsigned c = 0; c < 2; ++c) {
        if (!QcomCPRh::verify(gState.plans[c], cprIO)) {
            return failPostMutation(bs, peerIO, peer, savedDaif, -37);
        }
        for (unsigned row = 0; row < 40; ++row) {
            const auto &expected = gState.plans[c].osm[row];
            const uint64_t base = QcomOSMInit::osmBase(c) + 0x1150ULL + row * 32ULL;
            if (read32(base) != row || read32(base + 4ULL) != expected.frequency ||
                read32(base + 8ULL) != expected.voltage ||
                read32(base + 12ULL) != expected.overrideValue ||
                read32(base + 20ULL) != expected.spare) {
                return failPostMutation(bs, peerIO, peer, savedDaif, -38);
            }
        }
    }

    QcomOSMHandoff::Record record{};
    record.bytes = sizeof(record);
    record.chipID = gState.identity.chipID;
    record.chipVersion = gState.identity.chipVersion;
    record.boardID = gState.identity.boardID;
    record.flags = QcomOSMHandoff::Required;
    record.firmwareProfile = QcomOSMTZ::Profile;
    record.auxHz = osmClocks.auxiliaryHz;
    record.osmHz = osmClocks.osmHz;
    record.xoHz = osmClocks.xoHz;
    auto readOsm = [](unsigned c, uint32_t offset) { return read32(QcomOSMInit::osmBase(c) + offset); };
    for (unsigned c = 0; c < 2; ++c) {
        record.firmwareChecks[c] = osmRes.firmwareChecks[c];
        record.lutDigest[c] = QcomOSMHandoff::lutDigest(readOsm, c);
        record.initialDesired[c] = readOsm(c, 0x1f10);
        record.enable[c] = readOsm(c, 0x1004);
    }
    record.version = QcomOSMHandoff::Version;
    if (QcomOSMHandoff::validate(record, readOsm) != QcomOSMHandoff::Status::Accepted) {
        return failPostMutation(bs, peerIO, peer, savedDaif, -39);
    }

    record.version = 0;
    copyBytes(recordProperty, &record, sizeof(record));
    barrier(nullptr);
    const uint32_t version = QcomOSMHandoff::Version;
    copyBytes(recordProperty, &version, sizeof(version));
    barrier(nullptr);
    sonyClean(reinterpret_cast<uint64_t>(recordProperty),
              reinterpret_cast<uint64_t>(recordProperty) + sizeof(record));

    __asm__ volatile("msr daif,%0\n\tisb" :: "r"(savedDaif) : "memory");
    bs->FreePages(static_cast<EFI_PHYSICAL_ADDRESS>(gState.peerMailbox), 1);
    gState.peerMailbox = 0;

    DEBUG((DEBUG_INFO,
           "SONY_CPU_OSM_READY rc=0 chip=%u ver=%x board=%u profile=%u c0_states=%u c1_states=%u c0_hz=%u c1_hz=%u\n",
           record.chipID, record.chipVersion, record.boardID, record.firmwareProfile,
           runtime.stateCount(0), runtime.stateCount(1), c0Hz, c1Hz));
    sonyClean(0xffcc0000ULL, 0xffd00000ULL);
    return 0;
}
