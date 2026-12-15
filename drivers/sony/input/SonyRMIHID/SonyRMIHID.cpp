// SPDX-License-Identifier: GPL-2.0-only
#include "SonyRMIHID.h"
#include "SonyTouchEdgeBridge.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/types.h>
#include <sys/errno.h>
#include <sys/conf.h>
#include <sys/uio.h>
#include <sys/kauth.h>
#include <miscfs/devfs/devfs.h>
#define super IOHIDDevice
OSDefineMetaClassAndStructors(SonyTapWakeHID, super);
OSDefineMetaClassAndStructors(SonyRMIHID, super);

static uint64_t SonyTouchNowNs() {
    uint64_t ticks,ns;clock_get_uptime(&ticks);absolutetime_to_nanoseconds(ticks,&ns);return ns;
}

SonyTapWakeHID *SonyTapWakeHID::withWorkLoop(IOWorkLoop *loop) {
    if (!loop) return nullptr;
    auto *dev=new SonyTapWakeHID;
    if (!dev) return nullptr;
    if (!dev->init(nullptr)) { dev->release();return nullptr; }
    dev->fLoop=loop;
    loop->retain();
    return dev;
}
bool SonyTapWakeHID::handleStart(IOService *provider) {
    if (!super::handleStart(provider)) return false;
    fReportBuffer=IOBufferMemoryDescriptor::withCapacity(1,kIODirectionOutIn);
    if (!fLoop || !fReportBuffer) {
        OSSafeReleaseNULL(fReportBuffer);
        return false;
    }
    setProperty("Built-In",true);
    setProperty("HIDDefaultBehavior","");
    setProperty("HIDInputReportBytes",1,32);
    return true;
}
bool SonyTapWakeHID::start(IOService *provider) {
    if (!super::start(provider)) {
        OSSafeReleaseNULL(fReportBuffer);
        return false;
    }
    fReady=true;
    IOLog("SonyTapWakeHID: blanked tap-to-wake Consumer Menu (0x0c/0x40) ready\n");
    return true;
}
bool SonyTapWakeHID::sendReport(uint8_t value) {
    if (!fReady || fStopped || !fReportBuffer) return false;
    if (fReportBuffer->writeBytes(0,&value,1)!=1 ||
        handleReport(fReportBuffer,kIOHIDReportTypeInput,0)!=kIOReturnSuccess) return false;
    fLastReport=value;
    return true;
}
void SonyTapWakeHID::quiesce() {
    if (fReady && !fStopped && fLastReport) sendReport(0);
    fStopped=true;
    fReady=false;
}
void SonyTapWakeHID::stop(IOService *provider) {
    quiesce();
    super::stop(provider);
}
void SonyTapWakeHID::handleStop(IOService *provider) {
    fReady=false;
    OSSafeReleaseNULL(fReportBuffer);
    super::handleStop(provider);
}
void SonyTapWakeHID::free() {
    OSSafeReleaseNULL(fReportBuffer);
    OSSafeReleaseNULL(fLoop);
    super::free();
}
IOWorkLoop *SonyTapWakeHID::getWorkLoop() const { return fLoop; }
OSString *SonyTapWakeHID::newTransportString() const { return OSString::withCString("I2C"); }
OSString *SonyTapWakeHID::newManufacturerString() const { return OSString::withCString("Synaptics"); }
OSString *SonyTapWakeHID::newProductString() const { return OSString::withCString("Sony XZ Premium Wake Button"); }
OSNumber *SonyTapWakeHID::newPrimaryUsageNumber() const { return OSNumber::withNumber(1,32); }
OSNumber *SonyTapWakeHID::newPrimaryUsagePageNumber() const { return OSNumber::withNumber(12,32); }
IOReturn SonyTapWakeHID::newReportDescriptor(IOMemoryDescriptor **out) const {
    if (!out) return kIOReturnBadArgument;
    *out=IOBufferMemoryDescriptor::withBytes(SonyTapWake::ReportDescriptor,
        sizeof(SonyTapWake::ReportDescriptor),kIODirectionOutIn);
    return *out ? kIOReturnSuccess : kIOReturnNoMemory;
}
IOReturn SonyTapWakeHID::getReport(IOMemoryDescriptor *out,IOHIDReportType type,IOOptionBits options) {
    if (!out) return kIOReturnBadArgument;
    if (type!=kIOHIDReportTypeInput || (options&255)!=0) return kIOReturnUnsupported;
    if (out->getLength()<1) return kIOReturnBadArgument;
    return out->writeBytes(0,&fLastReport,1)==1 ? kIOReturnSuccess : kIOReturnIOError;
}

