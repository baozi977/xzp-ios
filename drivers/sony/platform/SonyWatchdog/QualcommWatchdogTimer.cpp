// SPDX-License-Identifier: BSD-2-Clause
// Native Apple watchdog policy; Sony's resident kernel owns hardware/return.
#include "QualcommWatchdogTimer.h"
#include <IOKit/IOMessage.h>
#include <IOKit/IOLib.h>
#define super IOWatchdog
OSDefineMetaClassAndStructors(QualcommWatchdogTimer,super);
bool QualcommWatchdogTimer::start(IOService *provider)
{
    if(!provider || !provider->metaCast("AppleARMIODevice"))return false;
    fOpened=provider->open(this);
    if(!fOpened)return false;
    fLoop=IOWorkLoop::workLoop();fTimer=IOTimerEventSource::timerEventSource(this,tick);
    if(!fLoop || !fTimer){cleanup();return false;}
    if(fLoop->addEventSource(fTimer)!=kIOReturnSuccess){cleanup();return false;}
    fTimerAdded=true;
    if(!sony_watchdog_claim()){cleanup();return false;}
    fClaimed=true;
    if(!super::start(provider,0,0)){cleanup();return false;}
    fFrameworkStarted=true;
    if(fHardwareError){stop(provider);return false;}
    setProperty("SonyWatchdogOwnership","resident-kernel-disabled-owner-lease");
    setProperty("WatchdogTimeoutSeconds",UInt64(31),32);
    setProperty("WatchdogFeedIntervalSeconds",UInt64(5),32);
    setProperty("SonyWatchdogClockContract","Sony-Lineage-watchdog_v2-WDT_HZ-32765");
    IOLog("SONY_WATCHDOG_NATIVE_START running=%u framework=1\n",fRunning);
    return true;
}
void QualcommWatchdogTimer::tick(OSObject *owner,IOTimerEventSource *timer)
{
    auto self=OSDynamicCast(QualcommWatchdogTimer,owner);
    if(!self || !self->fRunning || self->fHardwareError)return;
    self->checkForTimeout(); // Original watchdogd checkin/timeout policy.
    self->resetWatchdog();
    if(self->fRunning && !self->fHardwareError)timer->setTimeoutMS(5000);
}
void QualcommWatchdogTimer::enableWatchdog()
{
    if(fHardwareError || !socWatchdogEnabled())return;
    if(!sony_watchdog_arm(31)){fHardwareError=true;fRunning=false;return;}
    fRunning=true;setProperty("WatchdogEnabled",true);
    if(fTimer)fTimer->setTimeoutMS(5000);
    IOLog("SONY_WATCHDOG_ARM seconds=31\n");
}
void QualcommWatchdogTimer::resetWatchdog()
{
    if(!fRunning || fHardwareError)return;
    if(!sony_watchdog_feed()){fHardwareError=true;fRunning=false;return;}
    ++fFeeds;
    if(fFeeds==1 || !(fFeeds%6))IOLog("SONY_WATCHDOG_FEED count=%llu native_check_before_feed=1\n",fFeeds);
}
void QualcommWatchdogTimer::disableWatchdog()
{
    fRunning=false;if(fTimer)fTimer->cancelTimeout();
    uint32_t state[4];
    if(fClaimed && sony_watchdog_snapshot(state) && (state[3]&1) && !(state[3]&4) && !sony_watchdog_disable())fHardwareError=true;
    setProperty("WatchdogEnabled",false);
}
IOReturn QualcommWatchdogTimer::newUserClient(task_t task,void *security,UInt32 type,OSDictionary *properties,IOUserClient **client)
{
    IOReturn status=super::newUserClient(task,security,type,properties,client);
    IOLog("SONY_WATCHDOG_NATIVE_CLIENT type=%u status=%x\n",type,status);return status;
}
void QualcommWatchdogTimer::systemWillShutdown(IOOptionBits value)
{
    if(value==kIOMessageSystemWillPowerOff || value==kIOMessageSystemWillRestart)disableWatchdog();
    IOService::systemWillShutdown(value);
}
void QualcommWatchdogTimer::cleanup()
{
    disableWatchdog();
    if(fTimer && fLoop && fTimerAdded){fLoop->removeEventSource(fTimer);fTimerAdded=false;}
    OSSafeReleaseNULL(fTimer);OSSafeReleaseNULL(fLoop);
    uint32_t state[4];
    if(fClaimed && sony_watchdog_snapshot(state) && (state[3]&1) && !sony_watchdog_restore_for_return())fHardwareError=true;
    fClaimed=false;
    if(fOpened){getProvider()->close(this);fOpened=false;}
}
void QualcommWatchdogTimer::stop(IOService *provider)
{
    cleanup();if(fFrameworkStarted){IOService::stop(provider);fFrameworkStarted=false;}
}
void QualcommWatchdogTimer::free(){cleanup();super::free();}
