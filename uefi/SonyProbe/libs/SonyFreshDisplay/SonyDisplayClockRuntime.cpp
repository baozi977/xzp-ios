// SPDX-License-Identifier: GPL-2.0-only
// Concrete Sony Resident UEFI runtime providers for ro155-clock-r3:
// 1) EFI_CLOCK_PROTOCOL (241afae6-885f-4f6c-a7ea-c28eab79c3e5, v0x10005) installed on gBS
//    for the 3 display SMMU MMSS clocks, gated on live Sony RPM/Glink takeover + real
//    MMCC GDSC/RCG/CBCR hardware readback.
// 2) Direct C accessor sony_display_cpu_services() (SonyGpuCpuServices.c pattern) returning
//    scoped EFI_CPU_ARCH_PROTOCOL strictly for EfiLoaderData display page tables in
//    0xa1000000..0xa4000000 (WriteBackInvalidate + WB|XP) WITHOUT installing
//    EFI_CPU_ARCH_PROTOCOL onto global gBS (avoiding DxeCore MemoryProtectionCpuArchProtocolNotify).
//
// Zero C++ static constructors (.init_array): EDK2 UEFI applications do not
// invoke .init_array; all runtime objects are initialized explicitly on install.

#include <Uefi.h>
#include <Protocol/Cpu.h>
#include <stddef.h>
extern "C" {
#include <Library/ArmMmuLib.h>
#include <Library/CacheMaintenanceLib.h>
#include "bridge.h"
}
#include "SonyDisplayClockProvider.h"

inline void *operator new(size_t, void *p) noexcept { return p; }