void SonyRMIHID::publishMetrics() {
    const auto &s=fMetrics;
    IOLog("SONY_TOUCH_METRICS irq_reports=%llu watchdog_reports=%llu diagnostic_reports=%llu downs=%llu moves=%llu physical_ups=%llu error_ups=%llu power_ups=%llu stop_ups=%llu active=%u invalid=%llu\n",
        s.reports[unsigned(SonyTouchMetrics::Source::IRQ)],s.reports[unsigned(SonyTouchMetrics::Source::Watchdog)],
        s.diagnostic_reports,s.downs,s.moves,s.physical_ups,
        s.forced_ups[unsigned(SonyTouchMetrics::Source::ErrorRelease)],
        s.forced_ups[unsigned(SonyTouchMetrics::Source::PowerRelease)],
        s.forced_ups[unsigned(SonyTouchMetrics::Source::StopRelease)],s.active(),s.invalid);
    const SonyTouchMetrics::Distribution *distributions[]={&s.first_move,&s.move_gap,&s.move_to_up,&s.tap_duration};
    const char *names[]={"first_move","move_gap","move_to_up","tap_duration"};
    for(unsigned i=0;i<4;++i) {
        const auto &d=*distributions[i];
        IOLog("SONY_TOUCH_DISTRIBUTION name=%s count=%llu total_ns=%llu max_ns=%llu buckets=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
            names[i],d.count,d.total_ns,d.maximum_ns,d.buckets[0],d.buckets[1],d.buckets[2],d.buckets[3],
            d.buckets[4],d.buckets[5],d.buckets[6],d.buckets[7],d.buckets[8]);
    }
}
void SonyRMIHID::recordMetrics(const RMI4::Frame &frame,uint64_t reportNs) {
    using SonyTouchMetrics::Source;
    const auto origin=fDiagnosticActive ? Source::Diagnostic : fMetricSource;
    const auto changes=fMetrics.observe(frame,origin,reportNs);
    if(changes && SonyTouchMetrics::physical(origin)) {
        const auto n=fMetrics.reports[unsigned(origin)];
        if(n<=16 || !(n&(n-1))) {
            IOLog("SONY_TOUCH_PIPELINE source=%s seq=%llu irq_callback_ns=%llu read_begin_ns=%llu read_end_ns=%llu report_ns=%llu hid_done_ns=%llu active=%u changes=%u\n",
                origin==Source::IRQ ? "hardware_irq" : "hardware_watchdog",fMetricSequence,
                origin==Source::IRQ ? fMetricIRQNs : 0,fMetricReadBegin,fMetricReadEnd,
                reportNs,SonyTouchNowNs(),fMetrics.active(),changes);
        }
    }
    if((fMetrics.physical_ups/8>fMetricLastSummary/8) ||
       (changes && !SonyTouchMetrics::physical(origin) && origin!=Source::Diagnostic)) {
        publishMetrics();fMetricLastSummary=fMetrics.physical_ups;
    }
}

bool SonyRMIHID::isDisplayBlanked() {
    if (!fDisplayService && (++fDisplayLookupAttempts<=64 || !(fDisplayLookupAttempts&63))) {
        if (auto *match=IOService::serviceMatching("SonyNativeDisplay")) {
            fDisplayService=IOService::copyMatchingService(match);
            match->release();
        }
    }
    if (!fDisplayService) return false;
    OSObject *prop=fDisplayVisibleKey ? fDisplayService->copyProperty(fDisplayVisibleKey)
                                      : fDisplayService->copyProperty("DisplayVisible");
    const bool blanked=(prop==kOSBooleanFalse);
    OSSafeReleaseNULL(prop);
    return blanked;
}

void SonyRMIHID::handleWakeTimer() {
    if (fStopping || !fHIDReady) return;
    const auto action=fTapWake.onReleaseTimer();
    if (!action.sendWakeReport) return;
    const bool delivered=fWakeHID && fWakeHID->sendReport(action.wakeReportValue);
    fTapWake.commitWakeReport(action.wakeReportValue,delivered,SonyTouchNowNs());
    if (!delivered && fWakeTimer) fWakeTimer->setTimeoutMS(20);
}

