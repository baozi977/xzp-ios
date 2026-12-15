// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <IOKit/IOWatchdog.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include "SonyWatchdogAPI.h"
class QualcommWatchdogTimer : public IOWatchdog {
    OSDeclareDefaultStructors(QualcommWatchdogTimer);
    IOWorkLoop *fLoop=nullptr;
    IOTimerEventSource *fTimer=nullptr;
    bool fRunning=false,fOpened=false,fClaimed=false,fTimerAdded=false,fFrameworkStarted=false,fHardwareError=false;
    UInt64 fFeeds=0;
    static void tick(OSObject *,IOTimerEventSource *);
    void cleanup();
public:
    bool start(IOService *) APPLE_KEXT_OVERRIDE;
    void stop(IOService *) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    void systemWillShutdown(IOOptionBits) APPLE_KEXT_OVERRIDE;
    IOWorkLoop *getWorkLoop() const APPLE_KEXT_OVERRIDE {return fLoop;}
    IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **) APPLE_KEXT_OVERRIDE;
    void enableWatchdog() APPLE_KEXT_OVERRIDE;
    void disableWatchdog() APPLE_KEXT_OVERRIDE;
    void resetWatchdog() APPLE_KEXT_OVERRIDE;
};
