// SPDX-License-Identifier: MIT
#pragma once
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/IOLocks.h>
#include "VolatileImage.h"
static_assert(sizeof(IOBlockStorageDevice)==144,"22H374 IOStorageFamily ABI");
class SonyUFSImage : public IOBlockStorageDevice {
    OSDeclareDefaultStructors(SonyUFSImage);
    IOLock *readLock=nullptr;
    void *bounce=nullptr;
    uint32_t *cowMap=nullptr;
    uint8_t *cowChunks[16]={};
    XZVolatileImage cow;
    bool online=false,volatileMode=false,persistMode=false;
    uint64_t writes=0,mediaBlocks=3089408,mediaBytes=12654215168ULL;
public:
    bool start(IOService *) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    bool requestTerminate(IOService *,IOOptionBits) APPLE_KEXT_OVERRIDE;
    IOReturn doAsyncReadWrite(IOMemoryDescriptor *,UInt64,UInt64,IOStorageAttributes *,IOStorageCompletion *) APPLE_KEXT_OVERRIDE;
    IOReturn doSynchronize(UInt64,UInt64,IOStorageSynchronizeOptions) APPLE_KEXT_OVERRIDE;
    IOReturn doEjectMedia() APPLE_KEXT_OVERRIDE;
    IOReturn doFormatMedia(UInt64) APPLE_KEXT_OVERRIDE;
    UInt32 doGetFormatCapacities(UInt64 *,UInt32) const APPLE_KEXT_OVERRIDE;
    char *getVendorString() APPLE_KEXT_OVERRIDE;
    char *getProductString() APPLE_KEXT_OVERRIDE;
    char *getRevisionString() APPLE_KEXT_OVERRIDE;
    char *getAdditionalDeviceInfoString() APPLE_KEXT_OVERRIDE;
    IOReturn reportBlockSize(UInt64 *) APPLE_KEXT_OVERRIDE;
    IOReturn reportMaxValidBlock(UInt64 *) APPLE_KEXT_OVERRIDE;
    IOReturn reportMediaState(bool *,bool *) APPLE_KEXT_OVERRIDE;
    IOReturn reportRemovability(bool *) APPLE_KEXT_OVERRIDE;
    IOReturn reportEjectability(bool *) APPLE_KEXT_OVERRIDE;
    IOReturn reportWriteProtection(bool *) APPLE_KEXT_OVERRIDE;
};