bool SonyRMIHID::Transport::select(uint16_t address) {
    uint8_t bytes[]={0xff,uint8_t(address>>8)};
    I2C::Message message{I2C::Direction::Write,bytes,2};
    auto result=device->transfer(owner,&message,1);
    if (result!=kIOReturnSuccess)
        IOLog("SONY_TOUCH_RMI_IO phase=select address=%04x bytes=2 result=%08x\n",
              unsigned(address),unsigned(result));
    return result==kIOReturnSuccess;
}
bool SonyRMIHID::Transport::read(uint16_t address,uint8_t *bytes,size_t length) {
    if (!select(address)) return false;
    uint8_t reg=address;
    I2C::Message messages[]={{I2C::Direction::Write,&reg,1},{I2C::Direction::Read,bytes,length}};
    auto result=device->transfer(owner,messages,2);
    if (!static_cast<SonyRMIHID *>(owner)->fHIDReady || result!=kIOReturnSuccess) {
        uint32_t first=0;
        if (result==kIOReturnSuccess)
            for (size_t i=0;i<length && i<4;++i) first|=uint32_t(bytes[i])<<(8*i);
        IOLog("SONY_TOUCH_RMI_IO phase=read address=%04x bytes=%u result=%08x first=%08x\n",
              unsigned(address),unsigned(length),unsigned(result),first);
    }
    return result==kIOReturnSuccess;
}
bool SonyRMIHID::Transport::write(uint16_t address,const uint8_t *bytes,size_t length) {
    if (!length || length>254 || !select(address)) return false;
    uint8_t buffer[255];buffer[0]=address;
    memcpy(buffer+1,bytes,length);
    I2C::Message message{I2C::Direction::Write,buffer,length+1};
    auto result=device->transfer(owner,&message,1);
    if (!static_cast<SonyRMIHID *>(owner)->fHIDReady || result!=kIOReturnSuccess) {
        uint32_t first=0;
        for (size_t i=0;i<length && i<4;++i) first|=uint32_t(bytes[i])<<(8*i);
        IOLog("SONY_TOUCH_RMI_IO phase=write address=%04x bytes=%u result=%08x first=%08x\n",
              unsigned(address),unsigned(length),unsigned(result),first);
    }
    return result==kIOReturnSuccess;
}
void SonyRMIHID::Transport::delayMS(unsigned ms) { IOSleep(ms); }
bool SonyRMIHID::handleStart(IOService *provider) {
    const char *stage = "event-sources";
    IOLog("SONY_TOUCH_HID_ATTACH irq_controllers=%u irq_specifiers=%u\n",
          provider->getProperty("IOInterruptControllers") ? 1u : 0u,
          provider->getProperty("IOInterruptSpecifiers") ? 1u : 0u);
    if (!super::handleStart(provider)) {
        IOLog("SONY_TOUCH_HID_FAIL stage=handle-start-super\n");
        return false;
    }
    fDevice=OSDynamicCast(GenericI2CDevice,provider);
    auto *handoff=OSDynamicCast(OSData,provider->getProperty("synaptics,touch-handoff"));
    uint32_t h[3];
    if (!fDevice || fDevice->address()!=0x2c || !handoff || handoff->getLength()!=sizeof(h)) {
        IOLog("SONY_TOUCH_HID_FAIL stage=provider-contract\n");
        return false;
    }
    memcpy(h,handoff->getBytesNoCopy(),sizeof(h));
    if (h[0]!=1 || h[1]!=7 || h[2]>7) {
        IOLog("SONY_TOUCH_HID_FAIL stage=handoff version=%u flags=%u transform=%u\n",h[0],h[1],h[2]);
        return false;
    }
    fTransform.swap=h[2]&1;fTransform.invertX=h[2]&2;fTransform.invertY=h[2]&4;
    auto *rotation=OSDynamicCast(OSData,provider->getProperty("touchscreen-rotation"));
    if (rotation) {
        if (rotation->getLength()!=4) return false;
        memcpy(&fTransform.rotation,rotation->getBytesNoCopy(),4);
    } else if (provider->getProperty("touchscreen-rotation")) return false;
    if (!fTransform.valid() || !fDevice->open(this)) {
        IOLog("SONY_TOUCH_HID_FAIL stage=provider-open\n");
        return false;
    }
    fOpen=true;fTransport.device=fDevice;fTransport.owner=this;
    fGate=IOCommandGate::commandGate(this);
    fTimer=IOTimerEventSource::timerEventSource(this,timer);
    fWakeTimer=IOTimerEventSource::timerEventSource(this,wakeTimerAction);
    fBuffer=IOBufferMemoryDescriptor::withCapacity(TouchHID::ReportBytes,kIODirectionOutIn);
    fDisplayVisibleKey=OSSymbol::withCString("DisplayVisible");
    if (!fLoop || !fGate || !fTimer || !fWakeTimer || !fBuffer || !fDisplayVisibleKey ||
        fLoop->addEventSource(fGate)!=kIOReturnSuccess) goto fail;
    fGateAdded=true;
    if (fLoop->addEventSource(fTimer)!=kIOReturnSuccess) goto fail;
    fTimerAdded=true;
    if (fLoop->addEventSource(fWakeTimer)!=kIOReturnSuccess) goto fail;
    fWakeTimerAdded=true;
    fDiagnosticEnabled=getProperty("HIDDiagnosticInputEnabled")==kOSBooleanTrue;
    fDiagnosticTimer=IOTimerEventSource::timerEventSource(this,diagnosticStep);
    if (!fDiagnosticTimer || fLoop->addEventSource(fDiagnosticTimer)!=kIOReturnSuccess) goto fail;
    fDiagnosticTimerAdded=true;
    stage = "irq-registration";
    fIRQ=IOInterruptEventSource::interruptEventSource(this,interrupt,provider,0);
    if (fIRQ) fIRQ->disable();
    if (!fIRQ || fLoop->addEventSource(fIRQ)!=kIOReturnSuccess) goto fail;
    fIRQAdded=true;fIRQ->disable();
    stage = "rmi-enumeration";
    {
        const auto result=fSensor.initialize();
        IOLog("SONY_TOUCH_HID_RMI result=%u product=%s\n",unsigned(result),fSensor.product);
        if (result!=RMI4::Result::Success || strcmp(fSensor.product,"PLG1163-C1") || fSensor.maxX!=2159 || fSensor.maxY!=3839 || fSensor.contactCount()!=10) goto fail;
    }
    fConfigured=true;fMaxX=fSensor.maxX;fMaxY=fSensor.maxY;
    {
        RMI4::Frame neutral;
        TouchHID::report(neutral,fMaxX,fMaxY,fTransform,0,fLast);
    }
    fOfflinePublished=false;
    fLastErrorPublished=0;
    setProperty("Built-In",true);
    // Native AppleMultitouchHIDService publishes both the generic Built-In
    // transport flag and the multitouch-specific identity used by BackBoard's
    // service wrappers.
    setProperty("MT Built-In",true);
    setProperty("HIDDefaultBehavior","");
    setProperty("DisplayIntegrated",true);
    setProperty("DigitizerCollectionDispatch",true);
    setProperty("HIDInputReportBytes",TouchHID::ReportBytes,32);
    setProperty("HIDInputOffline",false);
    setProperty("RMILastError",uint64_t(0),32);
    setProperty("TouchTapWakePulses",uint64_t(0),64);
    setProperty("RMIProductID",fSensor.product);
    setProperty("RMIFunction",fSensor.function(),32);
    setProperty("RMIMaxContacts",fSensor.contactCount(),32);
    setProperty("RMIMaxX",fMaxX,32);setProperty("RMIMaxY",fMaxY,32);
    setProperty("RMIDataAddress",fSensor.reportDataAddress(),32);
    return true;
fail:
    IOLog("SONY_TOUCH_HID_FAIL stage=%s\n",stage);
    cleanup();return false;
}
bool SonyRMIHID::start(IOService *provider) {
    IOLog("SONY_TOUCH_HID_START provider=%s\n",provider->getName());
    UInt32 trace=0;PE_parse_boot_argn("input-report-trace",&trace,sizeof(trace));
    fTrace=trace!=0 || getProperty("TouchReportTrace")==kOSBooleanTrue;
    // Native HID caches getWorkLoop before handleStart. Publish the same loop
    // before super::start so report delivery and our gate cannot invert locks.
    if (fLoop) {
        IOLog("SONY_TOUCH_HID_START_FAIL stage=existing-workloop\n");
        return false;
    }
    fLoop=IOWorkLoop::workLoop();
    if (!fLoop) {
        IOLog("SONY_TOUCH_HID_START_FAIL stage=alloc-workloop\n");
        return false;
    }
    if (!super::start(provider)) {
        IOLog("SONY_TOUCH_HID_START_FAIL stage=hid-super\n");
        cleanup();
        return false;
    }
    fHIDReady=true;
    IOPMPowerState states[2]{};
    states[0].version=states[1].version=1;
    // Firmware retains shared panel/touch rails in both states.
    states[0].inputPowerRequirement=states[0].outputPowerCharacter=kIOPMPowerOn;
    states[1].inputPowerRequirement=states[1].outputPowerCharacter=kIOPMPowerOn;
    states[1].capabilityFlags=kIOPMDeviceUsable;
    PMinit();fPM=true;provider->joinPMtree(this);
    if (registerPowerDriver(this,states,2)!=kIOReturnSuccess) {
        cleanup();
        super::stop(provider);
        return false;
    }
    if (fGate->runAction(power,reinterpret_cast<void *>(1))!=kIOReturnSuccess) {
        cleanup();
        super::stop(provider);
        return false;
    }
    if (auto *wake=SonyTapWakeHID::withWorkLoop(fLoop)) {
        // Attach to provider (GenericI2CDevice) as a sibling of SonyRMIHID after
        // power registration/activation succeed so error paths never leak fWakeHID,
        // and SonyTouchEdgeBridge::attach(this) exclusively sees the digitizer child.
        if (wake->attach(provider)) {
            if (wake->start(provider)) {
                wake->registerService();
                fWakeHID=wake;
            } else {
                wake->detach(provider);
                wake->release();
            }
        } else {
            wake->release();
        }
    }
    changePowerStateTo(1);
    registerService();
    registerTouchControlNode();
    IOLog("SonyRMIHID: %s F%02x, %u contacts, native HID ready\n",fSensor.product,fSensor.function(),fSensor.contactCount());
    return true;
}
bool SonyRMIHID::emit(const RMI4::Frame &frame) {
    if(!fEdgeBridge && (++fEdgeAttempts<=128 || !(fEdgeAttempts&63))) {
        fEdgeBridge=SonyTouchEdgeBridge::attach(this);
        if(fEdgeBridge)setProperty("SonyNativeEdgeEvents",true);
    }
    uint64_t ticks,ns;clock_get_uptime(&ticks);absolutetime_to_nanoseconds(ticks,&ns);
    uint8_t bytes[TouchHID::ReportBytes];
    if (!TouchHID::report(frame,fMaxX,fMaxY,fTransform,ns,bytes) ||
        fBuffer->writeBytes(0,bytes,sizeof(bytes))!=sizeof(bytes) ||
        handleReport(fBuffer,kIOHIDReportTypeInput,0)!=kIOReturnSuccess) return false;
    recordMetrics(frame,ns);
    ++fInputReports;
    unsigned contacts=0;for(const auto &contact:frame.contacts)contacts+=contact.active;
    const bool contactsChanged=(contacts!=fLastContacts);
    if(fDiagnosticActive) setProperty("TouchDiagnosticReports",++fDiagnosticReports,64);
    if(contacts && !fDiagnosticActive){
        ++fActiveFrames;
        if (fTrace) {
            setProperty("TouchActiveFrames",fActiveFrames,64);
            // Raw registry snapshots allocate OSData objects; skip when input-report-trace=0.
            if(!fLastContacts || !(fActiveFrames & 31)) {
                auto *hid=OSData::withBytes(bytes,sizeof(bytes));
                auto *raw=OSData::withBytes(fSensor.lastRaw,fSensor.lastRawLength);
                if(hid && raw) {
                    setProperty("TouchLastActiveHID",hid);
                    setProperty("TouchLastActiveRMI",raw);
                    setProperty("TouchLastActiveSnapshotReport",fInputReports,64);
                }
                if(hid)hid->release();
                if(raw)raw->release();
            }
        }
    }
    if(!fDiagnosticActive && contacts && !fLastContacts)setProperty("TouchDownTransitions",++fDownTransitions,64);
    if(!fDiagnosticActive && !contacts && fLastContacts)setProperty("TouchUpTransitions",++fUpTransitions,64);
    if (fTrace || contactsChanged || fInputReports==1) {
        setProperty("TouchInputReports",fInputReports,64);
        if (!fDiagnosticActive && contactsChanged) setProperty("TouchActiveFrames",fActiveFrames,64);
        setProperty("TouchContacts",contacts,32);
    }
    if (fTrace && contactsChanged) kprintf("SonyRMIHID: HID contacts=%u reports=%llu\n",contacts,fInputReports);
    fLastContacts=contacts;
    memcpy(fLast,bytes,sizeof(bytes));return true;
}
void SonyRMIHID::sample(bool fromIRQ) {
    if (fStopping || !fHIDReady || fDiagnosticActive) return;
    if (!fTouchCtlNode && fRunning) registerTouchControlNode();
    fIRQ->disable();
    RMI4::Frame frame;
    if (fDelivery.releasing()) {
        fMetricSource=fMetricReleaseSource;
        if (!fDelivery.send(frame,[this](const RMI4::Frame &value){return emit(value);})) {
            fTimer->setTimeoutMS(20);return;
        }
        if (!fRunning) return;
    }
    if (!fRunning) return;
    if (!fConfigured) {
        if (++fRecoveries>10) {
            fRunning=false;
            if (!fOfflinePublished) { setProperty("HIDInputOffline",true); fOfflinePublished=true; }
            return;
        }
        setProperty("RMIRecoveryAttempts",fRecoveries,32);
        if (fSensor.initialize()!=RMI4::Result::Success) { fTimer->setTimeoutMS(IdleWatchdogMS);return; }
        fConfigured=true;fMaxX=fSensor.maxX;fMaxY=fSensor.maxY;
    }
    fMetricSource=fromIRQ ? SonyTouchMetrics::Source::IRQ : SonyTouchMetrics::Source::Watchdog;
    if(!fromIRQ)fMetricIRQNs=0;
    ++fMetricSequence;fMetricReadBegin=SonyTouchNowNs();
    const auto result=fSensor.sample(frame);
    fMetricReadEnd=SonyTouchNowNs();
    if (fTrace && (fMetricSequence<=4 || !(fMetricSequence&31))) {
        IOLog("SONY_TOUCH_SENSOR seq=%llu irq_callbacks=%llu source=%s result=%u f01=%02x f01_irq=%02x f12_attention=%04x bytes=%u\n",
            fMetricSequence,fHardwareIRQCallbacks,fromIRQ ? "hardware_irq" : "watchdog",
            unsigned(result),unsigned(fSensor.lastStatus[0]),unsigned(fSensor.lastStatus[1]),
            unsigned(fSensor.lastAttention),fSensor.lastRawLength);
    }
    if(fTrace){
        auto *raw=OSData::withBytes(fSensor.lastRaw,fSensor.lastRawLength);
        auto *status=OSData::withBytes(fSensor.lastStatus,sizeof(fSensor.lastStatus));
        if(raw){setProperty("RMILastRawFrame",raw);raw->release();}
        if(status){setProperty("RMILastStatus",status);status->release();}
    }
    if (result!=RMI4::Result::Success) {
        const unsigned errCode=static_cast<unsigned>(result);
        if (fLastErrorPublished!=errCode) {
            setProperty("RMILastError",errCode,32);
            fLastErrorPublished=errCode;
        }
        if (++fErrors<3 && result!=RMI4::Result::Reset && result!=RMI4::Result::Bootloader) {
            fTimer->setTimeoutMS(20);return;
        }
        fMetricSource=fMetricReleaseSource=SonyTouchMetrics::Source::ErrorRelease;
        // Release accepted fingers before any reprobe, including firmware reset.
        fDelivery.release();
        fDelivery.send(frame,[this](const RMI4::Frame &value){return emit(value);});
        if (result==RMI4::Result::Reset || result==RMI4::Result::Bootloader) fSensor.deviceReset();
        else fSensor.restore();
        fConfigured=false;
        if (!fOfflinePublished) { setProperty("HIDInputOffline",true); fOfflinePublished=true; }
        fTimer->setTimeoutMS(IdleWatchdogMS);return;
    }
    fErrors=0;fRecoveries=0;
    if (fOfflinePublished) { setProperty("HIDInputOffline",false); fOfflinePublished=false; }
    if (fLastErrorPublished) { setProperty("RMILastError",uint64_t(0),32); fLastErrorPublished=0; }

    unsigned rawContacts=0;
    for (const auto &contact:frame.contacts) rawContacts+=contact.active;
    const uint64_t sampleNowNs=SonyTouchNowNs();
    const bool blanked=isDisplayBlanked();
    const auto wakeAction=fTapWake.onSample(blanked,rawContacts!=0,fDelivery.held(),sampleNowNs);

    if (wakeAction.sendWakeReport) {
        const bool delivered=fWakeHID && fWakeHID->sendReport(wakeAction.wakeReportValue);
        fTapWake.commitWakeReport(wakeAction.wakeReportValue,delivered,sampleNowNs);
        if (wakeAction.wakeReportValue==1 && delivered) {
            setProperty("TouchTapWakePulses",fTapWake.wakePulses(),64);
            IOLog("SONY_TOUCH_TAP_WAKE count=%llu debounced=%llu contacts=%u\n",
                  static_cast<unsigned long long>(fTapWake.wakePulses()),
                  static_cast<unsigned long long>(fTapWake.debouncedTaps()),rawContacts);
            if (fWakeTimer && wakeAction.scheduleReleaseMs)
                fWakeTimer->setTimeoutMS(wakeAction.scheduleReleaseMs);
        } else if (wakeAction.wakeReportValue==0 && !delivered && fWakeTimer) {
            fWakeTimer->setTimeoutMS(20);
        }
    }

    if (wakeAction.releaseDigitizerOnce) {
        RMI4::Frame neutral;
        fMetricSource=fMetricReleaseSource=SonyTouchMetrics::Source::PowerRelease;
        fDelivery.release();
        if (!fDelivery.send(neutral,[this](const RMI4::Frame &value){return emit(value);})) {
            fTimer->setTimeoutMS(20);return;
        }
    }

    const auto reportsBefore = fInputReports;
    if (wakeAction.forwardDigitizer) {
        if (!fDelivery.send(frame,[this](const RMI4::Frame &value){return emit(value);})) {
            fTimer->setTimeoutMS(20);return;
        }
    }
    if (fromIRQ && fInputReports != reportsBefore) {
        ++fHardwareIRQReports;
        if (fTrace && (fHardwareIRQReports <= 16 || !(fHardwareIRQReports & (fHardwareIRQReports - 1)))) {
            IOLog("SonyRMIHID: GPIO125 report irq_callbacks=%llu irq_reports=%llu contacts=%u\n",
                fHardwareIRQCallbacks, fHardwareIRQReports, fLastContacts);
        }
    }
    // Falling-edge IRQ plus a 60 ms held-finger watchdog reset on each real IRQ.
    fIRQ->enable();fTimer->setTimeoutMS(fDelivery.held() ? HeldWatchdogMS : IdleWatchdogMS);
}
void SonyRMIHID::interrupt(OSObject *owner,IOInterruptEventSource *,int) {
    auto *self = static_cast<SonyRMIHID *>(owner);
    ++self->fHardwareIRQCallbacks;
    self->fMetricIRQNs=SonyTouchNowNs();
    if (self->fTrace && self->fHardwareIRQCallbacks == 1) {
        IOLog("SonyRMIHID: GPIO125 interrupt callback observed\n");
    }
    self->sample(true);
}
void SonyRMIHID::timer(OSObject *owner,IOTimerEventSource *) { static_cast<SonyRMIHID *>(owner)->sample(); }
void SonyRMIHID::wakeTimerAction(OSObject *owner,IOTimerEventSource *) { static_cast<SonyRMIHID *>(owner)->handleWakeTimer(); }
IOReturn SonyRMIHID::setProperties(OSObject *object) {
    auto *properties=OSDynamicCast(OSDictionary,object);
    if (!properties || !properties->getObject("TouchDiagnosticTap")) return super::setProperties(object);
    auto *data=OSDynamicCast(OSData,properties->getObject("TouchDiagnosticTap"));
    if (properties->getCount()!=1 || !data || data->getLength()!=7) return kIOReturnBadArgument;
    if (IOUserClient::clientHasPrivilege(current_task(),kIOClientPrivilegeAdministrator)!=kIOReturnSuccess) return kIOReturnNotPrivileged;
    if (!fDiagnosticEnabled) return kIOReturnUnsupported;
    return fGateAdded ? fGate->runAction(diagnosticTap,const_cast<void *>(data->getBytesNoCopy())) : kIOReturnNotReady;
}
IOReturn SonyRMIHID::diagnosticTap(OSObject *owner,void *request,void *,void *,void *) {
    auto *s=static_cast<SonyRMIHID *>(owner);auto *p=static_cast<uint8_t *>(request);
    if (!s->fRunning || !s->fHIDReady || !s->fConfigured || !s->fDiagnosticTimerAdded) return kIOReturnNotReady;
    if (s->fDiagnosticActive || s->fDelivery.held() || s->fDelivery.releasing()) return kIOReturnBusy;
    if (RMI4::le16(p)>32767 || RMI4::le16(p+2)>32767) return kIOReturnBadArgument;
    RMI4::Frame physical;
    if (s->fSensor.sample(physical)!=RMI4::Result::Success) return kIOReturnIOError;
    for (const auto &c:physical.contacts) if (c.active) return kIOReturnBusy;
    RMI4::Frame frame;auto &c=frame.contacts[0];c.active=true;
    c.x=uint32_t(RMI4::le16(p))*s->fMaxX/32767;c.y=uint32_t(RMI4::le16(p+2))*s->fMaxY/32767;
    c.pressure=p[4];c.width=p[5];c.height=p[6];
    s->fDiagnosticActive=true;s->fIRQ->disable();s->fTimer->cancelTimeout();
    if (!s->fDelivery.send(frame,[s](const RMI4::Frame &value){return s->emit(value);})) {
        s->fDiagnosticActive=false;s->sample();return kIOReturnIOError;
    }
    s->setProperty("TouchDiagnosticPulses",++s->fDiagnosticPulses,64);
    s->setProperty("TouchDiagnosticLastReleased",false);
    s->fDiagnosticTimer->setTimeoutMS(120);
    return kIOReturnSuccess;
}
void SonyRMIHID::diagnosticRelease(OSObject *owner,IOTimerEventSource *) {
    auto *s=static_cast<SonyRMIHID *>(owner);RMI4::Frame neutral;
    s->fDelivery.release();
    const bool released=s->fDelivery.send(neutral,[s](const RMI4::Frame &value){return s->emit(value);});
    s->setProperty("TouchDiagnosticLastReleased",released);
    if (!released) { s->fDiagnosticTimer->setTimeoutMS(20);return; }
    s->fSynthGesture={};
    s->fDiagnosticActive=false;s->sample();
}
IOReturn SonyRMIHID::power(OSObject *owner,void *state,void *,void *,void *) {
    auto *self=static_cast<SonyRMIHID *>(owner);
    if (state==reinterpret_cast<void *>(2)) {
        self->fRunning=false;
        if (self->fIRQ) self->fIRQ->disable();
        if (self->fTimer) self->fTimer->cancelTimeout();
        if (self->fWakeTimer) self->fWakeTimer->cancelTimeout();
        self->fStopping=true;
        self->fHIDReady=false;
        self->fSensor.restore();
        self->fConfigured=false;
    } else if (state) {
        if (self->fRunning || self->fStopping) return kIOReturnSuccess;
        self->fRunning=true;self->fErrors=self->fRecoveries=0;self->sample();
    } else {
        if (self->fDiagnosticTimer) self->fDiagnosticTimer->cancelTimeout();
        if (self->fWakeTimer) self->fWakeTimer->cancelTimeout();
        if (self->fTapWake.onStopOrPowerOff() && self->fWakeHID) self->fWakeHID->sendReport(0);
        self->fSynthGesture={};
        self->fDiagnosticActive=false;
        self->fRunning=false;self->fIRQ->disable();self->fTimer->cancelTimeout();
        self->fMetricSource=self->fMetricReleaseSource=self->fMetricStopping ?
            SonyTouchMetrics::Source::StopRelease : SonyTouchMetrics::Source::PowerRelease;
        self->fDelivery.release();self->sample();self->publishMetrics();
    }
    return kIOReturnSuccess;
}
IOReturn SonyRMIHID::setPowerState(unsigned long state,IOService *) {
    if (state>1) return kIOPMNoSuchState;
    if (fGateAdded) fGate->runAction(power,reinterpret_cast<void *>(state));
    return IOPMAckImplied;
}
IOReturn SonyRMIHID::snapshot(OSObject *owner,void *out,void *,void *,void *) {
    memcpy(out,static_cast<SonyRMIHID *>(owner)->fLast,TouchHID::ReportBytes);
    return kIOReturnSuccess;
}
IOReturn SonyRMIHID::getReport(IOMemoryDescriptor *out,IOHIDReportType type,IOOptionBits options) {
    if (!out) return kIOReturnBadArgument;
    if (type==kIOHIDReportTypeFeature && (options&255)==TouchHID::FeatureID) {
        const uint8_t feature[]={TouchHID::FeatureID,RMI4::MaxContacts};
        return out->getLength()>=sizeof(feature) && out->writeBytes(0,feature,sizeof(feature))==sizeof(feature) ? kIOReturnSuccess : kIOReturnBadArgument;
    }
    if (type!=kIOHIDReportTypeInput || (options&255)!=TouchHID::InputID) return kIOReturnUnsupported;
    if (!fGateAdded) return kIOReturnNotReady;
    if (out->getLength()<TouchHID::ReportBytes) return kIOReturnBadArgument;
    uint8_t report[TouchHID::ReportBytes];
    IOReturn result=fGate->runAction(snapshot,report);
    return result!=kIOReturnSuccess ? result : out->writeBytes(0,report,sizeof(report))==sizeof(report) ? kIOReturnSuccess : kIOReturnIOError;
}
IOReturn SonyRMIHID::newReportDescriptor(IOMemoryDescriptor **out) const {
    if (!out) return kIOReturnBadArgument;
    uint8_t descriptor[TouchHID::DescriptorBytes];
    unsigned length=TouchHID::descriptor(descriptor,sizeof(descriptor));
    *out=length ? IOBufferMemoryDescriptor::withBytes(descriptor,length,kIODirectionOutIn) : nullptr;
    IOLog("SONY_TOUCH_HID_DESCRIPTOR bytes=%u mapped_candidate=%u\n",length,*out ? 1u : 0u);
    return *out ? kIOReturnSuccess : kIOReturnNoMemory;
}
IOWorkLoop *SonyRMIHID::getWorkLoop() const {
    if (!fHIDReady) IOLog("SONY_TOUCH_HID_WORKLOOP allocated=%u\n",fLoop ? 1u : 0u);
    return fLoop;
}
OSString *SonyRMIHID::newTransportString() const { return OSString::withCString("I2C"); }
OSString *SonyRMIHID::newManufacturerString() const { return OSString::withCString("Synaptics"); }
OSString *SonyRMIHID::newProductString() const { return OSString::withCString("Sony XZ Premium Touchscreen"); }
OSNumber *SonyRMIHID::newPrimaryUsageNumber() const { return OSNumber::withNumber(4,32); }
OSNumber *SonyRMIHID::newPrimaryUsagePageNumber() const { return OSNumber::withNumber(13,32); }
void SonyRMIHID::stop(IOService *provider) {
    unregisterTouchControlNode();
    fMetricStopping=true;
    if (fGateAdded) fGate->runAction(power,nullptr);
    if (fWakeHID) {
        fWakeHID->quiesce();
        fWakeHID->terminate(kIOServiceSynchronous);
        OSSafeReleaseNULL(fWakeHID);
    }
    super::stop(provider);
}
void SonyRMIHID::handleStop(IOService *provider) { cleanup();super::handleStop(provider); }
void SonyRMIHID::cleanup() {
    unregisterTouchControlNode();
    SonyTouchEdgeBridge::detach(fEdgeBridge);
    if (fWakeHID) {
        fWakeHID->quiesce();
        fWakeHID->terminate(kIOServiceSynchronous);
        OSSafeReleaseNULL(fWakeHID);
    }
    if (fPM) { PMstop();fPM=false; }
    // stop() releases contacts while native HID still accepts reports.
    // Teardown only cancels sources/restores registers, under the same gate.
    if (fGateAdded) fGate->runAction(power,reinterpret_cast<void *>(2));
    else { fStopping=true;fHIDReady=false; }
    if (fTimer) fTimer->cancelTimeout();
    if (fWakeTimer) fWakeTimer->cancelTimeout();
    if (fDiagnosticTimer) fDiagnosticTimer->cancelTimeout();
    if (fIRQ) fIRQ->disable();
    if (fIRQAdded) { fLoop->removeEventSource(fIRQ);fIRQAdded=false; }
    if (fTimerAdded) { fLoop->removeEventSource(fTimer);fTimerAdded=false; }
    if (fWakeTimerAdded) { fLoop->removeEventSource(fWakeTimer);fWakeTimerAdded=false; }
    if (fDiagnosticTimerAdded) { fLoop->removeEventSource(fDiagnosticTimer);fDiagnosticTimerAdded=false; }
    if (fGateAdded) { fLoop->removeEventSource(fGate);fGateAdded=false; }
    if (fOpen) { fSensor.restore();fConfigured=false; }
    if (fOpen) { fDevice->close(this);fOpen=false; }
    OSSafeReleaseNULL(fIRQ);OSSafeReleaseNULL(fTimer);OSSafeReleaseNULL(fWakeTimer);OSSafeReleaseNULL(fGate);
    OSSafeReleaseNULL(fDiagnosticTimer);
    OSSafeReleaseNULL(fBuffer);
    OSSafeReleaseNULL(fDisplayService);
    OSSafeReleaseNULL(fDisplayVisibleKey);
}
void SonyRMIHID::free() {
    cleanup();auto *loop=fLoop;super::free();if(loop)loop->release();
}