namespace {

static EFI_BOOT_SERVICES *gBootServices = nullptr;
static void *gXnuTree = nullptr;
static BOOLEAN gRpmTakeoverReady = FALSE;
static EFI_HANDLE gClockHandle = nullptr;
static BOOLEAN gClockInstalled = FALSE;
static EFI_MEMORY_DESCRIPTOR gMemMap[512];

static bool insideRange(uint64_t a, uint64_t n, uint64_t b, uint64_t l) {
    return n != 0 && a >= b && (a - b) < l && n <= l - (a - b);
}

static bool ownedDisplayTableRam(uint64_t addr, uint64_t bytes) {
    if (!gBootServices || !gBootServices->GetMemoryMap) return false;
    if (!insideRange(addr, bytes, 0xa1000000ULL, 0x03000000ULL)) return false;
    UINTN mapBytes = sizeof(gMemMap), key = 0, stride = 0;
    UINT32 version = 0;
    if (EFI_ERROR(gBootServices->GetMemoryMap(&mapBytes, gMemMap, &key, &stride, &version)) ||
        stride < sizeof(EFI_MEMORY_DESCRIPTOR) || (mapBytes % stride) != 0) {
        return false;
    }
    for (UINTN at = 0; at < mapBytes; at += stride) {
        auto *d = reinterpret_cast<EFI_MEMORY_DESCRIPTOR *>(reinterpret_cast<uint8_t *>(gMemMap) + at);
        if (d->Type == EfiLoaderData && d->NumberOfPages <= 0x4000 &&
            insideRange(addr, bytes, d->PhysicalStart, d->NumberOfPages << 12)) {
            return true;
        }
    }
    return false;
}

static EFI_CPU_ARCH_PROTOCOL gDisplayCpuProto;

static EFI_STATUS EFIAPI displayCpuFlushDataCache(
    EFI_CPU_ARCH_PROTOCOL *self,
    EFI_PHYSICAL_ADDRESS start,
    UINT64 length,
    EFI_CPU_FLUSH_TYPE flushType)
{
    if (self != &gDisplayCpuProto || !length) return EFI_INVALID_PARAMETER;
    if (!ownedDisplayTableRam(start, length)) return EFI_ACCESS_DENIED;
    if (flushType == EfiCpuFlushTypeWriteBack) {
        WriteBackDataCacheRange(reinterpret_cast<VOID *>(static_cast<UINTN>(start)), static_cast<UINTN>(length));
    } else if (flushType == EfiCpuFlushTypeInvalidate) {
        InvalidateDataCacheRange(reinterpret_cast<VOID *>(static_cast<UINTN>(start)), static_cast<UINTN>(length));
    } else if (flushType == EfiCpuFlushTypeWriteBackInvalidate) {
        WriteBackInvalidateDataCacheRange(reinterpret_cast<VOID *>(static_cast<UINTN>(start)), static_cast<UINTN>(length));
    } else {
        return EFI_UNSUPPORTED;
    }
    return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI displayCpuSetMemoryAttributes(
    EFI_CPU_ARCH_PROTOCOL *self,
    EFI_PHYSICAL_ADDRESS baseAddress,
    UINT64 length,
    UINT64 attributes)
{
    if (self != &gDisplayCpuProto || !length || ((baseAddress | length) & 4095ULL) != 0) {
        return EFI_INVALID_PARAMETER;
    }
    if (!ownedDisplayTableRam(baseAddress, length)) return EFI_ACCESS_DENIED;
    if (attributes != (EFI_MEMORY_WB | EFI_MEMORY_XP)) return EFI_ACCESS_DENIED;
    return ArmSetMemoryAttributes(baseAddress, length, attributes);
}

struct SonyMmccRuntimeIo {
    uint32_t read(uint32_t offset) const {
        auto v = *reinterpret_cast<volatile uint32_t *>(SonyDisplayClock::MmccBase + offset);
        __asm__ volatile("uxtw %x0,%w0\n\tdmb oshld" : "+r"(v) :: "memory");
        return v;
    }
    void write(uint32_t offset, uint32_t value) {
        __asm__ volatile("dmb oshst" ::: "memory");
        *reinterpret_cast<volatile uint32_t *>(SonyDisplayClock::MmccBase + offset) = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    void delay(unsigned us) const {
        uint64_t first = 0, now = 0, hz = 0;
        __asm__ volatile("mrs %0,cntpct_el0" : "=r"(first));
        __asm__ volatile("mrs %0,cntfrq_el0" : "=r"(hz));
        if (!hz) hz = 19200000ULL;
        const uint64_t ticks = (hz * us + 999999ULL) / 1000000ULL;
        do {
            __asm__ volatile("mrs %0,cntpct_el0" : "=r"(now));
        } while (now - first < ticks);
    }
    bool rpmReady() const {
        if (!gRpmTakeoverReady || !gXnuTree) return false;
        uint32_t bytes = 0;
        const void *handoff = dt_property(gXnuTree, "power-controller@778000", "qcom,rpm-transport-handoff", &bytes);
        return SonyDisplayClock::rpmTransportHandoffValid(handoff, bytes);
    }
};

using RuntimeProvider = SonyDisplayClock::Provider<SonyMmccRuntimeIo>;
static SonyMmccRuntimeIo gMmccIo;
alignas(RuntimeProvider) static uint8_t gClockProviderStorage[sizeof(RuntimeProvider)];
static RuntimeProvider *gClockProvider = nullptr;

} // namespace

extern "C" EFI_STATUS sony_display_cpu_services(
    EFI_BOOT_SERVICES *bs,
    EFI_CPU_ARCH_PROTOCOL **out)
{
    if (!bs || !out || !bs->GetMemoryMap || (gBootServices && gBootServices != bs)) {
        return EFI_INVALID_PARAMETER;
    }
    gBootServices = bs;
    auto *raw = reinterpret_cast<uint8_t *>(&gDisplayCpuProto);
    for (size_t i = 0; i < sizeof(gDisplayCpuProto); ++i) raw[i] = 0;
    gDisplayCpuProto.FlushDataCache = displayCpuFlushDataCache;
    gDisplayCpuProto.SetMemoryAttributes = displayCpuSetMemoryAttributes;
    *out = &gDisplayCpuProto;
    return EFI_SUCCESS;
}

extern "C" EFI_STATUS sony_display_protocols_install(
    EFI_BOOT_SERVICES *bs,
    VOID *tree,
    BOOLEAN rpmTakeoverReady)
{
    if (!bs || !tree || !bs->InstallProtocolInterface || !bs->LocateProtocol) {
        return EFI_INVALID_PARAMETER;
    }
    gBootServices = bs;
    gXnuTree = tree;
    gRpmTakeoverReady = rpmTakeoverReady;

    if (!gClockProvider) {
        gClockProvider = new (gClockProviderStorage) RuntimeProvider(gMmccIo);
    }

    if (!gClockInstalled) {
        EFI_GUID clockGuid = SonyDisplayClock::ProtocolGuid;
        VOID *existing = nullptr;
        if (EFI_ERROR(bs->LocateProtocol(&clockGuid, nullptr, &existing))) {
            EFI_STATUS rc = bs->InstallProtocolInterface(
                &gClockHandle, &clockGuid, EFI_NATIVE_INTERFACE, gClockProvider->protocol());
            if (EFI_ERROR(rc)) return rc;
            gClockInstalled = TRUE;
        }
    }

    // Never install EFI_CPU_ARCH_PROTOCOL onto global gBS: DxeCore registers
    // MemoryProtectionCpuArchProtocolNotify on that GUID and calls unimplemented
    // protocol slots. Instead, display_smmu.cpp queries sony_display_cpu_services()
    // directly when LocateProtocol on the CPU arch protocol returns not-found.
    EFI_CPU_ARCH_PROTOCOL *cpuServices = nullptr;
    EFI_STATUS cpuRc = sony_display_cpu_services(bs, &cpuServices);
    if (EFI_ERROR(cpuRc) || !cpuServices) return EFI_DEVICE_ERROR;

    bridge_puts("[Display SMMU] sony protocols installed clock=");
    bridge_hex(gClockInstalled ? 1 : 0);
    bridge_puts(" cpu_direct=1 rpm_ready=");
    bridge_hex(gMmccIo.rpmReady() ? 1 : 0);
    bridge_puts("\n");
    return EFI_SUCCESS;
}

extern "C" EFI_STATUS sony_display_protocols_uninstall(EFI_BOOT_SERVICES *bs) {
    EFI_STATUS firstErr = EFI_SUCCESS;
    if (!bs) bs = gBootServices;
    if (bs && bs->UninstallProtocolInterface) {
        if (gClockInstalled && gClockProvider) {
            EFI_GUID clockGuid = SonyDisplayClock::ProtocolGuid;
            EFI_STATUS rc = bs->UninstallProtocolInterface(gClockHandle, &clockGuid, gClockProvider->protocol());
            if (EFI_ERROR(rc) && !EFI_ERROR(firstErr)) firstErr = rc;
            gClockInstalled = FALSE;
            gClockHandle = nullptr;
        }
    }
    return firstErr;
}
