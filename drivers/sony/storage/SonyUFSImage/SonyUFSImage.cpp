// SPDX-License-Identifier: MIT
#include "SonyUFSImage.h"
#include "SonyUsbShellOverlay.h"
#include "SonyUsbShellOverlayBlob.h"
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
extern "C" int sony_m2_image_open(void);
extern "C" int sony_m2_image_read(uint64_t,uint8_t *,uint64_t);
extern "C" int sony_m2_image_write(uint64_t,const uint8_t *,uint64_t);
extern "C" int sony_m2_image_sync(void);
extern "C" uint64_t sony_m2_image_bytes(void);
static constexpr uint64_t blockBytes=4096,maxRead=65536;
static constexpr uint64_t poolBytes=1024ULL*1024*1024,chunkBytes=64ULL*1024*1024;
static uint8_t *SonyCowPoolBlock(void *context,uint32_t slot){
    if(slot>=poolBytes/blockBytes)return nullptr;
    auto chunks=static_cast<uint8_t **>(context);
    uint64_t offset=(uint64_t)slot*blockBytes;unsigned index=(unsigned)(offset/chunkBytes);
    return chunks[index]?chunks[index]+offset%chunkBytes:nullptr;
}
static bool SonyCowPageableSelfTest(){
    uint8_t *chunks[16]={};bool good=true;unsigned allocated=0;
    for(unsigned i=0;i<16;i++){chunks[i]=(uint8_t*)IOMallocPageable(chunkBytes,4096);if(!chunks[i]){IOLog("M2C_COW_PAGEABLE_ALLOC_FAIL index=%u bytes=%llu alignment=4096\n",i,chunkBytes);good=false;break;}allocated++;}
    if(good){
        for(unsigned i=0;i<16;i++)for(unsigned j=0;j<4096;j++){
            chunks[i][j]=(uint8_t)(i*17+j);
            chunks[i][chunkBytes-4096+j]=(uint8_t)(0xa7^i^j);
        }
        for(unsigned i=0;i<16;i++)for(unsigned j=0;j<4096;j++){
            if(chunks[i][j]!=(uint8_t)(i*17+j)||chunks[i][chunkBytes-4096+j]!=(uint8_t)(0xa7^i^j))good=false;
        }
        if(SonyCowPoolBlock(chunks,0)!=chunks[0]||SonyCowPoolBlock(chunks,16384)!=chunks[1]||SonyCowPoolBlock(chunks,(uint32_t)(poolBytes/4096)-1)!=chunks[15]+chunkBytes-4096||SonyCowPoolBlock(chunks,(uint32_t)(poolBytes/4096)))good=false;
    }
    for(unsigned i=0;i<16;i++)if(chunks[i])IOFreePageable(chunks[i],chunkBytes);
    IOLog("M2C_PAGEABLE_POOL_TEST_%s chunks=16 chunk_bytes=%llu capacity_bytes=%llu touched_bytes=131072 alignment=4096 allocated=%u\n",good?"PASS":"FAIL",chunkBytes,poolBytes,allocated);
    return good;
}