static SonyRMIHID *gSonyTouchCtlInstance = nullptr;
static volatile uint32_t gSonyTouchCtlWriters = 0;

static const struct cdevsw gSonyTouchCtlCdevsw = {
    SonyRMIHID::sonyTouchCtlOpen,
    SonyRMIHID::sonyTouchCtlClose,
    eno_rdwrt,
    SonyRMIHID::sonyTouchCtlWrite,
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

void SonyRMIHID::diagnosticStep(OSObject *owner, IOTimerEventSource *timerSrc) {
    auto *s = static_cast<SonyRMIHID *>(owner);
    if (s->fSynthGesture.kind == SonyTouchControl::SyntheticGesture::Swipe &&
        s->fSynthGesture.curStep + 1u < s->fSynthGesture.steps &&
        s->fRunning && s->fHIDReady && s->fConfigured) {
        ++s->fSynthGesture.curStep;
        uint16_t sx = 0, sy = 0;
        SonyTouchControl::interpolateToSensor(s->fSynthGesture, s->fSynthGesture.curStep, s->fMaxX, s->fMaxY, sx, sy);
        RMI4::Frame frame;
        auto &c = frame.contacts[0];
        c.active = true;
        c.x = sx;
        c.y = sy;
        c.pressure = s->fSynthGesture.pressure;
        c.width = s->fSynthGesture.width;
        c.height = s->fSynthGesture.height;
        if (s->fDelivery.send(frame, [s](const RMI4::Frame &value) { return s->emit(value); })) {
            s->fDiagnosticTimer->setTimeoutMS(s->fSynthGesture.stepMs);
            return;
        }
    }
    s->fSynthGesture = {};
    diagnosticRelease(owner, timerSrc);
}

IOReturn SonyRMIHID::diagnosticCtlAction(OSObject *owner, void *arg, void *, void *, void *) {
    auto *s = static_cast<SonyRMIHID *>(owner);
    auto *g = static_cast<const SonyTouchControl::SyntheticGesture *>(arg);
    if (!g || g->kind == SonyTouchControl::SyntheticGesture::None) return kIOReturnBadArgument;
    if (!s->fRunning || !s->fHIDReady || !s->fConfigured || !s->fDiagnosticTimerAdded) return kIOReturnNotReady;
    if (s->fDiagnosticActive || s->fDelivery.held() || s->fDelivery.releasing()) return kIOReturnBusy;
    RMI4::Frame physical;
    if (s->fSensor.sample(physical) != RMI4::Result::Success) return kIOReturnIOError;
    for (const auto &c : physical.contacts) if (c.active) return kIOReturnBusy;
    s->fSynthGesture = *g;
    s->fSynthGesture.curStep = 0;
    uint16_t sx = 0, sy = 0;
    SonyTouchControl::interpolateToSensor(s->fSynthGesture, 0u, s->fMaxX, s->fMaxY, sx, sy);
    RMI4::Frame frame;
    auto &c = frame.contacts[0];
    c.active = true;
    c.x = sx;
    c.y = sy;
    c.pressure = s->fSynthGesture.pressure;
    c.width = s->fSynthGesture.width;
    c.height = s->fSynthGesture.height;
    s->fDiagnosticActive = true;
    s->fIRQ->disable();
    s->fTimer->cancelTimeout();
    if (!s->fDelivery.send(frame, [s](const RMI4::Frame &value) { return s->emit(value); })) {
        s->fSynthGesture = {};
        s->fDiagnosticActive = false;
        s->sample();
        return kIOReturnIOError;
    }
    s->setProperty("TouchDiagnosticPulses", ++s->fDiagnosticPulses, 64);
    s->setProperty("TouchDiagnosticLastReleased", false);
    IOLog("SONY_TOUCH_SYNTHETIC kind=%s physical_input=0 x0=%u y0=%u x1=%u y1=%u steps=%u step_ms=%u\n",
        g->kind == SonyTouchControl::SyntheticGesture::Tap ? "tap" : "swipe",
        g->x0, g->y0, g->x1, g->y1, g->steps, g->stepMs);
    s->fDiagnosticTimer->setTimeoutMS(s->fSynthGesture.stepMs);
    return kIOReturnSuccess;
}

int SonyRMIHID::sonyTouchCtlOpen(dev_t, int, int, struct proc *) {
    if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
    return 0;
}

int SonyRMIHID::sonyTouchCtlClose(dev_t, int, int, struct proc *) {
    return 0;
}

int SonyRMIHID::sonyTouchCtlWrite(dev_t, struct uio *uio, int) {
    if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
    if (!uio) return EINVAL;
    const user_ssize_t resid = uio_resid(uio);
    if (resid <= 0 || resid > 96) return EINVAL;
    char buf[97]{};
    const int n = int(resid);
    const int err = uiomove(buf, n, uio);
    if (err) return err;
    buf[n] = '\0';
    SonyTouchControl::SyntheticGesture g{};
    if (!SonyTouchControl::parseTouchControlCommand(buf, size_t(n), g)) return EINVAL;
    __atomic_add_fetch(&gSonyTouchCtlWriters, 1u, __ATOMIC_ACQ_REL);
    auto *inst = __atomic_load_n(&gSonyTouchCtlInstance, __ATOMIC_ACQUIRE);
    if (inst) inst->retain();
    IOReturn ret = kIOReturnNotReady;
    if (inst && inst->fGateAdded && inst->fGate) {
        ret = inst->fGate->runAction(diagnosticCtlAction, &g);
    }
    if (inst) inst->release();
    __atomic_sub_fetch(&gSonyTouchCtlWriters, 1u, __ATOMIC_ACQ_REL);
    if (ret == kIOReturnSuccess) return 0;
    if (ret == kIOReturnBadArgument) return EINVAL;
    if (ret == kIOReturnBusy) return EBUSY;
    return ENODEV;
}

void SonyRMIHID::registerTouchControlNode() {
    if (fTouchCtlNode) return;
    __atomic_store_n(&gSonyTouchCtlInstance, this, __ATOMIC_RELEASE);
    if (fTouchCtlMajor < 0) {
        const int major = cdevsw_add(-1, &gSonyTouchCtlCdevsw);
        if (major < 0) {
            __atomic_store_n(&gSonyTouchCtlInstance, nullptr, __ATOMIC_RELEASE);
            IOLog("SONY_TOUCH_CTL_FAIL stage=cdevsw_add\n");
            return;
        }
        fTouchCtlMajor = major;
    }
    void *node = devfs_make_node(makedev(uint32_t(fTouchCtlMajor), 0u), DEVFS_CHAR, 0, 0, 0600, "sony_touch_ctl");
    if (!node) {
        if (!fTouchCtlDeferredLogged) {
            fTouchCtlDeferredLogged = true;
            IOLog("SONY_TOUCH_CTL_DEFERRED major=%d reason=devfs_not_ready\n", fTouchCtlMajor);
        }
        return;
    }
    fTouchCtlNode = node;
    fTouchCtlDeferredLogged = false;
    IOLog("SONY_TOUCH_CTL_READY major=%d mode=0600\n", fTouchCtlMajor);
}

void SonyRMIHID::unregisterTouchControlNode() {
    __atomic_store_n(&gSonyTouchCtlInstance, nullptr, __ATOMIC_RELEASE);
    if (fTouchCtlNode) {
        devfs_remove(fTouchCtlNode);
        fTouchCtlNode = nullptr;
    }
    if (fTouchCtlMajor >= 0) {
        cdevsw_remove(fTouchCtlMajor, &gSonyTouchCtlCdevsw);
        fTouchCtlMajor = -1;
    }
    while (__atomic_load_n(&gSonyTouchCtlWriters, __ATOMIC_ACQUIRE) != 0u) {
        IOSleep(1);
    }
}
