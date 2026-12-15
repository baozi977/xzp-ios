/* SPDX-License-Identifier: BSD-2-Clause */
#include "SonyNativeDisplay.h"
#include "SonyNativeDisplayMapper.h"
#include "DisplaySMMU.h"
#include "DisplayCommandTransfer.h"
#include <AppleARMPlatform/ARMDisplayProperties.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSBoolean.h>
#include <IOKit/IOUserClient.h>
#include <kern/task.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include "SonyPanelReadback.inc"
#include <sys/types.h>
#include <sys/errno.h>
#include <sys/conf.h>
#include <sys/uio.h>
#include <sys/kauth.h>
#include <miscfs/devfs/devfs.h>

#define super IOMobileFramebufferLegacy
// Callers are bounded by takeDiagnostic. IOLog reaches the resident channel;
// ro30's kprintf diagnostics did not appear in the complete retained log.
#define DISPLAY_NATIVE_LOG(...) IOLog(__VA_ARGS__)
OSDefineMetaClassAndStructors(SonyNativeDisplay, super);
static bool number(OSDictionary *, const char *, UInt64, unsigned);

static bool takeDiagnostic(UInt32 &count, UInt32 limit = 4) {
    UInt32 previous = __atomic_load_n(&count, __ATOMIC_RELAXED);
    while (previous < limit) {
        if (__atomic_compare_exchange_n(&count, &previous, previous + 1, false,
                __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return true;
    }
    return false;
}

uint32_t SonyNativeDisplay::Registers::read(uint32_t offset) const {
    uint32_t value = *reinterpret_cast<volatile uint32_t *>(base + offset);
    __asm__ volatile("dmb oshld" ::: "memory"); return value;
}
void SonyNativeDisplay::Registers::write(uint32_t offset, uint32_t value) {
    __asm__ volatile("dmb oshst" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
    __asm__ volatile("dsb oshst" ::: "memory");
}

namespace {
struct SonyKernelSurfaceOps {
    uint64_t descriptorLength(IOMemoryDescriptor *m) const { return m->getLength(); }
    uint64_t firstPhysicalSegment(IOMemoryDescriptor *m, uint64_t *lenOut) const {
        IOByteCount segLen = 0;
        addr64_t pa = m->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
        if (lenOut) *lenOut = uint64_t(segLen);
        return uint64_t(pa);
    }
    int prepareDescriptor(IOMemoryDescriptor *m) const {
        return int(m->prepare(kIODirectionOut));
    }
    void completeDescriptor(IOMemoryDescriptor *m) const {
        m->complete(kIODirectionOut);
    }
    int flushIncoherent(IOMemoryDescriptor *m, uint64_t bytes) const {
        return int(m->performOperation(kIOMemoryIncoherentIOFlush, 0, bytes));
    }
    IOMemoryMap *createKernelReadMap(IOMemoryDescriptor *m, uint64_t bytes) const {
        return m->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapReadOnly, 0, bytes);
    }
    uint64_t mapLength(IOMemoryMap *map) const { return map->getLength(); }
    const uint8_t *mapVirtualAddress(IOMemoryMap *map) const {
        return reinterpret_cast<const uint8_t *>(map->getVirtualAddress());
    }
    void releaseMap(IOMemoryMap *map) const { map->release(); }
    void retainDescriptor(IOMemoryDescriptor *m) const { m->retain(); }
    void releaseDescriptor(IOMemoryDescriptor *m) const { m->release(); }
    void retainSurface(IOSurface *s) const { s->retain(); }
    void releaseSurface(IOSurface *s) const { s->release(); }
    void incrementSurfaceUse(IOSurface *s) const { s->nativeIncrementUseCount(); }
    void decrementSurfaceUse(IOSurface *s) const { s->nativeDecrementUseCount(); }
};
} // namespace

bool SonyNativeDisplay::configure(IOService *provider) {
    uint32_t requested=0;uint64_t midr=0;PE_parse_boot_argn("sony_display",&requested,sizeof(requested));
    __asm__ volatile("mrs %0,midr_el1":"=r"(midr));
    if(requested!=1||!SonyPanel::isSonyMsm8998Midr(midr)){
        IOLog("SONY_NATIVE_DISPLAY_MIDR_REFUSED requested=%u midr=%llx\n",requested,(unsigned long long)midr);
        return false;
    }
    // Read the nub actually matched by IOKit, rather than a global DT node.
    const char *keys[]={"display-width","display-height","display-row-bytes","display-refresh-hz","dot-pitch","framebuffer-address","framebuffer-size","display-uuid"};
    bool copied=true;for(auto key:keys){auto value=provider->getProperty(key);if(!value||!setProperty(key,value))copied=false;}
    if(!copied){IOLog("SONY_NATIVE_DISPLAY_CONFIG_FAIL stage=copy\n");return false;}
    if(!displayProperty32(this,"display-width",mode.width)||!displayProperty32(this,"display-height",mode.height)||
       !displayProperty32(this,"display-row-bytes",mode.rowBytes)||!displayProperty32(this,"display-refresh-hz",mode.refreshHz)||
       !displayProperty32(this,"dot-pitch",pixelsPerInch)||!displayProperty64(this,"framebuffer-address",mode.framebufferAddress)||
       !displayProperty64(this,"framebuffer-size",mode.framebufferSize)||!mode.valid()||mode.width!=1080||mode.height!=1920||mode.rowBytes!=4320||mode.refreshHz!=60||mode.framebufferAddress!=0xe8000000||mode.framebufferSize!=0x800000){
        IOLog("SONY_NATIVE_DISPLAY_CONFIG_FAIL stage=mode w=%u h=%u row=%u hz=%u fb=%llx sz=%llx\n",mode.width,mode.height,mode.rowBytes,mode.refreshHz,(unsigned long long)mode.framebufferAddress,(unsigned long long)mode.framebufferSize);
        return false;
    }
    auto memory=IODeviceMemory::withRange(0x0c900000,0x90000);if(!memory){IOLog("SONY_NATIVE_DISPLAY_CONFIG_FAIL stage=mdp-map\n");return false;}
    mdpMap=memory->map(kIOMapInhibitCache);memory->release();if(!mdpMap){IOLog("SONY_NATIVE_DISPLAY_CONFIG_FAIL stage=mdp-map\n");return false;}
    sonyIO.mdp=reinterpret_cast<volatile uint8_t *>(mdpMap->getVirtualAddress());regs.base=sonyIO.mdp+0x1000;
    if(!SonyPanel::retained(sonyIO)){IOLog("SONY_NATIVE_DISPLAY_CONTRACT_REFUSED\n");return false;}
    IOLog("SONY_DISPLAY_PP_REGS pp0=%x,%x,%x,%x,%x,%x,%x,%x,%x,%x,%x,%x pp1=%x,%x,%x,%x,%x,%x,%x,%x,%x,%x,%x,%x\n",
        sonyIO.read(0x71000),sonyIO.read(0x71004),sonyIO.read(0x71008),sonyIO.read(0x7100c),
        sonyIO.read(0x71010),sonyIO.read(0x71014),sonyIO.read(0x71018),sonyIO.read(0x7101c),
        sonyIO.read(0x71020),sonyIO.read(0x71024),sonyIO.read(0x7102c),sonyIO.read(0x71030),
        sonyIO.read(0x71800),sonyIO.read(0x71804),sonyIO.read(0x71808),sonyIO.read(0x7180c),
        sonyIO.read(0x71810),sonyIO.read(0x71814),sonyIO.read(0x71818),sonyIO.read(0x7181c),
        sonyIO.read(0x71820),sonyIO.read(0x71824),sonyIO.read(0x7182c),sonyIO.read(0x71830));
    sonyPanelMemory=IODeviceMemory::withRange(0x9d400000,0x600000);if(!sonyPanelMemory)return false;
    sonyPanelMap=sonyPanelMemory->map(kIOMapWriteCombineCache);if(!sonyPanelMap||sonyPanelMap->getLength()<SonyPanel::Bytes)return false;
    scanoutMemory=IODeviceMemory::withRange(mode.framebufferAddress,mode.framebufferSize);if(!scanoutMemory)return false;
    // Sony DPU fetches only 0x9d400000; 0xe8000000 holds XNU boot video BGRA.
    scanoutMap=scanoutMemory->map(kIOMapCopybackCache);if(!scanoutMap)return false;
    sonyBgrStaging=static_cast<uint8_t *>(IOMallocAligned(SonyPanel::Bytes,64));
    sonyFallbackRow=static_cast<uint8_t *>(IOMalloc(4352));
    if(!sonyBgrStaging||!sonyFallbackRow)return false;
    if(SonyConvertBgrEx(sonyBgrStaging,SonyPanel::Bytes,SonyPanel::Stride,
       reinterpret_cast<const uint8_t *>(scanoutMap->getVirtualAddress()),
       mode.framebufferSize,mode.rowBytes,mode.width,mode.height,&sonyStagingNonBlack)!=0)return false;
    // The UEFI handoff contains the retained MMSS context and the device
    // address of the boot framebuffer. Bind it before publishing the display.
    // A failed bind keeps the CPU staging path available and is recorded.
    directRequested = false;
    directGpuActive = false;
    setProperty("DisplayDirectScanoutMapperAvailable", false);
    setProperty("DisplayDirectScanoutActive", false);
    UInt32 captureState = 0;
    displayProperty32(provider, "qcom,display-smmu-status", captureState);
    IOLog("SONY_DISPLAY_SMMU_RECEIVE state=%u left=%x right=%x\n",captureState,sonyIO.read(0x5014),sonyIO.read(0x7014));
    if (auto *data=OSDynamicCast(OSData,provider->getProperty("sony,display-dma-board"))) {
        if (data->getLength()==10*sizeof(UInt32)) {
            UInt32 b[10]; memcpy(b,data->getBytesNoCopy(),sizeof(b));
            IOLog("SONY_DISPLAY_DMA_BOARD left=%x right=%x strides=%x,%x gdsc=%x clocks=%x,%x,%x votes=%u protocol=%u\n",
                b[0],b[1],b[2],b[3],b[4],b[5],b[6],b[7],b[8],b[9]);
        }
    }
    if (auto *data=OSDynamicCast(OSData,provider->getProperty("qcom,display-smmu-observed"))) {
        if (data->getLength()==sizeof(SMMU::ContextHandoff)) {
            SMMU::ContextHandoff c{}; memcpy(&c,data->getBytesNoCopy(),sizeof(c));
            IOLog("SONY_DISPLAY_DMA_CONTEXT id0=%x id1=%x id2=%x cr0=%x sid=%u slot=%u smr=%x s2cr=%x bank=%u sctlr=%x root=%llx\n",
                c.id0,c.id1,c.id2,c.control,c.stream,c.slot,c.smr,c.s2cr,c.bank,c.sctlr,c.ttbr0);
        }
    }
    if (auto *handoffData = OSDynamicCast(OSData, provider->getProperty(Display::MMU::Property))) {
        if (handoffData->getLength() == sizeof(Display::MMU::Handoff)) {
            Display::MMU::Handoff handoff{};
            memcpy(&handoff, handoffData->getBytesNoCopy(), sizeof(handoff));
            const bool committed = captureState == Display::MMU::Ready ||
                                   captureState == Display::MMU::Initialized;
            if (committed && handoff.valid() &&
                handoff.framebuffer == sonyPanelMemory->getPhysicalAddress() &&
                handoff.framebufferBytes == ((SonyPanel::Bytes + 4095u) & ~4095u) &&
                handoff.deviceAddress == sonyIO.read(0x5014) && handoff.deviceAddress == sonyIO.read(0x7014)) {
                ownedMapper = SonyNativeDisplayMapper::create(this, provider, mode, handoff.deviceAddress);
                if (ownedMapper) {
                    displayMapper = ownedMapper;
                    directRequested = directReady = true;
                    setProperty("DisplayDirectScanoutMapperAvailable", true);
                    setProperty("DisplayDirectScanoutAddress", handoff.deviceAddress, 64);
                }
            }
        }
    }
    IOLog("SONY_DIRECT_SCANOUT_STATUS source=%s ready=%u\n",ownedMapper ? "sony-mmss" : "none",directReady);
    sonyAsyncTransfer={};
    sonySwapMetrics.reset();
    sonyCompletedCaptured = false;
    sonyCaptureNextFrame = false;
    sonyCadence.resetCounters(true);
    directAsyncPending = false;
    directKickTicks = 0;
    directStageNs = 0;
    directKickGateNs = 0;
    directPendingFrame = 0;
    directKickGateSumUs = 0;
    directCompGateSumUs = 0;
    directCgPropSumUs = 0;
    directCgRetireSumUs = 0;
    directCgFinishSumUs = 0;
    directCgSuperSumUs = 0;
    directDoneMinUs = 0xffffffffu;
    directDoneSumUs = 0;
    directDoneCount = 0;
    directDoneMaxUs = 0;
    propGpuScanoutActiveValid = false;
    propGpuScanoutActive = false;
    propGpuScanoutAddrValid = false;
    propGpuScanoutAddr = 0;
    propShadowCacheDirect = false;
    teKickAllowed = false;
    pendingReadySinceTicks = 0;
    teGatedDeferredCount = 0;
    teFallbackKickCount = 0;
    effectiveRefreshPeriodNs = 1000000000ULL / 60ULL;
    effectiveRefreshTicks = 0;
    lastTeTicks = 0;
    teLeadWindowTicks = 0;
    tePollCoarseLeadTicks = 0;
    vblDeltaMinUs = 0xffffffffu;
    vblDeltaMaxUs = 0;
    vblDeltaSumUs = 0;
    vblDeltaOutliers = 0;
    vblDeltaCount = 0;
    contract={1,95,1,0,0,12,0};scanoutDeviceAddress=0x9d400000;doubleBuffered=false;commandAutoRefresh=false;commandSingleTransfer=true;
    setProperty("SonyCPUShadowCache", directReady ? "gpu-direct-iosurface-pending" : "copyback-bgr888-staging");
    setProperty("SonyNativeDisplayBackend","retained-dual-PP-BGR888-neon-async");
    setProperty("SonyNativeDisplayTiming","dual-TE-candidate-unvalidated");
    if(!configureCompletedFrame(provider))return false;
    IOLog("SONY_NATIVE_DISPLAY_CONTRACT_PASS panel=9d400000 shadow=e8000000 width=1080 height=1920 stride=3240\n");
    return true;
}

bool SonyNativeDisplay::configureBacklight(IOService *p) {
    if (!p->getProperty("display-backlight")) return true;
    if (!displayProperty32(p, "display-backlight", backlightIdentifier) || !backlightIdentifier) return false;
    auto *matching = serviceMatching("IOService");
    auto *properties = OSDictionary::withCapacity(2);
    if (!matching || !properties) { OSSafeReleaseNULL(matching); OSSafeReleaseNULL(properties); return false; }
    bool valid = number(properties, "DisplayBacklightIdentifier", backlightIdentifier, 32) &&
        number(properties, "DisplayBacklightProtocolVersion", 1, 32) &&
        matching->setObject("IOPropertyMatch", properties);
    if (valid) backlight = waitForMatchingService(matching, 5000000000ULL);
    properties->release(); matching->release();
    if (!backlight) {
        IOLog("SonyNativeDisplay: backlight service unavailable identifier=%u; framebuffer not started\n", backlightIdentifier);
        return false;
    }
    backlightClaimed = backlightRequest(DisplayBacklight::Claim) == kIOReturnSuccess;
    if (!backlightClaimed)
        IOLog("SonyNativeDisplay: backlight claim failed identifier=%u; framebuffer not started\n", backlightIdentifier);
    return backlightClaimed;
}
IOReturn SonyNativeDisplay::backlightRequest(DisplayBacklight::Operation operation, uint32_t value) {
    if (!backlight) return kIOReturnUnsupported;
    DisplayBacklight::Request request;
    request.operation = operation; request.identifier = backlightIdentifier; request.value = value;
    auto result = backlight->callPlatformFunction(DisplayBacklight::Function, true, &request, this, nullptr, nullptr);
    if (operation != DisplayBacklight::Release) {
        setProperty("BacklightStateValid", result == kIOReturnSuccess && request.valid);
        setProperty("BacklightLastError", uint32_t(result), 32);
        if (result == kIOReturnSuccess) {
            setProperty("DisplayBrightness", request.brightness, 32);
            setProperty("DisplayAppliedBrightness", request.appliedBrightness, 32);
            setProperty("DisplayBacklightPower", bool(request.power));
        }
    }
    return result;
}

bool SonyNativeDisplay::start(IOService *provider) {
    // The native init() owns the framework work loop and command gate. Never
    // replace these with a second framebuffer queue or a private user client.
    swapValidationLogs = swapAcceptedLogs = surfaceValidationLogs = swapBeginLogs = powerStateLogs = 0;
    scanoutCaptureGeneration = 0;
    swapSampleHead=swapSampleCount=0;displayedSwapCount=failedSwapCount=0;
    int progress=0;PE_parse_boot_argn("sony_boot_progress",&progress,sizeof(progress));
    bootProgress.initialize(progress==1);bootProgressFrames=0;
    int capture = 0;
    PE_parse_boot_argn("display-scanout-capture", &capture, sizeof(capture));
    scanoutCaptureEnabled = capture == 1;
    int trace = 0;
    PE_parse_boot_argn("display-submit-trace", &trace, sizeof(trace));
    nativeTraceEnabled = scanoutCaptureEnabled && trace == 1;
    // Reject the wrong provider before claiming it or mapping Sony MMIO.
    if (!provider || !provider->metaCast("AppleARMIODevice")) {
        IOLog("SONY_NATIVE_DISPLAY_PROVIDER_REFUSED expected=AppleARMIODevice\n");
        return false;
    }
    opened = provider->open(this);
    if (!opened || !configure(provider)) {
        IOLog("SonyNativeDisplay: display resource initialization failed\n");
        releaseResources(); return false;
    }
    resourcesReady = true;
    nativeStarted = false;
    if (!super::start(provider)) {
        releaseResources(); return false;
    }
    nativeStarted = true;
    if (!defaultSurface) {
        stopFramework(provider);
        releaseResources(); return false;
    }
    registerService();
    IOLog("SonyNativeDisplay: iOS 18 IOMobileFramebufferLegacy, %ux%u @ %u Hz\n",
        mode.width, mode.height, mode.refreshHz);
    return true;
}

bool SonyNativeDisplay::start_hardware() {
    IOLog("SonyNativeDisplay: start_hardware ready=%u surface-root=%p\n", resourcesReady, nativeState<IOSurfaceRoot *>(SurfaceRoot));
    if (!resourcesReady) return false;
    nativeState<UInt32>(NativeWidth) = mode.width;
    nativeState<UInt32>(NativeHeight) = mode.height;
    nativeState<UInt32>(NativePixelFormat) = Display::BGRA;
    // The native initializer owns both cached swap transaction templates.
    // Run it before enabling our framebuffer: its later allocation branch
    // requires Apple's PurpleGfxMem region, while our surface uses ordinary
    // IOSurface memory. Publish readiness only after our setup succeeds.
    nativeState<UInt8>(DisplayReady) = 0;
    super::create_default_fb_surface();
    const size_t templateOffsets[] = {DefaultTransaction, EmptyTransaction};
    for (size_t offset : templateOffsets) {
        UInt32 changed = nativeState<UInt32>(offset + 0x14c);
        UInt32 ready = nativeState<UInt32>(offset + 0x150);
        if (changed != ~UInt32(0) || ready != ~UInt32(0)) {
            IOLog("SonyNativeDisplay: native swap template initialization failed offset=%lx changed=%x ready=%x\n",
                static_cast<unsigned long>(offset), changed, ready);
            return false;
        }
    }
    setProperty("IOMFBDefaultSwapTemplatesInitialized", true);
    if (scanoutCaptureEnabled)
        kprintf("SonyNativeDisplay: native swap templates initialized count=2 changed=ffffffff ready=ffffffff\n");
    nativeState<UInt8>(MainDisplay) = 1;
    create_default_fb_surface();
    if (!defaultSurface) { IOLog("SonyNativeDisplay: default IOSurface creation failed\n"); return false; }
    IOWorkLoop *loop=getWorkLoop();if(!loop)return false;frameworkLoop=loop;frameworkLoop->retain();
    gate=IOCommandGate::commandGate(this);timeout=IOTimerEventSource::timerEventSource(this,timeoutAction);
    sonyClock=IOTimerEventSource::timerEventSource(this,sonyPoll);
    if(!gate||!timeout||!sonyClock)return false;
    if(loop->addEventSource(gate)!=kIOReturnSuccess)return false;gateAdded=true;
    if(loop->addEventSource(timeout)!=kIOReturnSuccess)return false;timerAdded=true;
    if(loop->addEventSource(sonyClock)!=kIOReturnSuccess)return false;sonyClockAdded=true;
    nanoseconds_to_absolutetime(25000000ULL,&teFallbackTicks);
    { UInt32 syncSkip = 1; PE_parse_boot_argn("display-sync-skip", &syncSkip, sizeof(syncSkip)); displaySyncSkipEnabled = syncSkip != 0; }
    setProperty("DisplayCoherentSyncSkip", displaySyncSkipEnabled);
    {
        IODeviceMemory *tlmmMem = IODeviceMemory::withRange(SonyPanel::TlmmGpio10PhysBase, 0x1000);
        IOMemoryMap *tlmmMap = tlmmMem ? tlmmMem->map(kIOMapInhibitCache) : nullptr;
        if (tlmmMem) tlmmMem->release();
        volatile uint8_t *tlmmBase = tlmmMap ? reinterpret_cast<volatile uint8_t *>(tlmmMap->getVirtualAddress()) : nullptr;
        uint32_t gpioBefore = 0, gpioAfter = 0, gpioIn = 0, gpioInAfter = 0;
        uint32_t gpio10HighCount = 0, gpio10Edges = 0;
        bool gpioModified = false;
        if (tlmmBase) {
            auto rdGpio = [&](uint32_t off) {
                uint32_t v = *reinterpret_cast<volatile uint32_t *>(tlmmBase + off);
                __asm__ volatile("dmb oshld" ::: "memory");
                return v;
            };
            auto wrGpio = [&](uint32_t off, uint32_t v) {
                __asm__ volatile("dsb sy" ::: "memory");
                *reinterpret_cast<volatile uint32_t *>(tlmmBase + off) = v;
                __asm__ volatile("dsb sy" ::: "memory");
            };
            gpioBefore = rdGpio(0x0);
            gpioIn = rdGpio(0x4);
            if (gpioBefore != SonyPanel::TlmmGpio10MdpVsyncCfg && (gpioBefore & 0x3cu) <= 0x4u) {
                wrGpio(0x0, (gpioBefore & ~0x3ffu) | SonyPanel::TlmmGpio10MdpVsyncCfg);
                gpioModified = true;
            }
            uint32_t prevBit = rdGpio(0x4) & 1u;
            for (unsigned s = 0; s < 400; ++s) {
                sonyIO.delay(50);
                const uint32_t curBit = rdGpio(0x4) & 1u;
                if (curBit) ++gpio10HighCount;
                if (curBit && !prevBit) ++gpio10Edges;
                prevBit = curBit;
            }
        }
        auto panelPtr = sonyPanelMap ? reinterpret_cast<uint8_t *>(sonyPanelMap->getVirtualAddress()) : nullptr;
        auto hwTeNowUs = []() -> uint64_t {
            uint64_t ns = 0;
            absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
            return ns / 1000ULL;
        };
        auto hwTeVerifyXfer = [&]() -> bool {
            return panelPtr && sonyBgrStaging &&
                SonyPanel::kickStaged(sonyIO, sonyAsyncTransfer, panelPtr, sonyBgrStaging, true) &&
                SonyPanel::drainInFlight(sonyIO, sonyAsyncTransfer);
        };
        const auto hwTeRes = SonyPanel::enableHardwareTE(sonyIO, hwTeNowUs, hwTeVerifyXfer);
        if (tlmmBase) {
            if (!hwTeRes.active && gpioModified) {
                __asm__ volatile("dsb sy" ::: "memory");
                *reinterpret_cast<volatile uint32_t *>(tlmmBase + 0x0) = gpioBefore;
                __asm__ volatile("dsb sy" ::: "memory");
            }
            gpioAfter = *reinterpret_cast<volatile uint32_t *>(tlmmBase + 0x0);
            __asm__ volatile("dmb oshld" ::: "memory");
            gpioInAfter = *reinterpret_cast<volatile uint32_t *>(tlmmBase + 0x4);
            __asm__ volatile("dmb oshld" ::: "memory");
        }
        if (tlmmMap) tlmmMap->release();
        hwTeActive = hwTeRes.active;
        hwTeProbeResult = hwTeRes;
        hwTeGpio10Orig = gpioBefore;
        hwTeGpio10Modified = hwTeRes.active && gpioModified;
        setProperty("SonyNativeDisplayTiming", hwTeActive ? "dual-PP-hw-TE-60Hz" : "dual-TE-internal-fallback");
        setProperty("DisplayHardwareTEActive", hwTeActive);
        setProperty("DisplayHardwareTEPeriodUs", hwTeRes.periodUs, 32);
        IOLog("SONY_DISPLAY_HW_TE active=%u reason=%u period_us=%u gpio10=%x->%x hi=%u edges=%u vsync_sel=%x->%x raw_te=%x pp0=%x,%x pp1=%x,%x rdptr=%x,%x->%x,%x\n",
            hwTeRes.active ? 1u : 0u, hwTeRes.reasonCode, hwTeRes.periodUs,
            gpioBefore, gpioAfter, gpio10HighCount, gpio10Edges,
            hwTeRes.origVsyncSel, hwTeRes.afterVsyncSel, hwTeRes.rawTeSeen,
            hwTeRes.afterEn0, hwTeRes.afterCfg0, hwTeRes.afterEn1, hwTeRes.afterCfg1,
            hwTeRes.origRdPtr0, hwTeRes.origRdPtr1, hwTeRes.afterRdPtr0, hwTeRes.afterRdPtr1);
        IOLog("SONY_DISPLAY_HW_TE_CFG h=%x,%x init=%x,%x pos=%x,%x wr=%x,%x th=%x->%x wrp=%x->%x cnt0=%x xfer_us=%u fb3840=%u\n",
            hwTeRes.afterHeight0, hwTeRes.afterHeight1, hwTeRes.afterInitVal0, hwTeRes.afterInitVal1,
            hwTeRes.afterStartPos0, hwTeRes.afterStartPos1, hwTeRes.afterWrCount0, hwTeRes.afterWrCount1,
            hwTeRes.origThresh0, hwTeRes.afterThresh0, hwTeRes.origWrPtr0, hwTeRes.afterWrPtr0,
            hwTeRes.intCountAfterTe0, hwTeRes.verifyTransferUs, hwTeRes.android3840FailReason);
        (void)gpioIn;(void)gpioInAfter;
    }
    configureVblPhaseTimings();
    if(!publishDisplayProperties())return false;
    sonyIO.write(0x1018,SonyPanel::TE);irqEnabled=true;displayVisible=true;
    nativeState<UInt8>(NativePMInitialized)=1;PMinit();pmStarted=true;
    static IOPMPowerState states[2]={{1,0,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0},{1,kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}};
    getProvider()->joinPMtree(this);if(registerPowerDriver(this,states,2)!=kIOReturnSuccess)return false;
    registerDisplayControlNode();
    nativeState<UInt8>(DisplayReady)=1;sonyClock->setTimeoutMS(1);changePowerStateTo(1);return true;
}

static bool number(OSDictionary *d, const char *key, UInt64 value, unsigned bits = 64) {
    OSNumber *n = OSNumber::withNumber(value, bits);
    bool ok = n && d->setObject(key, n);
    OSSafeReleaseNULL(n); return ok;
}
IOReturn SonyNativeDisplay::setPowerState(unsigned long state, IOService *device) {
    if (state > 1) return device ? kIOPMNoSuchState : kIOReturnBadArgument;
    IOReturn result = super::setPowerState(state, device);
    // IOPM interprets positive values as acknowledgement delays, not IOReturn
    // errors. Complete that callback on failure and preserve the actual error
    // and unchanged native current fields. Direct display callers get errors.
    if (device && (uint32_t(result) & 0xf0000000u) == 0xe0000000u) {
        setProperty("DisplayPowerTransitionError", uint32_t(result), 32);
        IOLog("SonyNativeDisplay: IOPM transition failed (%x); hardware current state retained\n", result);
        return kIOPMAckImplied;
    }
    return result;
}
void SonyNativeDisplay::setDisplayVisible(bool enable) {
    // This PM profile only blanks WLED. TE and transfer completion remain
    // live in both states; single-transfer mode separately ends DMA reads.
    // A dark panel is not a DMA-stop proof, and does not cancel an in-flight
    // source latch, its native completion, or the producer's surface lease.
    displayVisible = enable;
    setProperty("DisplayVisible", enable);
    if (sonyIO.mdp) SonyPanel::drainInFlight(sonyIO, sonyAsyncTransfer);
    sonyPanelReadback(enable ? "power-on" : "power-off", sonyFrames);
}
IOReturn SonyNativeDisplay::do_power_state_change_gated() {
    if(!resourcesReady||!sonyPanelMap||!scanoutMap||!sonyBgrStaging)return kIOReturnNotReady;
    UInt32 controller=nativeState<UInt32>(RequestedControllerPower),display=nativeState<UInt32>(RequestedDisplayPower);
    const UInt8 ignored=nativeState<UInt8>(0x18a9);
    // The framework gate serializes this counter with power application.
    // Log request provenance without changing the requested native policy.
    if(sonyPowerTraceLogs<32) {
        ++sonyPowerTraceLogs;
        IOLog("SONY_DISPLAY_POWER_REQUEST ticks=%llu caller=%p task=%p requested=%u,%u current=%u,%u visible=%u ignore=%u\n",
            mach_continuous_time(),__builtin_return_address(0),current_task(),controller,display,
            nativeState<UInt32>(CurrentControllerPower),nativeState<UInt32>(CurrentDisplayPower),displayVisible,ignored);
    }
    if(ignored==1)return kIOReturnSuccess;
    if(controller>1||display>1)return kIOReturnUnsupported;
    const bool on=controller&&display;
    if(on!=displayVisible){
      if(directAsyncPending) pollDirectAsyncSwap(true);
      bool ok=sonyPresent(on);
      if(!ok)return kIOReturnIOError;
      displayVisible=on;setProperty("DisplayVisible",on);
      SonyPanel::drainInFlight(sonyIO,sonyAsyncTransfer);
      sonyPanelReadback(on ? "power-on-applied" : "power-off-applied", sonyFrames);
    }
    // Controller usability and visible display state are distinct native
    // fields. A requested display cannot be usable with its controller off.
    // Current fields may initially be sentinels; validate requests only.
    const UInt32 effectiveDisplay=on ? 1u : 0u;
    if(nativeState<UInt32>(CurrentControllerPower)!=controller ||
       nativeState<UInt32>(CurrentDisplayPower)!=effectiveDisplay) {
      nativeState<UInt32>(CurrentControllerPower)=controller;
      nativeState<UInt32>(CurrentDisplayPower)=effectiveDisplay;
      nativeNotifyPowerState(controller,effectiveDisplay);
    }
    setProperty("DisplayPowerTransitionError",0ULL,32);
    setProperty("SonyPowerPolicy","software-blank-retained-backlight");
    // The original notifier can reenter policy. Resume pending work only if
    // the latest request still asks for the controller and display on.
    if(nativeState<UInt32>(RequestedControllerPower)==1 &&
       nativeState<UInt32>(RequestedDisplayPower)==1 &&
       !swapPending && nativeState<void *>(PendingRequest))swap_begin_gated();
    return kIOReturnSuccess;
}
bool SonyNativeDisplay::retainedRasterValid() const {
    return sonyIO.mdp && resourcesReady && SonyPanel::retained(const_cast<SonyIO &>(sonyIO));
}
IOReturn SonyNativeDisplay::brightnessAction(OSObject *owner, void *value, void *, void *, void *) {
    auto *self = static_cast<SonyNativeDisplay *>(owner);
    if (!self->resourcesReady || !self->backlightClaimed) return kIOReturnNotReady;
    return self->backlightRequest(DisplayBacklight::SetBrightness, uint32_t(reinterpret_cast<uintptr_t>(value)));
}
IOReturn SonyNativeDisplay::setProperties(OSObject *object) {
    auto properties = OSDynamicCast(OSDictionary, object);
    if(properties && properties->getObject("DisplayTimeline")) {
        if(!timeline)return kIOReturnUnsupported;
        if(properties->getCount()!=1 || properties->getObject("DisplayTimeline")!=kOSBooleanTrue)return kIOReturnBadArgument;
        if(IOUserClient::clientHasPrivilege(current_task(),kIOClientPrivilegeAdministrator)!=kIOReturnSuccess)return kIOReturnNotPrivileged;
        return gate && gateAdded?gate->runAction(timelineAction):kIOReturnNotReady;
    }
    if(properties && properties->getObject("DisplayLeaseHistory")) {
        if(!scanoutCaptureEnabled)return kIOReturnUnsupported;
        if(properties->getCount()!=1 || properties->getObject("DisplayLeaseHistory")!=kOSBooleanTrue)return kIOReturnBadArgument;
        if(IOUserClient::clientHasPrivilege(current_task(),kIOClientPrivilegeAdministrator)!=kIOReturnSuccess)return kIOReturnNotPrivileged;
        return gate && gateAdded?gate->runAction(leaseHistoryAction):kIOReturnNotReady;
    }
    if(properties && properties->getObject("DisplayFrameStatistics")) {
        if(properties->getCount()!=1 || properties->getObject("DisplayFrameStatistics")!=kOSBooleanTrue)return kIOReturnBadArgument;
        if(IOUserClient::clientHasPrivilege(current_task(),kIOClientPrivilegeAdministrator)!=kIOReturnSuccess)return kIOReturnNotPrivileged;
        return gate && gateAdded?gate->runAction(swapStatisticsAction):kIOReturnNotReady;
    }
    if (properties && properties->getObject("DisplayBrightness")) {
        auto *value = OSDynamicCast(OSNumber, properties->getObject("DisplayBrightness"));
        if (properties->getCount() != 1 || !value || value->unsigned64BitValue() > 4095) return kIOReturnBadArgument;
        if (!backlight) return kIOReturnUnsupported;
        if (IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
            return kIOReturnNotPrivileged;
        return gate && gateAdded ? gate->runAction(brightnessAction,
            reinterpret_cast<void *>(uintptr_t(value->unsigned32BitValue()))) : kIOReturnNotReady;
    }
    if (!properties || !properties->getObject("DisplayScanoutCapture")) return super::setProperties(object);
    if (!scanoutCaptureEnabled) return kIOReturnUnsupported;
    if (properties->getCount() != 1 || properties->getObject("DisplayScanoutCapture") != kOSBooleanTrue)
        return kIOReturnBadArgument;
    if (IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
        return kIOReturnNotPrivileged;
    if (!gate || !gateAdded) return kIOReturnNotReady;
    return gate->runAction(captureScanoutAction);
}
IOReturn SonyNativeDisplay::captureScanoutAction(OSObject *owner, void *, void *, void *, void *) {
    return static_cast<SonyNativeDisplay *>(owner)->captureScanoutGated();
}
IOReturn SonyNativeDisplay::swapStatisticsAction(OSObject *owner,void *,void *,void *,void *) {
    auto *self=static_cast<SonyNativeDisplay *>(owner);
    Display::SwapStatisticsHeader h;h.count=self->swapSampleCount;h.displayed=self->displayedSwapCount;h.failed=self->failedSwapCount;
    h.nowTicks=mach_continuous_time();absolutetime_to_nanoseconds(h.timebaseSpanTicks,&h.timebaseSpanNanoseconds);
    auto *data=OSData::withCapacity(sizeof(h)+h.count*sizeof(Display::SwapSample));
    if(!data)return kIOReturnNoMemory;
    bool ok=data->appendBytes(&h,sizeof(h));
    for(uint32_t i=0;ok && i<h.count;++i) {
        const auto &sample=self->swapSamples[(self->swapSampleHead+i)%Display::SwapSampleCapacity];
        ok=data->appendBytes(&sample,sizeof(sample));
    }
    if(ok)ok=self->setProperty("DisplayFrameStatistics",data);
    data->release();
    if(ok) {
        auto snapshot=self->preparation;snapshot.nowTicks=h.nowTicks;snapshot.displayed=h.displayed;snapshot.hardwareVBL=self->frames;
        auto *prepared=OSData::withBytes(&snapshot,sizeof(snapshot));
        if(prepared){self->setProperty("DisplayPrepareStatistics",prepared);prepared->release();}
        Display::MappingCacheStatistics cache;cache.nowTicks=h.nowTicks;cache.displayed=h.displayed;
        cache.hits=self->directReady?self->mappingCacheHits:self->surfaceMapCache.hits();
        cache.misses=self->directReady?self->mappingCacheMisses:self->surfaceMapCache.misses();
        cache.evicted=self->directReady?self->mappingCacheEvictions:self->surfaceMapCache.evictions();
        cache.cached=self->directReady?self->idleMappings.count():self->surfaceMapCache.activeCount();
        self->setProperty("DisplayMappingCacheStatistics",&cache,sizeof(cache));
    }
    return ok?kIOReturnSuccess:kIOReturnNoMemory;
}
void SonyNativeDisplay::recordTimeline(Display::TimelineKind,uint32_t,void *,uint64_t) {}
bool SonyNativeDisplay::interruptFilter(OSObject *,IOFilterInterruptEventSource *) {return false;}
IOReturn SonyNativeDisplay::timelineAction(OSObject *,void *,void *,void *,void *) {
    return kIOReturnUnsupported; // Mi6's register snapshot is not Sony's ABI.
}
void SonyNativeDisplay::recordLease(Display::LeasePhase phase,void *request) {
    if(!scanoutCaptureEnabled || leaseFrozenAt)return;
    // Called on the native display work loop. Its request/displayed references
    // protect the surfaces; copy fence identities without acquiring their locks.
    // No per-frame allocation, logging, or GPU/display state mutation.
    Display::LeaseSample s{};
    s.phase=uint32_t(phase);s.request=reinterpret_cast<uintptr_t>(request);
    s.active=reinterpret_cast<uintptr_t>(nativeState<void *>(ActiveRequest));
    s.queued=reinterpret_cast<uintptr_t>(nativeState<void *>(PendingRequest));
    s.front=frontSurface?frontSurface->surface()->nativeID():0;
    s.staged=stagedSurface?stagedSurface->surface()->nativeID():0;
    s.lastCompleted=nativeState<UInt32>(LastCompletedSwap);s.lastDisplayed=nativeState<UInt32>(LastDisplayedSwap);
    s.flags=uint32_t(displayVisible)|(frontSurface?2u:0u)|(swapPending?4u:0u)|(pipelineFaulted?8u:0u)|(directQuarantined?16u:0u);
    auto bytes=static_cast<const UInt8 *>(request);
    if(bytes) {
        memcpy(&s.token,bytes+0x314,4);memcpy(&s.intent,bytes+RequestIntent,4);
        memcpy(&s.changed,bytes+ChangedLayers,4);memcpy(&s.ready,bytes+ReadyLayers,4);
        memcpy(&s.state,bytes+0x34c,4);s.cancelled=bytes[0x54a];
    }
    for(unsigned layer=0;layer<4;++layer) {
        IOSurface *surface=nullptr;
        if(bytes) {
            memcpy(&surface,bytes+SurfaceArray+8*layer,sizeof(surface));s.surfaces[layer]=surface?surface->nativeID():0;
            // Effective pointers are inherited, not owned by this request.
            // A cancelled request may retain stale identities until pruning;
            // never dereference them. Prepare precedes native inheritance.
            if(phase!=Display::LeasePhase::Prepare) {
                memcpy(&s.effective[layer],bytes+EffectiveSurfaces+8*layer,8);
            }
            memcpy(&s.fences[layer],bytes+2600+8*layer,8);
        }
        surface=nativeState<IOSurface *>(5096+8*layer);s.displayed[layer]=surface?surface->nativeID():0;
        s.displayedFences[layer]=reinterpret_cast<uintptr_t>(nativeState<void *>(5288+8*layer));
        s.displayedTokens[layer]=UInt32(nativeState<UInt64>(5456+8*layer));
    }
    // Preserve the first sustained access wait before GPU timeout cleanup can
    // allow cached frames to replay and overwrite its ownership history. This
    // freezes diagnostics only; native readiness, deadlines and queues proceed.
    if(phase==Display::LeasePhase::Pending) {
        if(request && !s.active && !s.cancelled && s.changed!=s.ready) {
            const auto now=mach_absolute_time();
            if(leaseWaitRequest!=s.request || leaseWaitToken!=s.token || !leaseWaitStarted) {
                leaseWaitRequest=s.request;leaseWaitToken=s.token;leaseWaitStarted=now;
            } else {
                uint64_t ns=0;absolutetime_to_nanoseconds(now-leaseWaitStarted,&ns);
                if(ns>=1000000000ULL) {s.phase=uint32_t(Display::LeasePhase::Stalled);leaseFrozenAt=now;}
            }
        } else leaseWaitStarted=0;
    } else if(phase==Display::LeasePhase::Active) leaseWaitStarted=0;
    // An unchanged pending head can wait for seconds. Preserve the transition
    // history instead of replacing it with one identical sample per VBL.
    if(leaseSampleCount) {
        auto previous=leaseSamples[(leaseSampleHead+leaseSampleCount-1)%Display::LeaseHistoryCapacity];
        previous.ticks=0;if(!memcmp(&previous,&s,sizeof(s)))return;
    }
    s.ticks=mach_absolute_time();
    leaseSamples[(leaseSampleHead+leaseSampleCount)%Display::LeaseHistoryCapacity]=s;
    if(leaseSampleCount<Display::LeaseHistoryCapacity)++leaseSampleCount;
    else leaseSampleHead=(leaseSampleHead+1)%Display::LeaseHistoryCapacity;
    ++leaseSampleTotal;
}
IOReturn SonyNativeDisplay::leaseHistoryAction(OSObject *owner,void *,void *,void *,void *) {
    auto *self=static_cast<SonyNativeDisplay *>(owner);
    self->recordLease(Display::LeasePhase::Query,self->nativeState<void *>(PendingRequest));
    Display::LeaseHistoryHeader h;h.count=self->leaseSampleCount;h.total=self->leaseSampleTotal;
    h.owner=reinterpret_cast<uintptr_t>(self);
    h.frozenAtTicks=self->leaseFrozenAt;
    h.nowTicks=mach_absolute_time();absolutetime_to_nanoseconds(h.timebaseSpanTicks,&h.timebaseSpanNanoseconds);
    auto *data=OSData::withCapacity(sizeof(h)+h.count*sizeof(Display::LeaseSample));
    if(!data)return kIOReturnNoMemory;
    bool ok=data->appendBytes(&h,sizeof(h));
    for(uint32_t i=0;ok && i<h.count;++i)
        ok=data->appendBytes(&self->leaseSamples[(self->leaseSampleHead+i)%Display::LeaseHistoryCapacity],sizeof(Display::LeaseSample));
    if(ok)ok=self->setProperty("DisplayLeaseHistory",data);
    data->release();return ok?kIOReturnSuccess:kIOReturnNoMemory;
}
IOReturn SonyNativeDisplay::captureScanoutGated() {
    return kIOReturnUnsupported; // Sony BGR dual-PP capture needs its own schema.
}
void SonyNativeDisplay::create_default_fb_surface() {
    if (defaultSurface || !resourcesReady) return;
    IOSurfaceRoot *root = nativeState<IOSurfaceRoot *>(SurfaceRoot);
    if (!root) return;
    OSDictionary *properties = OSDictionary::withCapacity(8);
    if (!properties) return;
    UInt32 stride = (mode.width * 4 + 63) & ~63u;
    bool ok = number(properties, "IOSurfaceWidth", mode.width) &&
        number(properties, "IOSurfaceHeight", mode.height) &&
        number(properties, "IOSurfaceBytesPerElement", 4) &&
        number(properties, "IOSurfaceBytesPerRow", stride) &&
        number(properties, "IOSurfaceAllocSize", UInt64(stride) * mode.height) &&
        number(properties, "IOSurfacePixelFormat", Display::BGRA, 32);
    if (ok) defaultSurface = root->createSurface(nullptr, properties);
    properties->release();
    if (!defaultSurface) { IOLog("SonyNativeDisplay: native createSurface returned null\n"); return; }
    if (!validateSurface(defaultSurface)) {
        IOMemoryDescriptor *memory = defaultSurface->nativeMemoryDescriptor();
        IOLog("SonyNativeDisplay: default surface invalid width=%llu height=%llu row=%llu format=%x alloc=%llu memory=%p length=%llu tiled=%u tile-format=%u\n",
            defaultSurface->nativeWidth(), defaultSurface->nativeHeight(), defaultSurface->nativeRowBytes(),
            defaultSurface->nativePixelFormat(), defaultSurface->nativeAllocationSize(), memory,
            memory ? memory->getLength() : 0, defaultSurface->nativeTiled(), defaultSurface->nativeTileFormat());
        OSSafeReleaseNULL(defaultSurface); return;
    }
    defaultSurface->retain(); // The native default-surface field owns a reference.
    nativeState<IOSurface *>(DefaultSurface) = defaultSurface;
    // The fixed canvas is already allocated here, so the parent's lazy
    // default_fb_surface_gated allocation branch will not populate its cached
    // transaction. Use the audited native submit layout: surface IDs at +0x9c,
    // packed source rectangles at +0xac and destination rectangles at +0x10c.
    // Native swap_submit resolves this ID to DefaultSurface and owns its refs.
    UInt32 identifier = defaultSurface->nativeID();
    int32_t rectangle[] = {0, 0, int32_t(mode.width), int32_t(mode.height)};
    auto transaction = reinterpret_cast<UInt8 *>(this) + DefaultTransaction;
    memcpy(transaction + 0x9c, &identifier, sizeof(identifier));
    memcpy(transaction + 0xac, rectangle, sizeof(rectangle));
    memcpy(transaction + 0x10c, rectangle, sizeof(rectangle));
}
UInt32 SonyNativeDisplay::default_fb_surface_gated(UInt32 width, UInt32 height) {
    if (!defaultSurface || (width && width != mode.width) || (height && height != mode.height)) return 0;
    return defaultSurface->nativeID();
}
IOReturn SonyNativeDisplay::deallocate_default_fb_surface_gated() {
    // The single fixed canvas remains allocated for the lifetime of this
    // resident display. Never let the native resize path remove its backing.
    return kIOReturnSuccess;
}
bool SonyNativeDisplay::validateSurface(IOSurface *surface) const {
    if (!surface || surface->nativeProtection() || surface->nativeBaseOffset() ||
            surface->nativePlaneCount() > 1 || surface->nativeBytesPerElement() != 4 ||
            surface->nativeElementWidth() != 1 || surface->nativeElementHeight() != 1) return false;
    IOMemoryDescriptor *memory = surface->nativeMemoryDescriptor();
    if (!memory) return false;
    Display::Surface description{surface->nativeWidth(), surface->nativeHeight(),
        surface->nativeRowBytes(), surface->nativeAllocationSize(), memory->getLength(), surface->nativePixelFormat(),
        surface->nativeTiled(), surface->nativeTileFormat()};
    return description.valid(mode);
}
bool SonyNativeDisplay::copySurface(IOSurface *surface, uint64_t offset) {
    if (!validateSurface(surface) || !scanoutMap || !sonyBgrStaging || !sonyFallbackRow) return false;
    if (offset > mode.framebufferSize || uint64_t(mode.rowBytes) * mode.height > mode.framebufferSize - offset) return false;
    IOMemoryDescriptor *memory = surface->nativeMemoryDescriptor();
    const UInt32 logLimit = nativeTraceEnabled ? 16 : 4;
    const UInt64 copyBegin = nativeTraceEnabled ? mach_absolute_time() : 0;
    const uint64_t stride = surface->nativeRowBytes();
    const uint64_t sourceBytes = (uint64_t(mode.height) - 1) * stride + uint64_t(mode.width) * 4;
    if (mode.width * 4 > 4352) return false;

    SonyKernelSurfaceOps ops{};
    int mapStatus = 0;
    const uint8_t *source = surfaceMapCache.acquire(
        surface, memory, surface->nativeID(), stride, sourceBytes, ops, &mapStatus);
    const UInt64 mappedAt = copyBegin ? mach_absolute_time() : 0;

    bool copied = false;
    if (source) {
        copied = SonyConvertBgrEx(
            sonyBgrStaging, SonyPanel::Bytes, SonyPanel::Stride,
            source, sourceBytes, stride, mode.width, mode.height, &sonyStagingNonBlack) == 0;
    } else if (mapStatus == -3) {
        // Fallback for descriptors that cannot provide a persistent kernel mapping.
        IOReturn prepared = memory->prepare(kIODirectionOut);
        if (prepared != kIOReturnSuccess) {
            if (takeDiagnostic(copyLogs, logLimit)) DISPLAY_NATIVE_LOG("SonyNativeDisplay: source preparation failed result=%x\n", prepared);
            return false;
        }
        IOReturn synchronized = memory->performOperation(kIOMemoryIncoherentIOFlush, 0, sourceBytes);
        if (synchronized == kIOReturnSuccess) {
            copied = true;
            bool anyNb = false;
            for (unsigned y = 0; y < mode.height; ++y) {
                IOByteCount count = memory->readBytes(UInt64(y) * stride, sonyFallbackRow, mode.width * 4);
                bool rowNb = false;
                if (count != mode.width * 4 ||
                    SonyConvertBgrEx(sonyBgrStaging + UInt64(y) * SonyPanel::Stride,
                        mode.width * 3, SonyPanel::Stride, sonyFallbackRow, mode.width * 4,
                        mode.width * 4, mode.width, 1, &rowNb) != 0) {
                    if (takeDiagnostic(copyLogs, logLimit)) DISPLAY_NATIVE_LOG("SonyNativeDisplay: source read failed row=%u bytes=%llu expected=%u\n", y, UInt64(count), mode.width * 4);
                    copied = false;
                    break;
                }
                anyNb = anyNb || rowNb;
            }
            if (copied) sonyStagingNonBlack = anyNb;
        } else {
            if (takeDiagnostic(copyLogs, logLimit)) DISPLAY_NATIVE_LOG("SonyNativeDisplay: source synchronization failed result=%x\n", synchronized);
        }
        memory->complete(kIODirectionOut);
    } else {
        if (takeDiagnostic(copyLogs, logLimit)) DISPLAY_NATIVE_LOG("SonyNativeDisplay: source cache acquire failed status=%d\n", mapStatus);
        return false;
    }

    __asm__ volatile("dsb oshst" ::: "memory");
    const UInt64 completeAt = copyBegin ? mach_absolute_time() : 0;
    if (takeDiagnostic(copyLogs, logLimit)) {
        DISPLAY_NATIVE_LOG("SonyNativeDisplay: source copy completed=%u offset=%llu surface=%u row=%llu copy-ticks=%llu read=%s\n",
            copied, offset, surface->nativeID(), stride, copyBegin ? mach_absolute_time() - copyBegin : 0,
            source ? "persistent-map" : "descriptor");
        if (nativeTraceEnabled) {
            uint64_t mapSpan = mappedAt - copyBegin, convSpan = completeAt - mappedAt, totalSpan = completeAt - copyBegin;
            absolutetime_to_nanoseconds(mapSpan, &mapSpan);
            absolutetime_to_nanoseconds(convSpan, &convSpan);
            absolutetime_to_nanoseconds(totalSpan, &totalSpan);
            IOLog("SONY_SCANOUT_STAGE_TIMING frame=%llu surface=%u map=%u va_sync=%u acquire_ns=%llu sync_ns=%llu convert_ns=%llu\n",
                sonyFrames + 1, surface->nativeID(), source != nullptr, 0u,
                mapSpan, 0ULL, convSpan);
            IOLog("SONY_NATIVE_COPY_COST surface=%u prepare_ns=0 sync_ns=%llu map_ns=0\n",
                surface->nativeID(), mapSpan);
            IOLog("SONY_NATIVE_COPY_COST surface=%u read_ns=%llu release_ns=0 total_ns=%llu\n",
                surface->nativeID(), convSpan, totalSpan);
        }
        if (nativeTraceEnabled && copied) {
            const unsigned sampleRows[] = {0, mode.height / 4, mode.height / 2, 3 * mode.height / 4, mode.height - 1};
            for (unsigned y : sampleRows) {
                const auto row = sonyBgrStaging + UInt64(y) * SonyPanel::Stride;
                const unsigned xs[] = {0, mode.width / 2, mode.width - 1};
                UInt32 pixels[3]{};
                for (unsigned i = 0; i < 3; ++i) {
                    const uint8_t *px = row + xs[i] * 3;
                    pixels[i] = UInt32(px[0]) | (UInt32(px[1]) << 8) | (UInt32(px[2]) << 16) | 0xff000000u;
                }
                kprintf("SonyNativeDisplay: source pixels surface=%u y=%u bgra=%x,%x,%x\n",
                    surface->nativeID(), y, pixels[0], pixels[1], pixels[2]);
            }
        }
    }
    return copied;
}
SonyNativeDisplaySurface *SonyNativeDisplay::prepareScanoutSurface(IOSurface *surface,bool ahead) {
    if (!directReady || directQuarantined || !surface) return nullptr;
    const auto begin=mach_absolute_time();
    if(!ahead)++preparation.lateCalls;
    auto finished=[&](SonyNativeDisplaySurface *result) {
        const auto elapsed=mach_absolute_time()-begin;
        if(ahead)preparation.prepareTicks+=elapsed;else preparation.lateTicks+=elapsed;
        return result;
    };
    SonyNativeDisplaySurface *mapping = nullptr;
    // A prefetched replacement must not alias the old front's ownership.
    // Idle entries already ended their command read, but keep their original
    // descriptor/DMA preparation wired. The new request still owns its ready
    // native read fence and performs fresh coherence before hardware exposure.
    if (!ahead && frontSurface && frontSurface->surface() == surface) {
        mapping = frontSurface; mapping->retain();
        bool skipped = false;
        if (mapping->synchronize(displaySyncSkipEnabled, &skipped)) {
            if (skipped) ++displaySyncSkips; else ++displaySyncRuns;
            return finished(mapping);
        }
    } else if(commandSingleTransfer && (mapping=idleMappings.take(surface))) {
        ++mappingCacheHits;
        bool skipped = false;
        if (mapping->synchronize(displaySyncSkipEnabled, &skipped)) {
            if (skipped) ++displaySyncSkips; else ++displaySyncRuns;
            return finished(mapping);
        }
    } else {
        ++mappingCacheMisses;
        mapping = new SonyNativeDisplaySurface;
        if (mapping && mapping->initWithSurface(surface, displayMapper, mode)) {
            ++displaySyncRuns;
            return finished(mapping);
        }
    }
    auto error = mapping ? mapping->error() : kIOReturnNoMemory;
    // A failed DMA preparation can retain an uncertain mapping. Disable
    // further attempts so a fallback stream cannot accumulate pinned graphs.
    directReady = false;
    setProperty("DisplayDirectScanoutMapperAvailable", false);
    setProperty("DisplayDirectScanoutLastError", UInt32(error), 32);
    IOLog("SonyNativeDisplay: direct scanout preparation failed (%x); using reserved staging\n", error);
    OSSafeReleaseNULL(mapping); return finished(nullptr);
}
bool SonyNativeDisplay::preparationKey(void *request,Display::PreparedSwapKey &key,IOFence *&read) const {
    if(!request)return false;
    const auto *bytes=static_cast<const UInt8 *>(request);
    UInt32 changed=0,ready=0,intent=0,token=0;
    memcpy(&changed,bytes+ChangedLayers,4);memcpy(&ready,bytes+ReadyLayers,4);
    memcpy(&intent,bytes+RequestIntent,4);memcpy(&token,bytes+0x314,4);
    // Restrict ahead preparation to the ordinary complete layer0 update.
    // Control/inherited/black transactions keep the original preparation.
    if(intent || changed!=1 || ready!=1 || bytes[0x54a])return false;
    IOSurface *surface=nullptr;memcpy(&surface,bytes+EffectiveSurfaces,sizeof(surface));
    for(unsigned layer=1;layer<4;++layer) {
        IOSurface *other=nullptr;memcpy(&other,bytes+EffectiveSurfaces+layer*sizeof(other),sizeof(other));
        if(other)return false;
    }
    if(!validateSurface(surface))return false;
    int32_t source[4],destination[4];
    memcpy(source,bytes+SourceRects,sizeof(source));memcpy(destination,bytes+DestinationRects,sizeof(destination));
    if(source[0] || source[1] || destination[0] || destination[1] ||
        source[2]!=int32_t(mode.width) || source[3]!=int32_t(mode.height) ||
        destination[2]!=int32_t(mode.width) || destination[3]!=int32_t(mode.height))return false;
    memcpy(&read,bytes+2600,sizeof(read));
    // ReadyLayers alone is not a persistent read lease. In particular, a
    // special immediate-completed access is unsuitable for this reuse path.
    if(!read || !read->nativeReady() || read->nativeCompleted() ||
        read->nativeAccessObservation(false).state!=GPU::Native::SurfaceAccessState::Ready)return false;
    key={reinterpret_cast<uintptr_t>(request),reinterpret_cast<uintptr_t>(surface),reinterpret_cast<uintptr_t>(read),token};
    return true;
}
bool SonyNativeDisplay::retirePreparedMapping(SonyNativeDisplaySurface *mapping) {
    if(mapping->retire()){mapping->release();return true;}
    // This map was never exposed. Failed cleanup still stops further maps;
    // retain its graph just as the existing active/front failure path does.
    directQuarantined=true;pipelineFaulted=true;directReady=false;
    setProperty("DisplayDirectScanoutQuarantined",true);
    setProperty("DisplayDirectScanoutMapperAvailable",false);
    setProperty("DisplayDirectScanoutLastError",UInt32(mapping->error()),32);
    if(!quarantinedSurface)quarantinedSurface=mapping;else mapping->release();
    return false;
}
bool SonyNativeDisplay::discardPreparedSwap() {
    if(!preparedSwap.empty())++preparation.discarded;
    preparedAt=0;
    return preparedSwap.discard([&](SonyNativeDisplaySurface *mapping){return retirePreparedMapping(mapping);});
}
void SonyNativeDisplay::preparePendingSwap() {
    if(preparingSwap || !commandSingleTransfer || !directReady || directQuarantined || pipelineFaulted)return;
    void *request=nativeState<void *>(PendingRequest);
    Display::PreparedSwapKey key{};IOFence *read=nullptr;
    if(!request || request==nativeState<void *>(ActiveRequest) || !preparationKey(request,key,read) ||
        (stagedSurface && reinterpret_cast<uintptr_t>(stagedSurface->surface())==key.surface) ||
        (frontSurface && reinterpret_cast<uintptr_t>(frontSurface->surface())==key.surface)) {
        discardPreparedSwap();return;
    }
    if(preparedSwap.matches(key,true,false))return;
    if(!discardPreparedSwap())return;
    preparingSwap=true;
    struct Reset {bool &busy;~Reset(){busy=false;}} reset{preparingSwap};
    ++preparation.attempts;
    auto *mapping=prepareScanoutSurface(reinterpret_cast<IOSurface *>(key.surface),true);
    if(!mapping)return;
    Display::PreparedSwapKey after{};IOFence *afterRead=nullptr;
    if(!directReady || directQuarantined || pipelineFaulted ||
        nativeState<void *>(PendingRequest)!=request || request==nativeState<void *>(ActiveRequest) ||
        !preparationKey(request,after,afterRead) || !(after==key) ||
        !preparedSwap.adopt(key,mapping,read)) {
        ++preparation.discarded;retirePreparedMapping(mapping);return;
    }
    preparedAt=mach_absolute_time();
}
void SonyNativeDisplay::finishScanout(bool displayed) {
    if (displayed) {
        auto *old = frontSurface;
        frontSurface = stagedSurface; stagedSurface = nullptr;
        if (frontSurface && commandSingleTransfer) frontSurface->transferCompleted();
        bool changedTransport = bool(old) != bool(frontSurface);
        // The completed transfer/latch has replaced the old fetch target.
        // Native swap completion may immediately admit another request.
        if(old && old!=frontSurface && commandSingleTransfer && !old->hardwareReading()) {
            // Physical reading ended at the previous PP_DONE. This retains
            // address translation, not a read access or permission to fetch.
            old=idleMappings.put(old);
            if(old)++mappingCacheEvictions;
        }
        if (old && old != frontSurface && !old->retire()) {
            // Do not accumulate one failed unmap per frame. Preserve this
            // single failed graph and the new front, and stop admissions.
            directQuarantined = true; pipelineFaulted = true; directReady = false;
            setProperty("DisplayDirectScanoutQuarantined", true);
            setProperty("DisplayDirectScanoutMapperAvailable", false);
            setProperty("DisplayDirectScanoutLastError", UInt32(old->error()), 32);
            quarantinedSurface = old; old = nullptr;
        }
        OSSafeReleaseNULL(old);
        if (!frontSurface) frontOffset = stagedOffset;
        else ++directFrames;
        stagedExposed = false;
        if (changedTransport) setProperty("DisplayDirectScanoutActive", frontSurface != nullptr);
        if (frontSurface && (directFrames == 1 || !(directFrames % 60)))
            setProperty("DisplayDirectScanoutFrames", directFrames, 64);
    } else if (stagedExposed && (frontSurface || stagedSurface)) {
        // Either old or new surface may still be fetched. Keep both until
        // reset; power-off/timeout is not proof of DMA retirement.
        directQuarantined = true; pipelineFaulted = true; directReady = false;
        setProperty("DisplayDirectScanoutQuarantined", true);
        setProperty("DisplayDirectScanoutMapperAvailable", false);
    } else {
        OSSafeReleaseNULL(stagedSurface);
        stagedExposed = false;
    }
}
bool SonyNativeDisplay::clearScanout(uint64_t offset) {
    if (!scanoutMap || !sonyBgrStaging || offset > mode.framebufferSize ||
            uint64_t(mode.rowBytes) * mode.height > mode.framebufferSize - offset) return false;
    memset(sonyBgrStaging, 0, SonyPanel::Bytes);
    sonyStagingNonBlack = false;
    __asm__ volatile("dsb oshst" ::: "memory");
    return true;
}

void SonyNativeDisplay::prepare_swap(void *request) {
    super::prepare_swap(request);
    recordLease(Display::LeasePhase::Prepare,request);
    recordTimeline(Display::TimelineKind::Prepare,0,request);
    if (!scanoutCaptureEnabled || !request) return;
    auto bytes = static_cast<const UInt8 *>(request);
    UInt32 sequence, kind, enabled, ready;
    int32_t source[4], destination[4];
    memcpy(&sequence, bytes + 0x314, sizeof(sequence));
    memcpy(&kind, bytes + RequestIntent, sizeof(kind));
    memcpy(&enabled, bytes + ChangedLayers, sizeof(enabled));
    memcpy(&ready, bytes + ReadyLayers, sizeof(ready));
    memcpy(source, bytes + SourceRects, sizeof(source));
    memcpy(destination, bytes + DestinationRects, sizeof(destination));
    bool physical = source[2] == int32_t(mode.width) && source[3] == int32_t(mode.height);
    if (!takeDiagnostic(physical ? preparePhysicalLogs : prepareOtherLogs)) return;
    DISPLAY_NATIVE_LOG("SonyNativeDisplay: prepare_swap id=%u kind=%u enabled=%x ready=%x keep=%u policy=%u cancelled=%u src=%d,%d,%d,%d dst=%d,%d,%d,%d\n",
        sequence, kind, enabled, ready, bytes[0x551], nativeState<UInt8>(0x18a7), bytes[0x54a],
        source[0], source[1], source[2], source[3], destination[0], destination[1], destination[2], destination[3]);
}
bool SonyNativeDisplay::verify_swap(void *request) {
    return validateSwap(request, false) == kIOReturnSuccess;
}
bool SonyNativeDisplay::verify_swap_gated(void *request) {
    return validateSwap(request, true) == kIOReturnSuccess;
}
IOReturn SonyNativeDisplay::validateSwap(void *request, bool gated) {
    if (directQuarantined) return kIOReturnNotReady;
    if (!resourcesReady || pipelineFaulted) return traceSwapVerification(request, kIOReturnNotReady, gated);
    if (!request) return traceSwapVerification(request, kIOReturnBadArgument, gated);
    auto b = static_cast<const uint8_t *>(request);
    UInt32 intent; memcpy(&intent, b + RequestIntent, sizeof(intent));
    UInt32 background; memcpy(&background, b + RequestBackground, sizeof(background));
    UInt32 mask; memcpy(&mask, b + ChangedLayers, sizeof(mask));
    UInt32 surfaces = 0;
    for (unsigned layer = 0; layer < 4; ++layer) {
        IOSurface *surface;
        memcpy(&surface, b + (gated ? EffectiveSurfaces : SurfaceArray) + layer * sizeof(surface), sizeof(surface));
        if (surface) surfaces |= 1u << layer;
    }
    auto content = Display::nativeSwapContent(intent, mask, surfaces, background);
    if (content == Display::SwapContent::Unsupported)
        return traceSwapVerification(request, kIOReturnUnsupported, gated);
    if (content == Display::SwapContent::Black)
        return traceSwapVerification(request, kIOReturnSuccess, gated);
    if (intent == 6) {
        IOSurface *surface;
        memcpy(&surface, b + (gated ? EffectiveSurfaces : SurfaceArray), sizeof(surface));
        if (!defaultSurface || surface != defaultSurface)
            return traceSwapVerification(request, kIOReturnUnsupported, gated);
    }
    // Native request rectangles are packed (unaligned at +0x11 and +0x51).
    int32_t source[4], dest[4];
    memcpy(source, b + SourceRects, sizeof(source));
    memcpy(dest, b + DestinationRects, sizeof(dest));
    if (source[0] || source[1] || dest[0] || dest[1] ||
        source[2] != int32_t(mode.width) || source[3] != int32_t(mode.height) ||
        dest[2] != int32_t(mode.width) || dest[3] != int32_t(mode.height)) return traceSwapVerification(request, kIOReturnUnsupported, gated);
    return traceSwapVerification(request, verify_swap_surfaces(request, gated), gated);
}
IOReturn SonyNativeDisplay::traceSwapVerification(void *request, IOReturn result, bool gated) {
    // Bound diagnostics independently of frame rate; keep native rejection
    // results and the submitted rectangles unchanged.
    if (!takeDiagnostic(result == kIOReturnSuccess ? swapAcceptedLogs : swapValidationLogs)) return result;
    UInt32 mask = 0, kind = 0, background = 0, ready = 0, surfaces = 0;
    int32_t source[4] = {}, dest[4] = {};
    if (request) {
        auto bytes = static_cast<const uint8_t *>(request);
        memcpy(&mask, bytes + ChangedLayers, sizeof(mask));
        memcpy(&kind, bytes + RequestIntent, sizeof(kind));
        memcpy(&background, bytes + RequestBackground, sizeof(background));
        memcpy(&ready, bytes + ReadyLayers, sizeof(ready));
        for (unsigned layer = 0; layer < 4; ++layer) {
            IOSurface *surface = nullptr;
            memcpy(&surface, bytes + (gated ? EffectiveSurfaces : SurfaceArray) + layer * sizeof(surface), sizeof(surface));
            if (surface) surfaces |= 1u << layer;
        }
        memcpy(source, bytes + SourceRects, sizeof(source));
        memcpy(dest, bytes + DestinationRects, sizeof(dest));
    }
    DISPLAY_NATIVE_LOG("SonyNativeDisplay: verify_swap stage=%u result=%x request=%p ready=%u fault=%u kind=%u changed=%x ready_layers=%x surfaces=%x background=%08x src=%d,%d,%d,%d dst=%d,%d,%d,%d\n",
        gated ? 352 : 304, result, request, resourcesReady, pipelineFaulted, kind, mask, ready, surfaces, background,
        source[0], source[1], source[2], source[3], dest[0], dest[1], dest[2], dest[3]);
    if (scanoutCaptureEnabled && request) {
        auto bytes = static_cast<const UInt8 *>(request);
        for (unsigned layer = 0; layer < 4; ++layer) {
            IOSurface *surface;
            memcpy(&surface, bytes + (gated ? EffectiveSurfaces : SurfaceArray) + layer * sizeof(surface), sizeof(surface));
            if (!surface && !(mask & (1u << layer))) continue;
            memcpy(source, bytes + SourceRects + layer * sizeof(source), sizeof(source));
            memcpy(dest, bytes + DestinationRects + layer * sizeof(dest), sizeof(dest));
            IOLog("SonyNativeDisplay: native layer=%u changed=%u surface-id=%u width=%llu height=%llu row=%llu format=%x protected=%llu tiled=%u src=%d,%d,%d,%d dst=%d,%d,%d,%d\n",
                layer, bool(mask & (1u << layer)), surface ? surface->nativeID() : 0,
                surface ? surface->nativeWidth() : 0, surface ? surface->nativeHeight() : 0,
                surface ? surface->nativeRowBytes() : 0, surface ? surface->nativePixelFormat() : 0,
                surface ? surface->nativeProtection() : 0, surface ? surface->nativeTiled() : false,
                source[0], source[1], source[2], source[3], dest[0], dest[1], dest[2], dest[3]);
        }
    }
    return result;
}
IOReturn SonyNativeDisplay::verify_swap_surfaces(void *request, bool gated) {
    if (!request) return kIOReturnBadArgument;
    auto surface = *reinterpret_cast<IOSurface **>(static_cast<uint8_t *>(request) + (gated ? EffectiveSurfaces : SurfaceArray));
    bool valid = validateSurface(surface);
    if (takeDiagnostic(surfaceValidationLogs)) {
        DISPLAY_NATIVE_LOG("SonyNativeDisplay: verify_swap_surfaces valid=%u surface=%p width=%llu height=%llu row=%llu format=%x tiled=%u tile-format=%u\n",
            valid, surface,
            surface ? surface->nativeWidth() : 0, surface ? surface->nativeHeight() : 0,
            surface ? surface->nativeRowBytes() : 0, surface ? surface->nativePixelFormat() : 0,
            surface ? surface->nativeTiled() : false, surface ? surface->nativeTileFormat() : 0);
    }
    return valid ? kIOReturnSuccess : kIOReturnUnsupported;
}
void SonyNativeDisplay::swap_begin_gated() {
    if (takeDiagnostic(swapBeginLogs))
        DISPLAY_NATIVE_LOG("SonyNativeDisplay: swap_begin ready=%u pending=%u active=%p queued=%p native17e4=%u native17e8=%u native17ec=%u\n",
            resourcesReady, swapPending, nativeState<void *>(ActiveRequest), nativeState<void *>(PendingRequest),
            nativeState<UInt32>(0x17e4), nativeState<UInt32>(0x17e8), nativeState<UInt32>(0x17ec));
    // Sony retains its backlight. A dark logical display consumes native
    // transactions, updates the shadow, and transfers only black pixels.
    if (!resourcesReady || !irqEnabled || directQuarantined || sonyInCompletion) return;
    if (swapPending || nativeState<void *>(ActiveRequest)) {preparePendingSwap();return;}
    if (!nativeState<void *>(PendingRequest)) {discardPreparedSwap();return;}
    bootProgress.retire(); // Native ownership includes waits and black/clear transactions.
    recordLease(Display::LeasePhase::Pending,nativeState<void *>(PendingRequest));
    auto previousHead=nativeState<void *>(PendingRequest);
    if(nativePrunePendingSwaps()!=kIOReturnSuccess) {
        if(previousHead!=nativeState<void *>(PendingRequest)) {
            recordLease(Display::LeasePhase::Pruned,nativeState<void *>(PendingRequest));discardPreparedSwap();
        }
        return;
    }
    nativeDropRedundantPendingSwap();
    nativeDropCompletedPendingSwaps();
    nativeDropSupersededPendingSwaps();
    if(previousHead!=nativeState<void *>(PendingRequest))recordLease(Display::LeasePhase::Pruned,nativeState<void *>(PendingRequest));
    void *request = nativeState<void *>(PendingRequest);
    if (!request) {pendingReadySinceTicks = 0; discardPreparedSwap();return;}
    auto bytes = static_cast<uint8_t *>(request);
    UInt32 enabled, ready;
    memcpy(&enabled, bytes + ChangedLayers, sizeof(enabled));
    memcpy(&ready, bytes + ReadyLayers, sizeof(ready));
    if (enabled != ready) {pendingReadySinceTicks = 0; discardPreparedSwap();return;} // Native access is pending.
    IOSurface *peekSurface = nullptr;
    memcpy(&peekSurface, bytes + EffectiveSurfaces, sizeof(peekSurface));
    UInt32 peekIntent = 0, peekBackground = 0;
    memcpy(&peekIntent, bytes + RequestIntent, sizeof(peekIntent));
    memcpy(&peekBackground, bytes + RequestBackground, sizeof(peekBackground));
    const bool clearRequestPeek = Display::nativeSwapContent(peekIntent, enabled, peekSurface ? 1u : 0u, peekBackground) == Display::SwapContent::Black;
    const bool teGateCandidate = !hwTeActive && directReady && !directQuarantined && !pipelineFaulted && displayVisible && frames > 0 && !clearRequestPeek;
    if (teGateCandidate && !teKickAllowed) {
        const uint64_t nowTicks = mach_continuous_time();
        if (!pendingReadySinceTicks) pendingReadySinceTicks = nowTicks;
        if (teFallbackTicks && (nowTicks - pendingReadySinceTicks) < teFallbackTicks) {
            preparePendingSwap();
            ++teGatedDeferredCount;
            if (sonyClock && resourcesReady) sonyClock->setTimeoutUS(250);
            return;
        }
        ++teFallbackKickCount;
    }
    pendingReadySinceTicks = 0;
    teKickAllowed = false;
    auto &links = *reinterpret_cast<Display::NativeSwapLinks *>(bytes + RequestLinks);
    auto next = links.next ? reinterpret_cast<Display::NativeSwapLinks *>(static_cast<uint8_t *>(links.next) + RequestLinks) : nullptr;
    if (!Display::detachNativeSwapHead(nativeState<void *>(PendingRequest), nativeState<void **>(PendingQueueLast), request, links, next)) {
        pipelineFaulted = true;
        IOLog("SonyNativeDisplay: native swap queue links inconsistent, submission stopped\n");
        return;
    }
    nativeState<void *>(ActiveRequest) = request; // Transfer the detached queue reference.
    nativeRecordSwapState(request, 2);
    recordLease(Display::LeasePhase::Active,request);
    recordTimeline(Display::TimelineKind::Active,0,request);
    IOSurface *surface;
    memcpy(&surface, bytes + EffectiveSurfaces, sizeof(surface));
    UInt32 intent;
    memcpy(&intent, bytes + RequestIntent, sizeof(intent));
    UInt32 background;
    memcpy(&background, bytes + RequestBackground, sizeof(background));
    const bool clearRequest = Display::nativeSwapContent(intent, enabled, surface ? 1u : 0u, background) == Display::SwapContent::Black;
    if (clearRequest) IOLog("SONY_DISPLAY_PRIMARY_CLEAR intent=%u changed=%x background=%x\n", intent, enabled, background);
    const uint64_t gateBeginTicks = mach_continuous_time();
    stagedOffset = doubleBuffered ? frontOffset ? 0 : Display::bufferSpan(mode) : 0;
    stagedAddress = scanoutDeviceAddress + stagedOffset; stagedRowBytes = mode.rowBytes; stagedExposed = false;
    if (!pipelineFaulted && !clearRequest) {
        Display::PreparedSwapKey key{};IOFence *read=nullptr;
        if(preparationKey(request,key,read))
            stagedSurface=preparedSwap.take(key,read->nativeReady(),read->nativeCompleted());
        if(stagedSurface) {
            ++preparation.hits;preparation.hitLeadTicks+=mach_absolute_time()-preparedAt;preparedAt=0;
        } else if(discardPreparedSwap() && !pipelineFaulted)stagedSurface=prepareScanoutSurface(surface);
    } else discardPreparedSwap();
    const uint64_t stageBeginTicks = mach_continuous_time();
    if (stagedSurface) {
        stagedAddress = stagedSurface->address(); stagedRowBytes = stagedSurface->rowBytes();
        directGpuActive = true; swapDisplayed = true;
    } else {
        directGpuActive = false;
        swapDisplayed = !pipelineFaulted && (clearRequest ? clearScanout(stagedOffset) : copySurface(surface, stagedOffset));
    }
    const uint64_t stageEndTicks = mach_continuous_time();
    swapPending=true;
    sonySourceID=surface?surface->nativeID():0;sonyIntent=intent;
    sonyPendingSurface=surface;
    memcpy(&sonySequence,bytes+0x314,sizeof(sonySequence));
    sonyLastDrainNs = sonyLastPresentNs = sonyLastHashNs = 0;
    // Keep the latest shadow while dark, but only send black to the lit panel.
    const bool captureEvidence=displayVisible && surface && intent!=7 && sonyCompletedMap &&
        sonyCompletedStaging && swapPending && sonySourceID && sonySequence;
    if(swapDisplayed)swapDisplayed=sonyPresent(displayVisible,captureEvidence);
    if (swapDisplayed && directAsyncPending) {
        const uint64_t kickEndTicks = mach_continuous_time();
        uint64_t stageTicks = stageEndTicks >= stageBeginTicks ? (stageEndTicks - stageBeginTicks) : 0;
        uint64_t kickGateTicks = kickEndTicks >= gateBeginTicks ? (kickEndTicks - gateBeginTicks) : 0;
        absolutetime_to_nanoseconds(stageTicks, &directStageNs);
        absolutetime_to_nanoseconds(kickGateTicks, &directKickGateNs);
        return;
    }
    const uint64_t captureBeginTicks = mach_continuous_time();
    if(swapDisplayed && displayVisible && surface && intent!=7)captureCompletedFrame(surface);
    const uint64_t captureEndTicks = mach_continuous_time();

    if(!swapDisplayed)pipelineFaulted=true;
    swapPending=false;sonyInCompletion=true;completeSwap(swapDisplayed);sonyInCompletion=false;
    const uint64_t gateEndTicks = mach_continuous_time();
    if (swapDisplayed) {
        uint64_t gateNs = gateEndTicks - gateBeginTicks;
        uint64_t captureSpanTicks = captureEndTicks - captureBeginTicks;
        uint64_t pureSwapTicks = (gateEndTicks - gateBeginTicks) >= captureSpanTicks
            ? (gateEndTicks - gateBeginTicks - captureSpanTicks)
            : 0;
        uint64_t stageNs = stageEndTicks - stageBeginTicks;
        uint64_t pureSwapNs = 0, nowNs = 0;
        absolutetime_to_nanoseconds(gateNs, &gateNs);
        absolutetime_to_nanoseconds(pureSwapTicks, &pureSwapNs);
        absolutetime_to_nanoseconds(stageNs, &stageNs);
        absolutetime_to_nanoseconds(gateEndTicks, &nowNs);
        if (pureSwapNs >= sonyLastHashNs) pureSwapNs -= sonyLastHashNs;
        sonySwapMetrics.recordNs(pureSwapNs, gateNs, stageNs, sonyLastDrainNs, sonyLastPresentNs, sonyLastHashNs);
        emitSwapMetrics(nowNs, false);
    }

}
void SonyNativeDisplay::interruptAction(OSObject *,IOInterruptEventSource *,int) {}
void SonyNativeDisplay::onVBL(const Display::VBLObservation &timing) {
    lastFrameTime=timing.time;
    nativeNotifyVBL(timing.count,timing.time,timing.delta);
    ++frames;
    if(frames==1)IOLog("SonyNativeDisplay: first candidate dual-TE observation; hardware cadence requires validation\n");
    if(!sonyInCompletion&&!swapPending&&!nativeState<void *>(ActiveRequest)&&nativeState<void *>(PendingRequest)){teKickAllowed=true;swap_begin_gated();teKickAllowed=false;}
}
void SonyNativeDisplay::timeoutAction(OSObject *owner, IOTimerEventSource *) {
    auto self = static_cast<SonyNativeDisplay *>(owner);
    if (!self->swapPending) return;
    if (self->directAsyncPending) {
        self->completeDirectAsyncSwap(false);
        return;
    }
    if (self->doubleBuffered && self->swapDisplayed) self->pipelineFaulted = true;
    self->swapPending = false;
    IOLog("SonyNativeDisplay: hardware VBL timeout, rejecting swap\n");
    self->completeSwap(false);
}
static inline uint64_t sonyTicksDeltaUs(uint64_t startTicks, uint64_t endTicks) {
    if (endTicks <= startTicks) return 0;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(endTicks - startTicks, &ns);
    return (ns + 500ULL) / 1000ULL;
}

void SonyNativeDisplay::completeSwap(bool displayed) {
    recordTimeline(Display::TimelineKind::CompleteBefore,0,nativeState<void *>(ActiveRequest),displayed);
    recordLease(Display::LeasePhase::CompleteBefore,nativeState<void *>(ActiveRequest));
    // The request still owns its read fence here. Retire only that access
    // after actual PP_DONE and a drained, non-repeating DMA engine. Native
    // completion then transfers the logical surface/map with a null fence;
    // it remains available for Apple's inheritance and cleanup semantics.
    const uint64_t retireBeginTicks = sonyInCompletion ? mach_continuous_time() : 0;
    if (displayed && commandSingleTransfer && !retireCommandRead(nativeState<void *>(ActiveRequest))) {
        pipelineFaulted=true;
        displayed=false;
    }
    if (sonyInCompletion) directCgRetireSumUs += sonyTicksDeltaUs(retireBeginTicks, mach_continuous_time());
    recordTimeline(Display::TimelineKind::ReadRetired,0,nativeState<void *>(ActiveRequest),displayed);
    const uint64_t finishBeginTicks = sonyInCompletion ? mach_continuous_time() : 0;
    finishScanout(displayed);
    if (sonyInCompletion) directCgFinishSumUs += sonyTicksDeltaUs(finishBeginTicks, mach_continuous_time());
    recordTimeline(Display::TimelineKind::SurfaceRetired,0,nativeState<void *>(ActiveRequest),displayed);
    auto request = static_cast<const UInt8 *>(nativeState<void *>(ActiveRequest));
    bool trace = scanoutCaptureEnabled && takeDiagnostic(completionLogs);
    UInt32 sequence = 0, kind = 0, state = 0;
    if (request) {
        memcpy(&sequence, request + 0x314, sizeof(sequence));
        memcpy(&kind, request + RequestIntent, sizeof(kind));
        memcpy(&state, request + 0x34c, sizeof(state));
    }
    // Keep bounded completion evidence in normal operation, independent of
    // pixel capture. This records completed swaps, not distinct pixel content.
    if(displayed) {
        ++displayedSwapCount;
        const uint32_t at=(swapSampleHead+swapSampleCount)%Display::SwapSampleCapacity;
        swapSamples[at]={mach_continuous_time(),sequence,uint32_t(displayVisible)|(frontSurface?2u:0u)};
        if(swapSampleCount<Display::SwapSampleCapacity)++swapSampleCount;
        else swapSampleHead=(swapSampleHead+1)%Display::SwapSampleCapacity;
    } else ++failedSwapCount;
    if (trace) DISPLAY_NATIVE_LOG("SonyNativeDisplay: native completion before id=%u kind=%u state=%u active=%u cancelled=%u displayed=%u completed=%u\n",
        sequence, kind, state, request != nullptr, request ? request[0x54a] : 0, displayed,
        nativeState<UInt32>(LastCompletedSwap));
    // The original function owns the active reference, state transition and
    // CommandWake. Do not touch the request after it returns.
    const uint64_t superBeginTicks = sonyInCompletion ? mach_continuous_time() : 0;
    super::swap_complete_gated(displayed);
    if (sonyInCompletion) directCgSuperSumUs += sonyTicksDeltaUs(superBeginTicks, mach_continuous_time());
    sonyPendingSurface=nullptr;
    recordLease(Display::LeasePhase::CompleteAfter);
    recordTimeline(Display::TimelineKind::CompleteAfter,0,nullptr,displayed);
    if (trace) DISPLAY_NATIVE_LOG("SonyNativeDisplay: native completion after id=%u completed=%u displayed=%u active=%u\n",
        sequence, nativeState<UInt32>(LastCompletedSwap), nativeState<UInt32>(LastDisplayedSwap),
        nativeState<void *>(ActiveRequest) != nullptr);
}
bool SonyNativeDisplay::retireCommandRead(void *request) {
    if (!request || (stagedSurface ? !SonyPanel::drainInFlight(sonyIO, sonyAsyncTransfer)
                                   : !SonyPanel::retained(sonyIO))) return false;
    // Accepted surface transactions always replace primary layer0; all other
    // layers are null. Do not clear displayedData, signal a producer fence,
    // or infer readiness from a completed swap token.
    auto **fences=reinterpret_cast<IOFence **>(static_cast<UInt8 *>(request)+2600);
    for (unsigned layer=0;layer<4;++layer) if (auto *fence=fences[layer]) {
        // Native signal rewrites an already completed status. Preserve an
        // existing error instead of converting a cancelled read to success.
        const auto access=fence->nativeAccessObservation(false);
        if (access.state==GPU::Native::SurfaceAccessState::Failed) return false;
        const auto result=fence->nativeCompleted()?kIOReturnSuccess:QcomIOFenceSignal(fence,kIOReturnSuccess);
        if (result!=kIOReturnSuccess) {
            IOLog("SonyNativeDisplay: completed transfer read retirement failed layer=%u result=%x\n",layer,result);
            return false;
        }
        fences[layer]=nullptr;
        fence->release();
        ++commandReadRetired;
    }
    if (commandReadRetired==1 || !(commandReadRetired%60))
        setProperty("DisplayCommandReadRetired",commandReadRetired,64);
    return true;
}
bool SonyNativeDisplay::is_main_display() { return resourcesReady; }
IOReturn SonyNativeDisplay::set_display_device(UInt32) {
    // The pinned iOS 18 AppleH7DisplayPipe also accepts this routing operation
    // unconditionally for its single internal output. This is not an index
    // into our (single) physical source pipe.
    return kIOReturnSuccess;
}
bool SonyNativeDisplay::get_timing_attributes_gated(UInt64 *attributes, bool) const {
    if (!attributes || !mode.refreshHz) return false;
    const bool useHwPeriod = hwTeActive && effectiveRefreshPeriodNs >= 15500000ULL && effectiveRefreshPeriodNs <= 18000000ULL;
    const uint64_t period = useHwPeriod ? effectiveRefreshPeriodNs : (1000000000ULL / mode.refreshHz);
    uint64_t ticks = 0;
    nanoseconds_to_absolutetime(period, &ticks);
    attributes[0] = attributes[2] = useHwPeriod
        ? (((period << 32) + 500000000ULL) / 1000000000ULL)
        : ((1ULL << 32) / mode.refreshHz);
    attributes[1] = attributes[3] = ticks;
    attributes[4] = attributes[5] = 0;
    return true;
}
IOReturn SonyNativeDisplay::set_notify_tag_mask_gated(UInt32, void *, UInt32) { return kIOReturnUnsupported; }
IOReturn SonyNativeDisplay::supported_frame_info(UInt32, UInt32 *count, char (*name)[64], UInt32 *flags) {
    if (!count || !name || !flags) return kIOReturnBadArgument;
    *count = 0; (*name)[0] = 0; *flags = 0; return kIOReturnUnsupported;
}
IOReturn SonyNativeDisplay::factory_portal(void *, task_t) { return kIOReturnUnsupported; }
IOReturn SonyNativeDisplay::executeFactoryConfigurations_gated() { return kIOReturnUnsupported; }
IOReturn SonyNativeDisplay::set_frame_info_notification_state_gated(void *, bool enable) {
    return enable ? kIOReturnUnsupported : kIOReturnSuccess;
}
void SonyNativeDisplay::do_swap_info_notify_gated(void *, void *) {}
void SonyNativeDisplay::notify_swap_done_gated(UInt32) {}
void SonyNativeDisplay::notify_crc_ready_gated(UInt32) {}
bool SonyNativeDisplay::timing_enabled() const {
    // configure() verifies the live raster, DSI command/video mode and retained
    // resources. WLED blanking does not stop this hardware timing domain.
    return resourcesReady && irqEnabled;
}

bool SonyNativeDisplay::publishDisplayProperties() {
    setProperty("IOFBDependentIndex", 0ULL, 32);
    setProperty("IOFBDependentID", 0ULL, 32);
    setProperty("DisplayWidth", mode.width, 32);
    setProperty("DisplayHeight", mode.height, 32);
    setProperty("Width", mode.width, 32);
    setProperty("Height", mode.height, 32);
    setProperty("RowBytes", defaultSurface->nativeRowBytes(), 32);
    setProperty("BitsPerPixel", 32ULL, 32);
    setProperty("PixelFormat", "BGRA");
    setProperty("dot-pitch", pixelsPerInch, 32);
    setProperty("MDP Double Buffered", doubleBuffered);
    setProperty("Location", "Internal");
    setProperty("IOMFBSupportsXFlip", false);
    setProperty("IOMFBSupportsYFlip", false);
    // Identity comes from the panel/loader, never a shared hardcoded UUID.
    auto uuid = OSDynamicCast(OSData, getProperty("display-uuid"));
    if (!uuid || uuid->getLength() != 37 || static_cast<const char *>(uuid->getBytesNoCopy())[36]) return false;
    const char *identity = static_cast<const char *>(uuid->getBytesNoCopy());
    for (unsigned i = 0; i < 36; ++i) {
        bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        bool hex = (identity[i] >= '0' && identity[i] <= '9') ||
            (identity[i] >= 'a' && identity[i] <= 'f') || (identity[i] >= 'A' && identity[i] <= 'F');
        if (dash ? identity[i] != '-' : !hex) return false;
    }
    // iOS 18 represents the built-in digitizer's display with a nil UUID.
    // Publishing IOMFBUUID here makes CAWindowServer's main display uniqueId
    // non-nil, so BackBoard no longer recognizes that digitizer as the main
    // display and converts its normalized contacts with zero screen bounds.
    // Keep the loader's panel identity for diagnostics without assigning an
    // external-display identity to the built-in framebuffer.
    if (!setProperty("SonyPanelUUID", identity)) return false;
    OSDictionary *refresh = OSDictionary::withCapacity(6);
    if (!refresh) return false;
    UInt64 attributes[6];
    bool ok = get_timing_attributes_gated(attributes, false);
    const char *names[] = {"displayMinRefreshInterval", "displayMinRefreshIntervalMachTime",
        "displayMaxRefreshInterval", "displayMaxRefreshIntervalMachTime", "displayRefreshStep", "displayRefreshStepMachTime"};
    for (unsigned i = 0; i < 6 && ok; ++i) ok = number(refresh, names[i], attributes[i]);
    ok = ok && setProperty("IOMFBDisplayRefresh", refresh);
    refresh->release();
    // Names and dictionary grouping are present in this iOS 18 image. Values
    // describe our supported linear full-canvas path, not the Apple H7 limits.
    OSDictionary *limits = OSDictionary::withCapacity(7);
    if (!limits) return false;
    ok = ok && number(limits, "MaxSrcRectWidth", mode.width, 32) &&
        number(limits, "MaxSrcRectTotal", UInt64(mode.width) * mode.height, 32) &&
        number(limits, "MaxSrcBufferWidth", mode.width, 32) &&
        number(limits, "MaxSrcBufferHeight", mode.height, 32) &&
        number(limits, "MaxVideoSrcDownscalingWidth", mode.width, 32) &&
        // QuartzCore reads both compression keys from IOMFBMaxSrcPixels.
        // The DPU path accepts linear BGRA and cannot decode Apple's lossless
        // IOSurface layouts; an absent capability would retain its default.
        number(limits, "IOMFBCompressionSupport", 0, 32) &&
        number(limits, "IOMFBMaxCompressedSizeInBytes", 0, 32) &&
        setProperty("IOMFBMaxSrcPixels", limits);
    limits->release();
    OSDictionary *alignment = OSDictionary::withCapacity(5);
    if (!alignment) return false;
    ok = ok && number(alignment, "DefaultStride", defaultSurface->nativeRowBytes(), 32) &&
        number(alignment, "TileX_Alignment", 1, 32) && number(alignment, "TileY_Alignment", 1, 32) &&
        number(alignment, "LinearX_Alignment", 64, 32) && number(alignment, "LinearY_Alignment", 1, 32) &&
        number(alignment, "PlaneBaseAlignmentLinear", 64, 32) &&
        setProperty("DisplayPipePlaneBaseAlignment", alignment);
    alignment->release();
    OSDictionary *stride = OSDictionary::withCapacity(2);
    if (!stride) return false;
    ok = ok && number(stride, "StrideLinearHorizontal", 64, 32) &&
        number(stride, "StrideLinearVertical", 1, 32) && setProperty("DisplayPipeStrideRequirements", stride);
    stride->release();
    OSDictionary *scaling = OSDictionary::withCapacity(4);
    if (!scaling) return false;
    const char *scaleNames[] = {"RGBLayer_MinScaleFraction", "RGBLayer_MaxScale", "YUVLayer_MinScaleFraction", "YUVLayer_MaxScale"};
    for (auto key : scaleNames) ok = ok && number(scaling, key, 1, 32);
    ok = ok && setProperty("IOMFBScalingLimits", scaling);
    scaling->release();
    return ok;
}

void SonyNativeDisplay::stop_hardware_gated() {
    bootProgress.retire();
    if(directAsyncPending)pollDirectAsyncSwap(true);
    if(sonyIO.mdp)SonyPanel::drainInFlight(sonyIO,sonyAsyncTransfer);
    emitSwapMetrics(0,true);
    resourcesReady=false;irqEnabled=false;if(sonyClock)sonyClock->cancelTimeout();if(timeout)timeout->cancelTimeout();
    if(swapPending){swapPending=false;sonyInCompletion=true;completeSwap(false);sonyInCompletion=false;}
    SonyKernelSurfaceOps ops{};
    surfaceMapCache.invalidateAll(ops);
}
bool SonyNativeDisplay::requestTerminate(IOService *, IOOptionBits) { return false; }
void SonyNativeDisplay::displayMapperFault() {
    // The mapper callback and native presentation run under the same work
    // loop. Do not release an exposed surface or invent completion here.
    directReady = false; directQuarantined = true; pipelineFaulted = true;
    setProperty("DisplayMapperFault", true);
    setProperty("DisplayDirectScanoutMapperAvailable", false);
    setProperty("DisplayDirectScanoutQuarantined", true);
}
void SonyNativeDisplay::releaseResources() {
    unregisterDisplayControlNode();
    bootProgress.retire();
    if(directAsyncPending)pollDirectAsyncSwap(true);
    if(sonyIO.mdp)SonyPanel::drainInFlight(sonyIO,sonyAsyncTransfer);
    emitSwapMetrics(0,true);
    resourcesReady=false;irqEnabled=false;
    stopPowerManagement();
    if(sonyClock)sonyClock->cancelTimeout();
    if(frameworkLoop&&sonyClockAdded){frameworkLoop->removeEventSource(sonyClock);sonyClockAdded=false;}
    OSSafeReleaseNULL(sonyClock);
    SonyKernelSurfaceOps ops{};
    surfaceMapCache.invalidateAll(ops);
    OSSafeReleaseNULL(sonyPanelMap);OSSafeReleaseNULL(sonyPanelMemory);
    OSSafeReleaseNULL(sonyCompletedMap);OSSafeReleaseNULL(sonyCompletedMemory);
    sonyCompletedStaging=nullptr;
    if(sonyBgrStaging){IOFreeAligned(sonyBgrStaging,SonyPanel::Bytes);sonyBgrStaging=nullptr;}
    if(sonyFallbackRow){IOFree(sonyFallbackRow,4352);sonyFallbackRow=nullptr;}
    IOWorkLoop *loop = frameworkLoop;
    if (loop && timerAdded) { loop->removeEventSource(timeout); timerAdded = false; }
    if (loop && interruptAdded) { loop->removeEventSource(interrupt); interruptAdded = false; }
    if (loop && gateAdded) { loop->removeEventSource(gate); gateAdded = false; }
    OSSafeReleaseNULL(timeout); OSSafeReleaseNULL(interrupt); OSSafeReleaseNULL(gate);
    OSSafeReleaseNULL(frameworkLoop);
    if(timeline){IODelete(timeline,Display::TimelineRing,1);timeline=nullptr;}
    if ((frontSurface && frontSurface->hardwareReading()) || (stagedSurface && stagedSurface->hardwareReading()))
        IOLog("SonyNativeDisplay: raster remains active at teardown; direct mappings quarantined\n");
    discardPreparedSwap();
    while(auto *idle=idleMappings.pop())retirePreparedMapping(idle);
    OSSafeReleaseNULL(frontSurface); OSSafeReleaseNULL(stagedSurface); OSSafeReleaseNULL(quarantinedSurface);
    OSSafeReleaseNULL(displayMapper);
    if (ownedMapper) ownedMapper->shutdown();
    OSSafeReleaseNULL(ownedMapper);
    // start_hardware can install our surface before native start() returns
    // false. Detach only our retained native field, without calling stop()
    // on a superclass whose start() did not complete.
    if (defaultSurface && nativeState<IOSurface *>(DefaultSurface)==defaultSurface) {
        nativeState<IOSurface *>(DefaultSurface)=nullptr;
        defaultSurface->release();
    }
    OSSafeReleaseNULL(defaultSurface);
    if (hwTeActive && sonyIO.mdp) {
        SonyPanel::drainInFlight(sonyIO, sonyAsyncTransfer);
        SonyPanel::disableHardwareTE(sonyIO, hwTeProbeResult);
        if (hwTeGpio10Modified) {
            if (IODeviceMemory *tlmmMem = IODeviceMemory::withRange(SonyPanel::TlmmGpio10PhysBase, 0x1000)) {
                if (IOMemoryMap *tlmmMap = tlmmMem->map(kIOMapInhibitCache)) {
                    __asm__ volatile("dsb sy" ::: "memory");
                    *reinterpret_cast<volatile uint32_t *>(tlmmMap->getVirtualAddress()) = hwTeGpio10Orig;
                    __asm__ volatile("dsb sy" ::: "memory");
                    tlmmMap->release();
                }
                tlmmMem->release();
            }
            hwTeGpio10Modified = false;
        }
        hwTeActive = false;
    }
    OSSafeReleaseNULL(scanoutMap); OSSafeReleaseNULL(scanoutMemory); OSSafeReleaseNULL(mdpMap);
    if (panelOpened) { panel->close(this); panelOpened = false; }
    OSSafeReleaseNULL(panel);
    if (backlightClaimed) { backlightRequest(DisplayBacklight::Release); backlightClaimed = false; }
    OSSafeReleaseNULL(backlight);
    if (opened) { getProvider()->close(this); opened = false; }
}
void SonyNativeDisplay::stopPowerManagement() {
    if (!pmStarted) return;
    // Pair the locally owned registration before native teardown. The native
    // interface flag must not cause a second PMstop in the superclass.
    nativeState<UInt8>(NativePMInitialized) = 0;
    PMstop(); pmStarted = false;
}
void SonyNativeDisplay::stopFramework(IOService *provider) {
    unregisterDisplayControlNode();
    stopPowerManagement();
    if (nativeStarted) {
        if (gate) gate->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
            auto self = static_cast<SonyNativeDisplay *>(owner);
            self->stop_hardware_gated();
            // The native stop path has additional ownership assumptions for
            // default descriptors that it allocates itself. Detach our field
            // before entering that path; the surface owns its own descriptor.
            auto surface = self->nativeState<IOSurface *>(DefaultSurface);
            self->nativeState<IOSurface *>(DefaultSurface) = nullptr;
            OSSafeReleaseNULL(surface);
            return kIOReturnSuccess;
        });
        else {
            stop_hardware_gated();
            auto surface = nativeState<IOSurface *>(DefaultSurface);
            nativeState<IOSurface *>(DefaultSurface) = nullptr;
            OSSafeReleaseNULL(surface);
        }
        if (frameworkLoop && timerAdded) { frameworkLoop->removeEventSource(timeout); timerAdded = false; }
        if (frameworkLoop && interruptAdded) { frameworkLoop->removeEventSource(interrupt); interruptAdded = false; }
        if (frameworkLoop && gateAdded) { frameworkLoop->removeEventSource(gate); gateAdded = false; }
        super::stop(provider); nativeStarted = false;
    }
}
void SonyNativeDisplay::stop(IOService *provider) {
    stopFramework(provider);
    releaseResources();
}
void SonyNativeDisplay::free() { releaseResources(); super::free(); }

void SonyNativeDisplay::setDirectScanoutProperties(bool active, uint64_t address) {
    if (!propGpuScanoutActiveValid || propGpuScanoutActive != active) {
        setProperty("DisplayGpuScanoutActive", active);
        propGpuScanoutActive = active;
        propGpuScanoutActiveValid = true;
    }
    if (active) {
        if (!propGpuScanoutAddrValid || (propGpuScanoutAddr != address && (!directFrames || !(directFrames % 60)))) {
            setProperty("DisplayGpuScanoutAddress", address, 64);
            propGpuScanoutAddr = address;
            propGpuScanoutAddrValid = true;
        }
        if (!propShadowCacheDirect) {
            setProperty("SonyCPUShadowCache", "gpu-direct-iosurface");
            propShadowCacheDirect = true;
        }
    }
}
void SonyNativeDisplay::pollDirectAsyncSwap(bool forceDrain) {
    if (!directAsyncPending) return;
    if (forceDrain) {
        const bool ok = SonyPanel::drainInFlight(sonyIO, sonyAsyncTransfer);
        completeDirectAsyncSwap(ok);
        return;
    }
    if (SonyPanel::pollDone(sonyIO, sonyAsyncTransfer)) {
        completeDirectAsyncSwap(true);
        return;
    }
    uint64_t elapsedNs = 0;
    const uint64_t nowTicks = mach_continuous_time();
    if (nowTicks >= directKickTicks) {
        absolutetime_to_nanoseconds(nowTicks - directKickTicks, &elapsedNs);
    }
    if (elapsedNs >= 50000000ULL) {
        completeDirectAsyncSwap(false);
    }
}
void SonyNativeDisplay::completeDirectAsyncSwap(bool ok) {
    if (!directAsyncPending) return;
    const uint64_t completeBeginTicks = mach_continuous_time();
    directAsyncPending = false;
    if (ok) {
        uint64_t doneNs = 0;
        absolutetime_to_nanoseconds(completeBeginTicks, &doneNs);
        sonyCadence.recordFrame(doneNs, sonySourceID, sonySequence);
        uint64_t kickToDoneNs = 0;
        if (completeBeginTicks >= directKickTicks) {
            absolutetime_to_nanoseconds(completeBeginTicks - directKickTicks, &kickToDoneNs);
        }
        const uint64_t kickToDoneUs64 = (kickToDoneNs + 500ULL) / 1000ULL;
        const uint32_t kickToDoneUs = kickToDoneUs64 > 0xffffffffULL ? 0xffffffffu : uint32_t(kickToDoneUs64);
        directDoneSumUs += kickToDoneUs;
        ++directDoneCount;
        if (kickToDoneUs < directDoneMinUs) directDoneMinUs = kickToDoneUs;
        if (kickToDoneUs > directDoneMaxUs) directDoneMaxUs = kickToDoneUs;

        const bool emitFrameLog = (directPendingFrame <= 8) || ((directPendingFrame % 120) == 0) || nativeTraceEnabled;
        if (emitFrameLog) {
            IOLog("SONY_SCANOUT_PP_DONE seq=%u surface=%u ns=%llu\n", sonySequence, sonySourceID, doneNs);
        }
        const uint64_t propBeginTicks = mach_continuous_time();
        setDirectScanoutProperties(true, stagedAddress);
        directCgPropSumUs += sonyTicksDeltaUs(propBeginTicks, mach_continuous_time());
        if (emitFrameLog) {
            IOLog("SONY_DIRECT_SCANOUT_ACTIVE frame=%llu address=%llx stride=%u\n",
                directPendingFrame, stagedAddress, stagedRowBytes);
        }

        const uint64_t captureBeginTicks = mach_continuous_time();
        if (displayVisible && sonyPendingSurface && sonyIntent != 7) captureCompletedFrame(sonyPendingSurface);
        const uint64_t captureEndTicks = mach_continuous_time();

        swapPending = false;
        sonyInCompletion = true;
        completeSwap(true);
        sonyInCompletion = false;

        const uint64_t gateEndTicks = mach_continuous_time();
        uint64_t completeGateNs = 0, captureSpanNs = 0, nowNs = 0;
        if (gateEndTicks >= completeBeginTicks) {
            absolutetime_to_nanoseconds(gateEndTicks - completeBeginTicks, &completeGateNs);
        }
        if (captureEndTicks >= captureBeginTicks) {
            absolutetime_to_nanoseconds(captureEndTicks - captureBeginTicks, &captureSpanNs);
        }
        absolutetime_to_nanoseconds(gateEndTicks, &nowNs);
        directKickGateSumUs += (directKickGateNs + 500ULL) / 1000ULL;
        directCompGateSumUs += (completeGateNs + 500ULL) / 1000ULL;
        const uint64_t totalGateNs = directKickGateNs + completeGateNs;
        uint64_t pureSwapNs = totalGateNs >= captureSpanNs ? (totalGateNs - captureSpanNs) : 0;
        if (pureSwapNs >= sonyLastHashNs) pureSwapNs -= sonyLastHashNs;
        sonySwapMetrics.recordNs(pureSwapNs, totalGateNs, directStageNs, sonyLastDrainNs, sonyLastPresentNs, sonyLastHashNs);
        emitSwapMetrics(nowNs, false);
        return;
    }
    directQuarantined = true;
    stagedExposed = true;
    directReady = false;
    pipelineFaulted = true;
    IOLog("SONY_NATIVE_DISPLAY_TRANSFER_FAIL stage=direct-done\n");
    setProperty("DisplayDirectScanoutQuarantined", true);
    setProperty("DisplayDirectScanoutMapperAvailable", false);
    swapPending = false;
    sonyInCompletion = true;
    completeSwap(false);
    sonyInCompletion = false;
}
void SonyNativeDisplay::configureVblPhaseTimings() {
    if (hwTeActive && hwTeProbeResult.periodUs >= 15500u && hwTeProbeResult.periodUs <= 18000u) {
        effectiveRefreshPeriodNs = uint64_t(hwTeProbeResult.periodUs) * 1000ULL;
    } else {
        effectiveRefreshPeriodNs = mode.refreshHz ? (1000000000ULL / mode.refreshHz) : 16666667ULL;
    }
    nanoseconds_to_absolutetime(effectiveRefreshPeriodNs, &effectiveRefreshTicks);
    nanoseconds_to_absolutetime(2200000ULL, &teLeadWindowTicks);
    nanoseconds_to_absolutetime(4500000ULL, &tePollCoarseLeadTicks);
    const uint64_t q32Interval = ((effectiveRefreshPeriodNs << 32) + 500000000ULL) / 1000000000ULL;
    IOLog("SONY_DISPLAY_VBL_CONTRACT hw_te=%u period_ns=%llu period_ticks=%llu q32_interval=%llu\n",
        hwTeActive ? 1u : 0u, effectiveRefreshPeriodNs, effectiveRefreshTicks, q32Interval);
}
uint32_t SonyNativeDisplay::nextPollTimeoutUs(uint64_t nowTicks) const {
    const bool urgent = directAsyncPending || const_cast<SonyNativeDisplay *>(this)->nativeState<void *>(PendingRequest) != nullptr;
    if (hwTeActive && lastTeTicks != 0 && effectiveRefreshTicks != 0 && nowTicks >= lastTeTicks) {
        const uint64_t elapsed = nowTicks - lastTeTicks;
        if (elapsed < effectiveRefreshTicks) {
            const uint64_t rem = effectiveRefreshTicks - elapsed;
            if (rem <= teLeadWindowTicks) return 50u;
            if (rem <= tePollCoarseLeadTicks) return directAsyncPending ? 60u : 120u;
        } else if ((elapsed - effectiveRefreshTicks) <= teLeadWindowTicks) {
            return 50u;
        } else if (elapsed < effectiveRefreshTicks * 4ULL) {
            const uint64_t phase = elapsed % effectiveRefreshTicks;
            const uint64_t rem = effectiveRefreshTicks - phase;
            if (rem <= teLeadWindowTicks || phase <= (teLeadWindowTicks >> 1)) return 50u;
            if (rem <= tePollCoarseLeadTicks) return directAsyncPending ? 60u : 120u;
        }
    }
    return directAsyncPending ? 60u : (urgent ? 120u : 400u);
}
void SonyNativeDisplay::sonyPoll(OSObject *owner,IOTimerEventSource *timer) {
    auto self=static_cast<SonyNativeDisplay *>(owner);if(!self->resourcesReady||!self->irqEnabled)return;
    const bool teObserved = SonyPanel::consumeTE(self->sonyIO);
    Display::VBLObservation vblObs{};
    if (teObserved) {
        self->note_vbl_ISR(uint32_t(self->effectiveRefreshPeriodNs));
        vblObs = Display::VBLObservation{
            self->nativeState<UInt64>(NativeVBLCount),
            self->nativeState<UInt64>(NativeVBLTime),
            self->nativeState<UInt64>(NativeVBLDelta)
        };
        self->lastTeTicks = vblObs.time;
        uint64_t deltaNs = 0;
        absolutetime_to_nanoseconds(vblObs.delta, &deltaNs);
        const uint64_t deltaUs = (deltaNs + 500ULL) / 1000ULL;
        if (deltaUs > 0 && deltaUs < 200000ULL) {
            if (deltaUs < self->vblDeltaMinUs) self->vblDeltaMinUs = deltaUs;
            if (deltaUs > self->vblDeltaMaxUs) self->vblDeltaMaxUs = deltaUs;
            self->vblDeltaSumUs += deltaUs;
            ++self->vblDeltaCount;
            if (deltaUs < 15000ULL || deltaUs > 18000ULL) ++self->vblDeltaOutliers;
        }
    }
    if (!self->sonyDisplayCtlNode) self->registerDisplayControlNode();
    if (self->directAsyncPending) self->pollDirectAsyncSwap(false);
    if (!self->sonyInCompletion && !self->swapPending && !self->nativeState<void *>(ActiveRequest) && self->nativeState<void *>(PendingRequest)) {
        if (teObserved) self->teKickAllowed = true;
        self->swap_begin_gated();
        self->teKickAllowed = false;
    }
    if (teObserved) {
        self->onVBL(vblObs);
    }
    if (!self->sonyInCompletion && !self->swapPending && !self->nativeState<void *>(ActiveRequest) && self->nativeState<void *>(PendingRequest)) {
        self->swap_begin_gated();
    } else if (!self->sonyInCompletion && self->swapPending && self->directAsyncPending && self->nativeState<void *>(PendingRequest)) {
        self->preparePendingSwap();
    }
    self->presentBootProgress();
    if (self->resourcesReady) timer->setTimeoutUS(self->nextPollTimeoutUs(mach_continuous_time()));
}
void SonyNativeDisplay::emitSwapMetrics(uint64_t nowNs, bool force) {
    if (!force && !sonySwapMetrics.due(nowNs)) return;
    Display::SonySwapMetricsSummary s{};
    if (!sonySwapMetrics.flush(nowNs, s)) return;
    setProperty("SonySwapCount", s.totalCount, 64);
    setProperty("SonySwapMeanUs", s.cumulativeMeanUs, 64);
    setProperty("SonySwapWindowMeanUs", s.windowMeanUs, 64);
    setProperty("SonySwapP95Us", s.p95Us, 32);
    setProperty("SonySwapMaxUs", s.maxUs, 32);
    const uint64_t mHits = directReady ? mappingCacheHits : surfaceMapCache.hits();
    const uint64_t mMisses = directReady ? mappingCacheMisses : surfaceMapCache.misses();
    const uint64_t mEvictions = directReady ? mappingCacheEvictions : surfaceMapCache.evictions();
    setProperty("SonySurfaceMapHits", mHits, 64);
    setProperty("SonySurfaceMapMisses", mMisses, 64);
    setProperty("SonySurfaceMapEvictions", mEvictions, 64);
    IOLog("SONY_SWAP_METRICS count=%llu window=%u mean_us=%llu window_mean_us=%llu p95_us=%u max_us=%u gate_max_us=%u stage_mean_us=%llu drain_mean_us=%llu present_mean_us=%llu hash_max_us=%u map_hits=%llu map_misses=%llu map_evictions=%llu\n",
        s.totalCount, s.windowCount, s.cumulativeMeanUs, s.windowMeanUs, s.p95Us, s.maxUs, s.gateMaxUs,
        s.stageMeanUs, s.drainMeanUs, s.presentMeanUs, s.hashMaxUs,
        mHits, mMisses, mEvictions);
    if (directDoneCount > 0) {
        IOLog("SONY_DIRECT_ASYNC_METRICS count=%u ktd_min=%u ktd_mean=%llu ktd_max=%u kg_us=%llu cg_us=%llu prep=%llu/%llu te_d=%llu te_f=%llu sk=%llu sr=%llu cg_prop=%llu cg_ret=%llu cg_fin=%llu cg_sup=%llu\n",
            directDoneCount, directDoneMinUs == 0xffffffffu ? 0u : directDoneMinUs,
            directDoneSumUs / directDoneCount, directDoneMaxUs,
            directKickGateSumUs / directDoneCount, directCompGateSumUs / directDoneCount,
            preparation.hits, preparation.attempts, teGatedDeferredCount, teFallbackKickCount,
            displaySyncSkips, displaySyncRuns,
            directCgPropSumUs / directDoneCount, directCgRetireSumUs / directDoneCount,
            directCgFinishSumUs / directDoneCount, directCgSuperSumUs / directDoneCount);
        directDoneSumUs = 0;
        directKickGateSumUs = 0;
        directCompGateSumUs = 0;
        directCgPropSumUs = 0;
        directCgRetireSumUs = 0;
        directCgFinishSumUs = 0;
        directCgSuperSumUs = 0;
        directDoneCount = 0;
        directDoneMinUs = 0xffffffffu;
        directDoneMaxUs = 0;
    }
    if (vblDeltaCount > 0) {
        IOLog("SONY_VBL_DELTA_METRICS count=%u min_us=%llu mean_us=%llu max_us=%llu outliers=%llu period_ns=%llu\n",
            vblDeltaCount, vblDeltaMinUs == 0xffffffffu ? 0ULL : vblDeltaMinUs,
            vblDeltaSumUs / vblDeltaCount, vblDeltaMaxUs, vblDeltaOutliers, effectiveRefreshPeriodNs);
        vblDeltaMinUs = 0xffffffffu;
        vblDeltaMaxUs = 0;
        vblDeltaSumUs = 0;
        vblDeltaOutliers = 0;
        vblDeltaCount = 0;
    }
    emitAndResetCadence(false);
}

bool SonyNativeDisplay::sonyPresent(bool visible, bool captureEvidence){
    if(!sonyPanelMap||!sonyBgrStaging)return false;
    uint64_t began=mach_continuous_time();
    auto panel=reinterpret_cast<uint8_t *>(sonyPanelMap->getVirtualAddress());
    if(!SonyPanel::drainInFlight(sonyIO,sonyAsyncTransfer)){
        IOLog("SONY_NATIVE_DISPLAY_TRANSFER_FAIL stage=drain\n");return false;
    }
    uint64_t drained=mach_continuous_time();
    bool ok=false;
    if (visible && directGpuActive && stagedSurface && directReady) {
        ok=SonyPanel::kickDirect(sonyIO,sonyAsyncTransfer,stagedAddress,stagedRowBytes,visible);
        if (ok) {
            stagedExposed = true;
            directAsyncPending = true;
            directKickTicks = mach_continuous_time();
            directPendingFrame = sonyFrames + 1;
            uint64_t drainNs = drained - began, presentNs = directKickTicks - began;
            absolutetime_to_nanoseconds(drainNs, &sonyLastDrainNs);
            absolutetime_to_nanoseconds(presentNs, &sonyLastPresentNs);
            ++sonyFrames;
            return true;
        } else {
            // Retire the unexposed direct mapping before using the safe CPU
            // fallback. The fallback remains available for a later frame.
            if (stagedSurface->retire()) stagedSurface->release();
            stagedSurface=nullptr; directGpuActive=false; directReady=false;
            propShadowCacheDirect = false;
            setDirectScanoutProperties(false, 0);
            setProperty("DisplayGpuScanoutFallback", true);
            IOLog("SONY_DIRECT_SCANOUT_FALLBACK frame=%llu\n", sonyFrames + 1);
            IOSurface *source=sonyPendingSurface;
            if (source) copySurface(source, stagedOffset);
        }
    }
    if (!ok) ok=SonyPanel::kickStaged(sonyIO,sonyAsyncTransfer,panel,sonyBgrStaging,visible);
    if(!ok){IOLog("SONY_NATIVE_DISPLAY_TRANSFER_FAIL stage=kick\n");return false;}
    uint64_t transferred=mach_continuous_time(),hashTicks=0;
    uint64_t drainNs=drained-began,presentNs=transferred-began;
    absolutetime_to_nanoseconds(drainNs,&sonyLastDrainNs);
    absolutetime_to_nanoseconds(presentNs,&sonyLastPresentNs);
    uint64_t ns=0;absolutetime_to_nanoseconds(transferred,&ns);++sonyFrames;
    if(!captureEvidence && (sonyFrames<=2||ns-sonyLastHashTime>=1000000000ULL)){
      uint64_t hashBegan=mach_continuous_time();
      // Never read non-cacheable sonyPanelMap (0x9d400000); hash cached staging.
      uint32_t hash=(visible && sonyStagingNonBlack)
          ? SonyHashBytes(sonyBgrStaging,SonyPanel::Bytes)
          : kSonyZeroPanelFnv32;
      hashTicks=mach_continuous_time()-hashBegan;
      absolutetime_to_nanoseconds(hashTicks,&sonyLastHashNs);
      sonyLastHashTime=ns;setProperty("SonyPresentedFrames",sonyFrames,64);
      IOLog("SONY_NATIVE_DISPLAY_FRAME frame=%llu time_ns=%llu fresh_pp=300 fnv32=%x full_bytes=6220800 native_vbl=%llu visible=%u surface=%u sequence=%u intent=%u\n",sonyFrames,ns,hash,nativeState<UInt64>(NativeVBLCount),visible,sonySourceID,sonySequence,sonyIntent);
    }
    if(nativeTraceEnabled&&(sonyFrames<=8||ns-sonyLastCostTime>=30000000000ULL)) {
      uint64_t transport=transferred-began,elapsed=mach_continuous_time()-began;
      absolutetime_to_nanoseconds(transport,&transport);
      absolutetime_to_nanoseconds(hashTicks,&hashTicks);
      absolutetime_to_nanoseconds(elapsed,&elapsed);
      sonyLastCostTime=ns;
      IOLog("SONY_NATIVE_PRESENT_COST frame=%llu transport_ns=%llu hash_ns=%llu elapsed_ns=%llu\n",
          sonyFrames,transport,hashTicks,elapsed);
    }
    return true;
}


bool SonyNativeDisplay::configureCompletedFrame(IOService *provider) {
    if(!provider->getProperty("sony-completed-frame-run"))return true;
    if(!sonyBgrStaging)return false;
    UInt64 address=0,capacity=0;UInt32 epoch=0;
    auto run=OSDynamicCast(OSData,provider->getProperty("sony-completed-frame-run"));
    if(!displayProperty64(provider,"sony-completed-frame-address",address) ||
       !displayProperty64(provider,"sony-completed-frame-size",capacity) ||
       !displayProperty32(provider,"sony-completed-frame-epoch",epoch) ||
       address!=SONY_CF_BASE || capacity!=SONY_CF_CAPACITY || !run || run->getLength()!=16 ||
       !epoch)return false;
    memcpy(sonyCompletedRun,run->getBytesNoCopy(),16);sonyCompletedEpoch=epoch;
    static const char hex[]="0123456789abcdef";
    for(unsigned i=0;i<16;++i){sonyCompletedRunHex[2*i]=hex[sonyCompletedRun[i]>>4];sonyCompletedRunHex[2*i+1]=hex[sonyCompletedRun[i]&15];}
    sonyCompletedRunHex[32]=0;
    sonyCompletedMemory=IODeviceMemory::withRange(address,capacity);
    if(!sonyCompletedMemory)return false;
    sonyCompletedMap=sonyCompletedMemory->map(kIOMapCopybackCache);
    if(!sonyCompletedMap || sonyCompletedMap->getLength()!=capacity)return false;
    sonyCompletedStaging=sonyBgrStaging;
    SonyCompletedFrame h;
    memcpy(&h,(void *)sonyCompletedMap->getVirtualAddress(),sizeof(h));
    if(!sony_cf_owner(&h,epoch,sonyCompletedRun) || h.state || h.generation ||
       h.header_hash!=sony_cf_header_hash(&h))return false;
    IOLog("SONY_COMPLETED_FRAME_READY run=%s epoch=%u address=e8800000 capacity=800000\n",sonyCompletedRunHex,epoch);
    return true;
}

// Both the firmware reserve and this mapping are normal write-back RAM.
// Publish all dirty lines to PoC before the independent UEFI consumer invalidates.
static void SonyCleanCompletedFrame(void *address, size_t bytes) {
    uint64_t ctr=0;__asm__ volatile("mrs %0,ctr_el0":"=r"(ctr));
    size_t line=size_t(4)<<((ctr>>16)&15);
    uintptr_t first=reinterpret_cast<uintptr_t>(address)&~(line-1);
    uintptr_t end=reinterpret_cast<uintptr_t>(address)+bytes;
    for(uintptr_t p=first;p<end;p+=line)__asm__ volatile("dc cvac,%0"::"r"(p):"memory");
    __asm__ volatile("dsb sy":::"memory");
}
void SonyNativeDisplay::captureCompletedFrame(IOSurface *source) {
    if(!sonyCompletedMap || !sonyBgrStaging || !source || !swapPending || !sonySourceID || !sonySequence)return;
    const bool forcedCapture = sonyCaptureNextFrame;
    if(directGpuActive && !forcedCapture && (sonyCompletedCaptured || !sonyStagingNonBlack))return;
    UInt64 ns=0;absolutetime_to_nanoseconds(mach_continuous_time(),&ns);
    if(!forcedCapture && sonyCompletedLastAttemptNs && ns-sonyCompletedLastAttemptNs<1000000000ULL)return;
    if(directGpuActive && forcedCapture) {
        bool gpuReadOk = false;
        if(stagedSurface && stagedSurface->surface() == source) {
            gpuReadOk = stagedSurface->readBgrInto(sonyBgrStaging, SonyPanel::Bytes, SonyPanel::Stride,
                SonyPanel::Width, SonyPanel::Height, &sonyStagingNonBlack);
        }
        if(!gpuReadOk) {
            sonyCaptureNextFrame = false;
            IOLog("SONY_DISPLAY_CAPTURE_FAIL frame=%llu surface=%u\n", sonyFrames, sonySourceID);
            return;
        }
    }
    const UInt64 captureBegan=mach_continuous_time();
    void *storage=(void *)sonyCompletedMap->getVirtualAddress();
    // Zero uncached panel readback: read directly from cached sonyBgrStaging.
    const UInt64 copied=captureBegan;
    const void *pixels=sonyBgrStaging;
    int result=sony_cf_capture(storage,SONY_CF_CAPACITY,pixels,SonyPanel::Bytes,
        1080,1920,3240,SONY_CF_BGR888,sonyCompletedEpoch,sonyCompletedRun,
        sonyFrames,ns,sonySourceID,sonySequence,sonyIntent,1);
    const UInt64 checked=mach_continuous_time();
    if(result>0)SonyCleanCompletedFrame(storage,SONY_CF_BYTES);
    __asm__ volatile("dsb sy":::"memory");
    const UInt64 finished=mach_continuous_time();
    absolutetime_to_nanoseconds(finished,&sonyCompletedLastAttemptNs);
    UInt64 copyNs=copied-captureBegan,checkNs=checked-copied,cleanNs=finished-checked,totalNs=finished-captureBegan;
    absolutetime_to_nanoseconds(copyNs,&copyNs);absolutetime_to_nanoseconds(checkNs,&checkNs);
    absolutetime_to_nanoseconds(cleanNs,&cleanNs);absolutetime_to_nanoseconds(totalNs,&totalNs);
    IOLog("SONY_COMPLETED_FRAME_COST frame=%llu copy_ns=%llu check_ns=%llu clean_ns=%llu total_ns=%llu result=%d\n",
        sonyFrames,copyNs,checkNs,cleanNs,totalNs,result);
    if(result>0) {
        sonyCompletedCaptured = true;
        SonyCompletedFrame h;memcpy(&h,storage,sizeof(h));
        if(forcedCapture) {
            sonyCaptureNextFrame = false;
            IOLog("SONY_DISPLAY_CAPTURE_REFRESH frame=%llu surface=%u pixel_fnv32=%08x mode=next-frame result=%d\n", h.frame, h.surface, h.pixel_hash, result);
        }
        if (takeDiagnostic(sonyReadbackLogs, 3)) {
            SonyPanel::drainInFlight(sonyIO, sonyAsyncTransfer);
            sonyPanelReadback("completed", h.frame);
        }
        sonyLastHashTime=h.time_ns;
        setProperty("SonyPresentedFrames",sonyFrames,64);
        IOLog("SONY_NATIVE_DISPLAY_FRAME frame=%llu time_ns=%llu fresh_pp=300 fnv32=%x full_bytes=6220800 native_vbl=%llu visible=1 surface=%u sequence=%u intent=%u\n",
            h.frame,h.time_ns,h.pixel_hash,nativeState<UInt64>(NativeVBLCount),h.surface,h.sequence,h.intent);
        IOLog("SONY_COMPLETED_FRAME run=%s epoch=%u frame=%llu time_ns=%llu surface=%u sequence=%u intent=%u generation=%u pixel_fnv32=%08x source_row_bytes=%llu source_format=%x selection=last-nonblack-visible\n",
            sonyCompletedRunHex,sonyCompletedEpoch,h.frame,h.time_ns,h.surface,h.sequence,h.intent,
            h.generation,h.pixel_hash,source->nativeRowBytes(),source->nativePixelFormat());
    } else if(result<0) {
        IOLog("SONY_COMPLETED_FRAME_REJECT run=%s frame=%llu\n",sonyCompletedRunHex,sonyFrames);
    }
}

void SonyNativeDisplay::presentBootProgress() {
    uint64_t now=0;absolutetime_to_nanoseconds(mach_continuous_time(),&now);
    bool nativeOwner=swapPending || sonyInCompletion || nativeState<void *>(ActiveRequest) || nativeState<void *>(PendingRequest);
    bool ready=resourcesReady && irqEnabled && sonyPanelMap && scanoutMap && sonyBgrStaging;
    if(!bootProgress.due(now,ready,displayVisible,pipelineFaulted || directQuarantined,nativeOwner))return;
    auto panel=reinterpret_cast<uint8_t *>(sonyPanelMap->getVirtualAddress());
    auto shadow=reinterpret_cast<const uint8_t *>(scanoutMap->getVirtualAddress());
    __asm__ volatile("dmb oshld":::"memory");
    if(SonyConvertBgrEx(sonyBgrStaging,SonyPanel::Bytes,SonyPanel::Stride,
           shadow,mode.framebufferSize,mode.rowBytes,mode.width,mode.height,&sonyStagingNonBlack)!=0 ||
       !SonyPanel::kickStaged(sonyIO,sonyAsyncTransfer,panel,sonyBgrStaging,true)) {
        bootProgress.retire();IOLog("SONY_BOOT_PROGRESS_TRANSFER_FAIL\n");return;
    }
    ++bootProgressFrames;
    if(bootProgressFrames==1 || !(bootProgressFrames%40))
        IOLog("SONY_BOOT_PROGRESS_FRAME frame=%llu time_ns=%llu source=XNU-boot-video native_content=0\n",bootProgressFrames,now);
}

static SonyNativeDisplay *gSonyDisplayCtlInstance = nullptr;
static volatile uint32_t gSonyDisplayCtlWriters = 0;

static const struct cdevsw gSonyDisplayCtlCdevsw = {
    SonyNativeDisplay::sonyDisplayCtlOpen,
    SonyNativeDisplay::sonyDisplayCtlClose,
    eno_rdwrt,
    SonyNativeDisplay::sonyDisplayCtlWrite,
    eno_ioctl,
    eno_stop,
    eno_reset,
    nullptr,
    eno_select,
    eno_mmap,
    eno_strat,
    eno_getc,
    eno_putc,
    0,
};

void SonyNativeDisplay::emitAndResetCadence(bool hardReset) {
    const auto cs = sonyCadence.flushWindow(hardReset);
    if (cs.n > 0) {
        IOLog("SONY_CADENCE_METRICS n=%u act=%u fps10=%u min=%u p50=%u p95=%u max=%u b17=%u b25=%u b35=%u b50=%u gt50=%u real_fps10=%u dist=%u stalls=%u stall_max=%u\n",
            cs.n, cs.act, cs.fps10, cs.minUs, cs.p50Us, cs.p95Us, cs.maxUs,
            cs.b17, cs.b25, cs.b35, cs.b50, cs.gt50,
            cs.realFps10, cs.distinctFrames, cs.stalls, cs.stallMaxUs);
    }
    if (hardReset) {
        vblDeltaMinUs = 0xffffffffu;
        vblDeltaMaxUs = 0;
        vblDeltaSumUs = 0;
        vblDeltaOutliers = 0;
        vblDeltaCount = 0;
        IOLog("SONY_CADENCE_RESET\n");
    }
}

int SonyNativeDisplay::sonyDisplayCtlOpen(dev_t, int, int, struct proc *) {
    if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
    return 0;
}

int SonyNativeDisplay::sonyDisplayCtlClose(dev_t, int, int, struct proc *) {
    return 0;
}

int SonyNativeDisplay::sonyDisplayCtlWrite(dev_t, struct uio *uio, int) {
    if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
    if (!uio) return EINVAL;
    const user_ssize_t resid = uio_resid(uio);
    if (resid <= 0 || resid > 32) return EINVAL;
    char buf[33]{};
    const int n = int(resid);
    const int err = uiomove(buf, n, uio);
    if (err) return err;
    buf[n] = '\0';
    const auto cmd = SonyDisplay::parseControlCommand(buf, size_t(n));
    if (cmd == SonyDisplay::ControlCmd::Invalid) return EINVAL;
    __atomic_add_fetch(&gSonyDisplayCtlWriters, 1u, __ATOMIC_ACQ_REL);
    auto *inst = __atomic_load_n(&gSonyDisplayCtlInstance, __ATOMIC_ACQUIRE);
    if (inst) inst->retain();
    IOReturn ret = kIOReturnNotReady;
    if (inst && inst->gate) {
        ret = inst->gate->runAction(displayCtlAction, reinterpret_cast<void *>(uintptr_t(cmd)));
    }
    if (inst) inst->release();
    __atomic_sub_fetch(&gSonyDisplayCtlWriters, 1u, __ATOMIC_ACQ_REL);
    return ret == kIOReturnSuccess ? 0 : EBUSY;
}

bool SonyNativeDisplay::captureSurfaceNow(SonyNativeDisplaySurface *surf) {
    if (!surf || !surf->surface() || !sonyCompletedMap || !sonyBgrStaging || !sonyCompletedEpoch) return false;
    if (!surf->readBgrInto(sonyBgrStaging, SonyPanel::Bytes, SonyPanel::Stride,
            SonyPanel::Width, SonyPanel::Height, &sonyStagingNonBlack)) {
        return false;
    }
    UInt64 ns = 0;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    void *storage = (void *)sonyCompletedMap->getVirtualAddress();
    const uint64_t frameArg = sonyFrames ? sonyFrames : 1ULL;
    const uint32_t surfId = surf->surface()->nativeID();
    const uint32_t seqArg = sonySequence ? sonySequence : 1u;
    const uint32_t intentArg = (sonyIntent == 7u) ? 0u : sonyIntent;
    const int result = sony_cf_capture(storage, SONY_CF_CAPACITY, sonyBgrStaging, SonyPanel::Bytes,
        SonyPanel::Width, SonyPanel::Height, SonyPanel::Stride, SONY_CF_BGR888,
        sonyCompletedEpoch, sonyCompletedRun, frameArg, ns, surfId, seqArg, intentArg, 1);
    if (result <= 0) {
        IOLog("SONY_DISPLAY_CAPTURE_REFRESH frame=%llu surface=%u pixel_fnv32=00000000 mode=immediate result=%d\n",
            frameArg, surfId, result);
        return false;
    }
    SonyCleanCompletedFrame(storage, SONY_CF_BYTES);
    __asm__ volatile("dsb sy" ::: "memory");
    sonyCompletedCaptured = true;
    SonyCompletedFrame h{};
    memcpy(&h, storage, sizeof(h));
    IOLog("SONY_DISPLAY_CAPTURE_REFRESH frame=%llu surface=%u pixel_fnv32=%08x mode=immediate result=%d\n",
        h.frame, h.surface, h.pixel_hash, result);
    return true;
}

IOReturn SonyNativeDisplay::displayCtlAction(OSObject *owner, void *arg, void *, void *, void *) {
    auto *self = static_cast<SonyNativeDisplay *>(owner);
    const auto cmd = static_cast<SonyDisplay::ControlCmd>(uintptr_t(arg));
    if (!self->resourcesReady) return kIOReturnNotReady;
    if (cmd == SonyDisplay::ControlCmd::Capture) {
        if (self->directGpuActive && !self->directAsyncPending && !self->swapPending &&
            self->frontSurface && self->frontSurface->surface() &&
            self->sonyCompletedMap && self->sonyBgrStaging && self->displayVisible) {
            if (self->captureSurfaceNow(self->frontSurface)) {
                self->sonyCaptureNextFrame = false;
                return kIOReturnSuccess;
            }
        }
        self->sonyCaptureNextFrame = true;
        IOLog("SONY_DISPLAY_CTL cmd=capture armed=1\n");
        return kIOReturnSuccess;
    }
    if (cmd == SonyDisplay::ControlCmd::Reset) {
        self->emitAndResetCadence(true);
        return kIOReturnSuccess;
    }
    return kIOReturnBadArgument;
}

void SonyNativeDisplay::registerDisplayControlNode() {
    if (sonyDisplayCtlNode) return;
    __atomic_store_n(&gSonyDisplayCtlInstance, this, __ATOMIC_RELEASE);
    if (sonyDisplayCtlMajor < 0) {
        const int major = cdevsw_add(-1, &gSonyDisplayCtlCdevsw);
        if (major < 0) {
            __atomic_store_n(&gSonyDisplayCtlInstance, nullptr, __ATOMIC_RELEASE);
            IOLog("SONY_DISPLAY_CTL_FAIL stage=cdevsw_add\n");
            return;
        }
        sonyDisplayCtlMajor = major;
    }
    void *node = devfs_make_node(makedev(uint32_t(sonyDisplayCtlMajor), 0u), DEVFS_CHAR, 0, 0, 0600, "sony_display_ctl");
    if (!node) {
        if (!sonyDisplayCtlDeferredLogged) {
            sonyDisplayCtlDeferredLogged = true;
            IOLog("SONY_DISPLAY_CTL_DEFERRED major=%d reason=devfs_not_ready\n", sonyDisplayCtlMajor);
        }
        return;
    }
    sonyDisplayCtlNode = node;
    sonyDisplayCtlDeferredLogged = false;
    IOLog("SONY_DISPLAY_CTL_READY major=%d mode=0600\n", sonyDisplayCtlMajor);
}

void SonyNativeDisplay::unregisterDisplayControlNode() {
    __atomic_store_n(&gSonyDisplayCtlInstance, nullptr, __ATOMIC_RELEASE);
    if (sonyDisplayCtlNode) {
        devfs_remove(sonyDisplayCtlNode);
        sonyDisplayCtlNode = nullptr;
    }
    if (sonyDisplayCtlMajor >= 0) {
        cdevsw_remove(sonyDisplayCtlMajor, &gSonyDisplayCtlCdevsw);
        sonyDisplayCtlMajor = -1;
    }
    while (__atomic_load_n(&gSonyDisplayCtlWriters, __ATOMIC_ACQUIRE) != 0u) {
        IOSleep(1);
    }
}