OSDefineMetaClassAndStructors(SonyUFSImage,IOBlockStorageDevice);
bool SonyUFSImage::start(IOService *provider) {
    IOLog("M2B4_DEVICE_START\n");
    if(!IOBlockStorageDevice::start(provider))return false;
    uint32_t test=0;PE_parse_boot_argn("sony_m2_cow_selftest",&test,sizeof(test));if(test==1){SonyCowPageableSelfTest();return false;}
    readLock=IOLockAlloc();bounce=IOMalloc(maxRead);
    if(!readLock || !bounce)return false;
    uint32_t mode=0,persist=0;
    PE_parse_boot_argn("sony_m2_cow",&mode,sizeof(mode));
    PE_parse_boot_argn("sony_m2_persist",&persist,sizeof(persist));
    if(mode>1 || persist>1 || (mode==1 && persist==1))return false;
    int error=sony_m2_image_open();if(error){IOLog("M2B4_DEVICE_OPEN_ERROR error=%d\n",error);return false;}
    uint64_t actualBytes=sony_m2_image_bytes();
    if(!actualBytes || (actualBytes%blockBytes))return false;
    mediaBytes=actualBytes;mediaBlocks=actualBytes/blockBytes;
    if(persist==1){
        persistMode=true;volatileMode=false;
        IOLog("M2P_PERSIST_READY bytes=%llu blocks=%llu physical_writes=1 ram_cow=0\n",mediaBytes,mediaBlocks);
    } else if(mode==1) {
        uint64_t mapBytes=mediaBlocks*sizeof(uint32_t);
        cowMap=(uint32_t*)IOMalloc(mapBytes);
        for(unsigned i=0;i<16;i++){cowChunks[i]=(uint8_t*)IOMallocPageable(chunkBytes,4096);if(!cowChunks[i]){IOLog("M2C_COW_CHUNK_ALLOC_FAILED index=%u\n",i);return false;}}
        if(!cowMap || !cow.initWithBlocks(mediaBlocks,cowMap,mapBytes,poolBytes,sony_m2_image_read,SonyCowPoolBlock,cowChunks)) {
            IOLog("M2C_COW_INIT_FAILED\n");return false;
        }
        const uint32_t overlayBlocks = SonyUsbShellOverlay::apply(cow, sony_m2_image_read,
            static_cast<uint8_t *>(bounce), mediaBytes, SonyUsbShellBlob, SonyUsbShellBlobBytes);
        IOLog("SONY_USB_SHELL_OVERLAY blocks=%u physical_writes=0\n", overlayBlocks);
        if (!overlayBlocks) return false;
        volatileMode=true;
        IOLog("M2C_COW_READY capacity_bytes=%llu index_bytes=%llu physical_readonly=1 pageable_chunks=16 chunk_bytes=67108864\n",poolBytes,mapBytes);
    }
    setName(persistMode?"XZPIOS persistent APFS image":(volatileMode?"XZPIOS volatile APFS image":"XZPIOS read-only APFS image"));
    setProperty("device-type","Generic");setProperty("Physical Block Size",blockBytes,64);
    setProperty("Sony Physical UFS Read Only",!persistMode);setProperty("RAM Copy On Write",volatileMode);
    setProperty("Sony Persistent Storage",persistMode);
    setProperty(kIOMaximumByteCountReadKey,maxRead,64);setProperty(kIOMaximumBlockCountReadKey,maxRead/blockBytes,64);
    setProperty(kIOMaximumByteCountWriteKey,maxRead,64);setProperty(kIOMaximumBlockCountWriteKey,maxRead/blockBytes,64);
    online=true;registerService();
    IOLog("M2B4_IMAGE_PUBLISHED blocks=%llu block_size=4096 readonly=%u physical_readonly=%u ram_cow=%u persistent=%u\n",
        mediaBlocks,!(volatileMode||persistMode),!persistMode,volatileMode,persistMode);
    return true;
}
void SonyUFSImage::free() {
    for(unsigned i=0;i<16;i++)if(cowChunks[i]){IOFreePageable(cowChunks[i],chunkBytes);cowChunks[i]=nullptr;}
    if(cowMap){IOFree(cowMap,mediaBlocks*sizeof(uint32_t));cowMap=nullptr;}
    if(bounce){IOFree(bounce,maxRead);bounce=nullptr;}
    if(readLock){IOLockFree(readLock);readLock=nullptr;}
    IOBlockStorageDevice::free();
}
bool SonyUFSImage::requestTerminate(IOService *,IOOptionBits){return !online;}
IOReturn SonyUFSImage::doAsyncReadWrite(IOMemoryDescriptor *buffer,UInt64 block,UInt64 count,IOStorageAttributes *,IOStorageCompletion *completion) {
    if(!online)return kIOReturnNotReady;
    if(!buffer || !completion || !completion->action || !count || block>=mediaBlocks || count>mediaBlocks-block)return kIOReturnBadArgument;
    const auto direction=buffer->getDirection();
    if(direction!=kIODirectionIn && direction!=kIODirectionOut)return kIOReturnBadArgument;
    if(direction==kIODirectionOut && !volatileMode && !persistMode)return kIOReturnNotWritable;
    UInt64 bytes=count*blockBytes;if(bytes>maxRead || buffer->getLength()!=bytes)return kIOReturnBadArgument;
    IOReturn status=kIOReturnSuccess;UInt64 actual=0;
    IOLockLock(readLock);
    if(direction==kIODirectionIn) {
        int error=volatileMode?(int)cow.read(block,count,(uint8_t*)bounce):sony_m2_image_read(block*blockBytes,(uint8_t*)bounce,bytes);
        if(error)status=kIOReturnIOError;
        else{actual=buffer->writeBytes(0,bounce,bytes);if(actual!=bytes)status=kIOReturnUnderrun;}
    } else {
        if(buffer->readBytes(0,bounce,bytes)!=bytes)status=kIOReturnUnderrun;
        else if(persistMode) {
            int error=sony_m2_image_write(block*blockBytes,(const uint8_t*)bounce,bytes);
            if(error){status=kIOReturnIOError;IOLog("M2P_UFS_WRITE_ERROR block=%llu count=%llu error=%d\n",block,count,error);}
            else{
                actual=bytes;writes++;
                if(writes<=8 || writes%1024==0)IOLog("M2P_UFS_WRITE requests=%llu block=%llu count=%llu\n",writes,block,count);
            }
        } else {
            auto result=cow.write(block,count,(uint8_t*)bounce);
            if(result==XZVolatileImage::full){status=kIOReturnNoSpace;IOLog("M2C_COW_FULL used_blocks=%u capacity_blocks=%u\n",cow.usedBlocks(),cow.capacityBlocks());}
            else if(result!=XZVolatileImage::ok)status=kIOReturnBadArgument;
            else {
                actual=bytes;writes++;
                if(writes<=8 || writes%1024==0)IOLog("M2C_COW_WRITE requests=%llu dirty_blocks=%u physical_writes=0\n",writes,cow.usedBlocks());
            }
        }
    }
    IOLockUnlock(readLock);
    completion->action(completion->target,completion->parameter,status,actual);return kIOReturnSuccess;
}
IOReturn SonyUFSImage::doSynchronize(UInt64 block,UInt64 count,IOStorageSynchronizeOptions options){
    if((options & ~kIOStorageSynchronizeOptionBarrier) || block>=mediaBlocks || count>mediaBlocks-block)return kIOReturnBadArgument;
    IOLockLock(readLock);
    int err = persistMode ? sony_m2_image_sync() : 0;
    IOLockUnlock(readLock);
    return err ? kIOReturnIOError : kIOReturnSuccess;
}
IOReturn SonyUFSImage::doEjectMedia(){return kIOReturnUnsupported;}
IOReturn SonyUFSImage::doFormatMedia(UInt64){return kIOReturnNotWritable;}
UInt32 SonyUFSImage::doGetFormatCapacities(UInt64 *values,UInt32 count)const{if(values&&count)values[0]=mediaBytes;return values&&!count?0:1;}
char *SonyUFSImage::getVendorString(){return const_cast<char*>("XZPIOS");}
char *SonyUFSImage::getProductString(){return const_cast<char*>("Project APFS Image");}
char *SonyUFSImage::getRevisionString(){return const_cast<char*>("3");}
char *SonyUFSImage::getAdditionalDeviceInfoString(){return const_cast<char*>(persistMode?"Persistent UFS extent storage":"Physical read-only; bounded volatile writes");}
IOReturn SonyUFSImage::reportBlockSize(UInt64 *v){if(!v)return kIOReturnBadArgument;*v=blockBytes;return kIOReturnSuccess;}
IOReturn SonyUFSImage::reportMaxValidBlock(UInt64 *v){if(!v)return kIOReturnBadArgument;*v=mediaBlocks-1;return kIOReturnSuccess;}
IOReturn SonyUFSImage::reportMediaState(bool *present,bool *changed){if(!present)return kIOReturnBadArgument;*present=online;if(changed)*changed=false;return kIOReturnSuccess;}
IOReturn SonyUFSImage::reportRemovability(bool *v){if(!v)return kIOReturnBadArgument;*v=false;return kIOReturnSuccess;}
IOReturn SonyUFSImage::reportEjectability(bool *v){return reportRemovability(v);}
IOReturn SonyUFSImage::reportWriteProtection(bool *v){if(!v)return kIOReturnBadArgument;*v=!(volatileMode||persistMode);return kIOReturnSuccess;}
