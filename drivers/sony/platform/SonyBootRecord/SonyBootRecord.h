/* SPDX-License-Identifier: MIT */
#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include "SonyBootRecordAPI.h"

class SonyBootRecord : public IOService {
    OSDeclareDefaultStructors(SonyBootRecord);
    IOLock *fLock = nullptr;
    SonyBootRecordSnapshot *fCommitted = nullptr, *fReadback = nullptr;
    bool fReady = false, fSuperStarted = false;
    bool publishSnapshot(const SonyBootRecordSnapshot &);
    void releaseLocal();
public:
    bool start(IOService *) APPLE_KEXT_OVERRIDE;
    void stop(IOService *) APPLE_KEXT_OVERRIDE;
    IOReturn setProperties(OSObject *) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
};
