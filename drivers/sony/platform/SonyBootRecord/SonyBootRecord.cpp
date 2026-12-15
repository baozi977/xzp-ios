/* SPDX-License-Identifier: MIT
 * Draft: real kernel-owned RAM boot records behind Apple's two property keys.
 * No Apple PMU hardware class, user client, SEP, or persistent-storage claim.
 */
#include "SonyBootRecord.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOUserClient.h>
#include <kern/task.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#define super IOService
OSDefineMetaClassAndStructors(SonyBootRecord, super);
static_assert(sizeof(IOService)==136, "pinned native IOService ABI");

static IOReturn statusToIO(int status)
{
    switch (status) {
    case SonyBootRecordOK: return kIOReturnSuccess;
    case SonyBootRecordBadArgument: return kIOReturnBadArgument;
    case SonyBootRecordNotReady: return kIOReturnNotReady;
    default: return kIOReturnIOError;
    }
}
bool SonyBootRecord::start(IOService *provider)
{
    if (!provider || !provider->metaCast("AppleARMIODevice")) return false;
    fLock=IOLockAlloc();
    // Two 4 KiB snapshots must not be placed on the 16 KiB kernel stack.
    fCommitted=IONewZero(SonyBootRecordSnapshot,1);
    fReadback=IONewZero(SonyBootRecordSnapshot,1);
    if (!fLock || !fCommitted || !fReadback) { releaseLocal(); return false; }
    if (sony_boot_record_copy(fReadback)!=SonyBootRecordOK ||
        fReadback->version!=SonyBootRecordVersion || fReadback->size!=sizeof(*fReadback)) {
        releaseLocal(); return false;
    }
    if (!super::start(provider)) { releaseLocal(); return false; }
    fSuperStarted=true;
    OSArray *allow=OSArray::withCapacity(2);
    const OSSymbol *stage=OSSymbol::withCStringNoCopy("IOPMUBootStage");
    const OSSymbol *app=OSSymbol::withCStringNoCopy("IOPMUBootAppName");
    bool ok=allow && stage && app && allow->setObject(stage) && allow->setObject(app) &&
        setProperty(kIORegistryEntryAllowableSetPropertiesKey,allow) &&
        setProperty("IORegistryEntryDefaultLockingSetProperties",true) &&
        setProperty("SonyBootRecordStorage","KernelLifetime+ReturnExport") &&
        setProperty("SonyBootRecordAppCapacity",UInt64(SonyBootRecordAppCapacity),32) &&
        setProperty("IOPMUPrimary",UInt64(1),32) && publishSnapshot(*fReadback);
    OSSafeReleaseNULL(stage); OSSafeReleaseNULL(app); OSSafeReleaseNULL(allow);
    if (!ok) {
        super::stop(provider); fSuperStarted=false;
        releaseLocal(); return false;
    }
    fReady=true;
    // Observe the resource published by XNU; do not manufacture readiness.
    IOService *resources=getResourceService();
    OSObject *identity=resources ? resources->copyProperty("IOPlatformUUID") : nullptr;
    auto *uuid=OSDynamicCast(OSString,identity);
    IOLog("SONY_NATIVE_PLATFORM_UUID published=%u value=%s source=IOResources\n",
        uuid!=nullptr,uuid ? uuid->getCStringNoCopy() : "missing");
    OSSafeReleaseNULL(identity);
    registerService();
    return true;
}
bool SonyBootRecord::publishSnapshot(const SonyBootRecordSnapshot &s)
{
    bool ok=setProperty("SonyBootRecordSequence",s.sequence,64) &&
        setProperty("SonyBootRecordTimeNS",s.time_ns,64) &&
        setProperty("SonyBootRecordLastKind",UInt64(s.last_kind),32) &&
        setProperty("SonyBootRecordValidFlags",UInt64(s.valid_flags),32);
    if (s.valid_flags & SonyBootRecordHasStage)
        ok=ok && setProperty("IOPMUBootStage",UInt64(s.stage),32);
    if (s.valid_flags & SonyBootRecordHasAppName)
        ok=ok && s.app_bytes && s.app_bytes<=SonyBootRecordAppCapacity &&
            s.app_name[s.app_bytes-1]=='\0' && setProperty("IOPMUBootAppName",s.app_name);
    return ok;
}
IOReturn SonyBootRecord::setProperties(OSObject *object)
{
    IOReturn privilege=IOUserClient::clientHasPrivilege(current_task(),kIOClientPrivilegeAdministrator);
    if (privilege!=kIOReturnSuccess) return privilege;
    auto *d=OSDynamicCast(OSDictionary,object);
    if (!d || d->getCount()!=1) return kIOReturnBadArgument;
    SonyBootRecordInput input={SonyBootRecordVersion,sizeof(input),0,0,0,0,nullptr};
    if (OSObject *value=d->getObject("IOPMUBootStage")) {
        auto *number=OSDynamicCast(OSNumber,value);
        if (!number || number->unsigned64BitValue()>UINT32_MAX) return kIOReturnBadArgument;
        input.kind=SonyBootRecordStage; input.stage=number->unsigned32BitValue();
    } else if (OSObject *value=d->getObject("IOPMUBootAppName")) {
        auto *text=OSDynamicCast(OSString,value);
        if (!text || text->getLength()>=SonyBootRecordAppCapacity) return kIOReturnBadArgument;
        input.kind=SonyBootRecordAppName;
        input.app_name=text->getCStringNoCopy(); input.app_bytes=text->getLength()+1;
        if (!input.app_name) return kIOReturnBadArgument;
    } else return kIOReturnUnsupported;
    if (!fLock || !fCommitted || !fReadback) return kIOReturnNotReady;
    IOLockLock(fLock);
    if (!fReady) { IOLockUnlock(fLock); return kIOReturnNotReady; }
    bzero(fCommitted,sizeof(*fCommitted)); bzero(fReadback,sizeof(*fReadback));
    int status=sony_boot_record_commit(&input,fCommitted);
    IOReturn result=statusToIO(status);
    if (status==SonyBootRecordOK) {
        bool inputMatches=fCommitted->version==SonyBootRecordVersion &&
            fCommitted->size==sizeof(*fCommitted) && fCommitted->sequence &&
            fCommitted->last_kind==input.kind;
        if (input.kind==SonyBootRecordStage)
            inputMatches=inputMatches && (fCommitted->valid_flags&SonyBootRecordHasStage) &&
                fCommitted->stage==input.stage;
        else
            inputMatches=inputMatches && (fCommitted->valid_flags&SonyBootRecordHasAppName) &&
                fCommitted->app_bytes==input.app_bytes &&
                !memcmp(fCommitted->app_name,input.app_name,input.app_bytes);
        status=sony_boot_record_copy(fReadback);
        if (!inputMatches || status!=SonyBootRecordOK || memcmp(fCommitted,fReadback,sizeof(*fCommitted)))
            result=kIOReturnIOError;
        else if (!publishSnapshot(*fReadback)) result=kIOReturnNoMemory;
    }
    IOLockUnlock(fLock);
    return result;
}
void SonyBootRecord::stop(IOService *provider)
{
    // A running setter finishes first. Later setters see NotReady and never
    // touch a snapshot being removed; the authoritative kernel record remains.
    if (fLock) { IOLockLock(fLock); fReady=false; IOLockUnlock(fLock); }
    if (fSuperStarted) { super::stop(provider); fSuperStarted=false; }
}
void SonyBootRecord::releaseLocal()
{
    if (fCommitted) { IODelete(fCommitted,SonyBootRecordSnapshot,1);fCommitted=nullptr; }
    if (fReadback) { IODelete(fReadback,SonyBootRecordSnapshot,1);fReadback=nullptr; }
    if (fLock) { IOLockFree(fLock);fLock=nullptr; }
}
void SonyBootRecord::free()
{
    // Registry calls hold the service alive. free runs after their references
    // end; stop supplied the gate barrier without erasing the kernel record.
    if (fLock) { IOLockLock(fLock); fReady=false; IOLockUnlock(fLock); }
    releaseLocal();
    super::free();
}
