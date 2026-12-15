// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <GenericI2C.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSSymbol.h>
#include "TouchHID.h"
#include "SonyTouchMetrics.h"
#include "SonyTapWake.h"
#include "SonyTouchControl.h"

namespace SonyTouchEdgeBridge { struct Context; }

class SonyTapWakeHID : public IOHIDDevice {
    OSDeclareDefaultStructors(SonyTapWakeHID);
    IOWorkLoop *fLoop=nullptr;
    IOBufferMemoryDescriptor *fReportBuffer=nullptr;
    bool fReady=false,fStopped=false;
    uint8_t fLastReport=0;
public:
    static SonyTapWakeHID *withWorkLoop(IOWorkLoop *);
    void quiesce();
    bool sendReport(uint8_t);
    bool start(IOService *) APPLE_KEXT_OVERRIDE;
    void stop(IOService *) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    bool handleStart(IOService *) APPLE_KEXT_OVERRIDE;
    void handleStop(IOService *) APPLE_KEXT_OVERRIDE;
    IOWorkLoop *getWorkLoop() const APPLE_KEXT_OVERRIDE;
    OSString *newTransportString() const APPLE_KEXT_OVERRIDE;
    OSString *newManufacturerString() const APPLE_KEXT_OVERRIDE;
    OSString *newProductString() const APPLE_KEXT_OVERRIDE;
    OSNumber *newPrimaryUsageNumber() const APPLE_KEXT_OVERRIDE;
    OSNumber *newPrimaryUsagePageNumber() const APPLE_KEXT_OVERRIDE;
    IOReturn newReportDescriptor(IOMemoryDescriptor **) const APPLE_KEXT_OVERRIDE;
    IOReturn getReport(IOMemoryDescriptor *,IOHIDReportType,IOOptionBits) APPLE_KEXT_OVERRIDE;
};

class SonyRMIHID : public IOHIDDevice {
    static constexpr unsigned HeldWatchdogMS=60,IdleWatchdogMS=1000;
    SonyTouchEdgeBridge::Context *fEdgeBridge=nullptr;
    unsigned fEdgeAttempts=0;
    OSDeclareDefaultStructors(SonyRMIHID);
    GenericI2CDevice *fDevice = nullptr;
    struct Transport {
        GenericI2CDevice *device=nullptr;
        IOService *owner=nullptr;
        bool select(uint16_t);
        bool read(uint16_t,uint8_t *,size_t);
        bool write(uint16_t,const uint8_t *,size_t);
        void delayMS(unsigned);
    } fTransport;
    RMI4::Device<Transport> fSensor{fTransport};
    TouchHID::Transform fTransform;
    TouchHID::Delivery fDelivery;
    SonyTapWake::Machine fTapWake;
    SonyTapWakeHID *fWakeHID=nullptr;
    IOService *fDisplayService=nullptr;
    const OSSymbol *fDisplayVisibleKey=nullptr;
    unsigned fDisplayLookupAttempts=0;
    IOWorkLoop *fLoop=nullptr;
    IOCommandGate *fGate=nullptr;
    IOInterruptEventSource *fIRQ=nullptr;
    IOTimerEventSource *fTimer=nullptr;
    IOTimerEventSource *fWakeTimer=nullptr;
    IOTimerEventSource *fDiagnosticTimer=nullptr;
    IOBufferMemoryDescriptor *fBuffer=nullptr;
    bool fOpen=false,fGateAdded=false,fIRQAdded=false,fTimerAdded=false,fWakeTimerAdded=false,fPM=false;
    bool fRunning=false,fConfigured=false,fStopping=false,fHIDReady=false,fTrace=false;
    bool fOfflinePublished=false;
    unsigned fLastErrorPublished=0;
    bool fDiagnosticEnabled=false,fDiagnosticActive=false,fDiagnosticTimerAdded=false;
    uint64_t fDiagnosticPulses=0,fDiagnosticReports=0;
    SonyTouchControl::SyntheticGesture fSynthGesture{};
    int fTouchCtlMajor=-1;
    void *fTouchCtlNode=nullptr;
    bool fTouchCtlDeferredLogged=false;
    unsigned fErrors=0,fRecoveries=0,fLastContacts=0;
    uint64_t fInputReports=0;
    uint64_t fHardwareIRQCallbacks=0,fHardwareIRQReports=0;
    uint64_t fActiveFrames=0,fDownTransitions=0,fUpTransitions=0;
    uint16_t fMaxX=0,fMaxY=0;
    uint8_t fLast[TouchHID::ReportBytes]{};
    static void interrupt(OSObject *,IOInterruptEventSource *,int);
    static void timer(OSObject *,IOTimerEventSource *);
    static void wakeTimerAction(OSObject *,IOTimerEventSource *);
    static IOReturn power(OSObject *,void *,void *,void *,void *);
    static IOReturn snapshot(OSObject *,void *,void *,void *,void *);
    static IOReturn diagnosticTap(OSObject *,void *,void *,void *,void *);
    static IOReturn diagnosticCtlAction(OSObject *,void *,void *,void *,void *);
    static void diagnosticStep(OSObject *,IOTimerEventSource *);
    static void diagnosticRelease(OSObject *,IOTimerEventSource *);
    void registerTouchControlNode() __attribute__((noinline));
    void unregisterTouchControlNode() __attribute__((noinline));
    bool isDisplayBlanked();
    void handleWakeTimer();
    bool emit(const RMI4::Frame &);
    void sample(bool fromIRQ=false);
    void cleanup();
    SonyTouchMetrics::Session fMetrics;
    SonyTouchMetrics::Source fMetricSource=SonyTouchMetrics::Source::Watchdog;
    SonyTouchMetrics::Source fMetricReleaseSource=SonyTouchMetrics::Source::ErrorRelease;
    uint64_t fMetricIRQNs=0,fMetricReadBegin=0,fMetricReadEnd=0,fMetricSequence=0,fMetricLastSummary=0;
    bool fMetricStopping=false;
    void recordMetrics(const RMI4::Frame &,uint64_t);
    void publishMetrics();

public:
    bool start(IOService *) APPLE_KEXT_OVERRIDE;
    void stop(IOService *) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    bool handleStart(IOService *) APPLE_KEXT_OVERRIDE;
    void handleStop(IOService *) APPLE_KEXT_OVERRIDE;
    IOWorkLoop *getWorkLoop() const APPLE_KEXT_OVERRIDE;
    OSString *newTransportString() const APPLE_KEXT_OVERRIDE;
    OSString *newManufacturerString() const APPLE_KEXT_OVERRIDE;
    OSString *newProductString() const APPLE_KEXT_OVERRIDE;
    OSNumber *newPrimaryUsageNumber() const APPLE_KEXT_OVERRIDE;
    OSNumber *newPrimaryUsagePageNumber() const APPLE_KEXT_OVERRIDE;
    IOReturn newReportDescriptor(IOMemoryDescriptor **) const APPLE_KEXT_OVERRIDE;
    IOReturn getReport(IOMemoryDescriptor *,IOHIDReportType,IOOptionBits) APPLE_KEXT_OVERRIDE;
    IOReturn setProperties(OSObject *) APPLE_KEXT_OVERRIDE;
    IOReturn setPowerState(unsigned long,IOService *) APPLE_KEXT_OVERRIDE;
    static int sonyTouchCtlOpen(dev_t, int, int, struct proc *);
    static int sonyTouchCtlClose(dev_t, int, int, struct proc *);
    static int sonyTouchCtlWrite(dev_t, struct uio *, int);
};
