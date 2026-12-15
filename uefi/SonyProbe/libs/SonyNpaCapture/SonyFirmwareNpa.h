// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "SonyNpaCodePin.h"
#include "RPMFirmwareRequests.h"
#include "RPMClockHandoff.h"
#include "RPMInterconnect.h"
#include "RPMRails.h"

namespace SonyFirmware {
template<class Memory> class RPMRequests {
    Memory &memory;
    CodePin<Memory> pin;
    struct Capture { const uint8_t *source;unsigned offset,bytes; } captures[2048]{};
    uint8_t saved[524288]{};
    unsigned captureCount=0,captureBytes=0;
    QcomPower::FirmwareRequests result{};
    uint8_t *destination=nullptr;
    bool ready=false;
    uint32_t nextID=0;
    const uint8_t *read(const void *data,unsigned bytes) {
        if (!memory.contains(data,bytes)) return nullptr;
        const auto *p=static_cast<const uint8_t *>(data);
        for (unsigned i=0;i<captureCount;++i) {
            const auto &c=captures[i];
            if (c.source==p && c.bytes==bytes) return equal(p,saved+c.offset,bytes) ? saved+c.offset:nullptr;
        }
        if (captureCount==2048 || bytes>sizeof(saved)-captureBytes) return nullptr;
        for (unsigned i=0;i<bytes;++i) saved[captureBytes+i]=p[i];
        const auto offset=captureBytes;
        captures[captureCount++]={p,offset,bytes};captureBytes+=bytes;return saved+offset;
    }
    const uint8_t *pointer(uint64_t address,unsigned bytes) {return read(reinterpret_cast<const void *>(address),bytes);}
    void row(uint32_t type,uint32_t resource,uint32_t key) {
        auto &r=result.rows[result.count++];r.type=type;r.resource=resource;r.key=key;
    }
    void selectors() {
        using namespace QcomPower;
        static_assert(RPMHandoffClockCount+RPMHandoffClockLimitCount+RPMBusResourceCount+4+2*RPMRailCount<=160,"bounded firmware request selectors");
        for (const auto &c:rpmHandoffClocks) row(c.type,c.resource,c.key);
        for(unsigned i=0;i<RPMHandoffClockCount;++i)if(rpmClockHasLimit(i)) {
            const auto &c=rpmHandoffClocks[i];row(c.type,c.resource,0x0078616d);
        }
        for (const auto &b:rpmBusResources) if (!b.clock) row(b.type,b.resource,0x00007762);
        const uint32_t domains[]={0x78637772,0x786d7772,0x63737772,0x6d737772};
        for (auto type:domains) row(type,0,0x6c766c76);
        for (const auto &r:rpmRails) {row(r.type,r.resource,0x6e657773);row(r.type,r.resource,0x00007675);}
    }
    bool value(const uint8_t *view,QcomPower::FirmwareRequestValue &out) {
        const auto address=pair(view);const auto present=view[8];
        if (present>1 || (!address && present)) return false;
        if (!address) return true;
        const auto *array=pointer(address,24);if (!array) return false;
        const auto used=word(array+4),capacity=word(array+8);
        if (used>capacity || capacity>4096 || (!present && used) || (present && used!=4 && used!=8)) return false;
        if (!present) return true;
        const auto *data=pointer(pair(array+16),used);if (!data) return false;
        out.present=1;out.bytes=used;out.value=used==8 ? pair(data):word(data);return true;
    }
    bool resource(const uint8_t *data) {
        const auto identity=pair(data);const auto keys=word(data+8);
        if (keys>128) return false;
        for (unsigned n=0;n<3;++n) if (data[24+n]>1) return false;
        bool selected=false;
        for (unsigned i=0;i<result.count;++i) {
            auto &r=result.rows[i];
            if ((uint64_t(r.type)<<32|r.resource)==identity) {
                r.presence=1;selected=true;
                for (unsigned n=0;n<3;++n) r.resourceDirty[n]=data[24+n];
            }
        }
        if (!selected) return true;
        if (!keys) return true;
        const auto *entries=pointer(pair(data+16),keys*96);if (!entries) return false;
        uint32_t previous=0;
        for (unsigned k=0;k<keys;++k) {
            const auto *entry=entries+96*k;const auto key=word(entry);
            if (k && key<=previous) return false;
            previous=key;
            for (unsigned i=0;i<result.count;++i) {
                auto &r=result.rows[i];
                if ((uint64_t(r.type)<<32|r.resource)!=identity || r.key!=key) continue;
                r.presence=3;
                for (unsigned n=0;n<3;++n) {if (entry[88+n]>1) return false;r.dirty[n]=entry[88+n];}
                if (!value(entry+8,r.activeOrNextSubmitted) || !value(entry+24,r.activeRequested) ||
                    !value(entry+40,r.sleepSubmitted) || !value(entry+56,r.sleepRequested) ||
                    !value(entry+72,r.nextRequested)) return false;
            }
        }
        return true;
    }
    bool queues(const uint8_t *base) {
        const auto *global=read(base+0x16c10,8);if (!global) return false;
        const auto *mq=pointer(pair(global),40);if (!mq || !word(mq)) return false;
        nextID=word(mq);
        for (unsigned i=0;i<3;++i) {
            const auto *queue=pointer(pair(mq+8+8*i),24);if (!queue) return false;
            const auto count=word(queue+4);const auto first=pair(queue+8),last=pair(queue+16);
            if (word(queue)!=32 || count>2048 || bool(count)!=bool(first) || bool(count)!=bool(last)) return false;
            result.queueCounts[i]=count;
        }
        return true;
    }
    bool unchanged() const {
        __asm__ volatile("":::"memory");
        for (unsigned i=0;i<captureCount;++i) {
            const auto &c=captures[i];if (!equal(c.source,saved+c.offset,c.bytes)) return false;
        }
        return true;
    }
    void clear() {
        if (destination) for (unsigned i=0;i<sizeof(result);++i) destination[i]=0;
        destination=nullptr;ready=false;
    }
public:
    explicit RPMRequests(Memory &value):memory(value){}
    uint32_t stage=0,pages=0,candidates=0;uint64_t foundBase=0;
    uint32_t nextMessageID() const {return ready ? nextID:0;}
    // Sony XBL ae7e12d8: NpaDxe 5d920221, interface RVA16110/revision10002.
    // Original DXE heap and FV ranges come from the same uefiplat.cfg.
    // No NPA/GLINK callback is invoked, before or after ExitBootServices.
    bool prepare(const void *reference,unsigned referenceBytes,void *output,unsigned outputBytes,
                 const Range *ranges,unsigned rangeCount) {
        clear();captureCount=captureBytes=0;stage=1;pages=candidates=0;foundBase=0;
        auto *reset=reinterpret_cast<uint8_t *>(&result);
        for(unsigned i=0;i<sizeof(result);++i)reset[i]=0;
        result.version=2;result.bytes=sizeof(result);
        if(!output || outputBytes!=sizeof(result) || !pin.prepare(reference,referenceBytes) ||
           pin.size()!=0x19000 || pin.interfaceRVA()!=0x16110 || pin.interfaceBytes()!=0x1b0 ||
           !ranges || !rangeCount || rangeCount>2)return false;
        destination=static_cast<uint8_t *>(output);clear();destination=static_cast<uint8_t *>(output);
        const uint8_t *base=nullptr;
        // Scan only caller-declared original Sony UEFI RAM. No old protocol
        // or callback is invoked, and no peripheral register is read here.
        stage=2;
        for(unsigned i=0;i<rangeCount;++i) {
            const auto &r=ranges[i];
            if((r.first&4095) || !r.bytes || (r.bytes&4095) || r.first>UINT64_MAX-r.bytes || r.bytes>0x09400000)return false;
            for(uint64_t offset=0;offset+pin.size()<=r.bytes;offset+=4096) {
                ++pages;const auto *p=reinterpret_cast<const uint8_t *>(r.first+offset);
                if(!memory.contains(p,64))return false;
                if(p[0]!='M' || p[1]!='Z')continue;
                if(!memory.contains(p,pin.size()))return false;
                const auto pe=word(p+60);
                if(pe>0x1000 || word(p+pe)!=0x4550 || word(p+pe+24+56)!=pin.size())continue;
                if(pin.matches(p,pin.size(),memory)){++candidates;base=p;}
            }
        }
        if(candidates!=1 || !base){clear();return false;}
        stage=3;foundBase=reinterpret_cast<uintptr_t>(base);
        const auto *interface=base+pin.interfaceRVA();
        if(!read(base+pin.textRVA(),pin.textBytes()) || !read(interface,pin.interfaceBytes())){clear();return false;}
        stage=4;selectors();
        const auto *initialized=read(base+0x16c08,4),*state=read(base+0x16c5c,4),*automatic=read(base+0x16c74,1);
        const auto *globals=read(base+0x16c18,16);
        if (!initialized || !state || !automatic || !globals || word(initialized)!=1 || *state>1 || *automatic>1) {clear();return false;}
        result.initialized=1;result.channelUp=*state;result.autocomplete=*automatic;
        for (unsigned i=0;i<3;++i) {
            if (state[i+1]>1) {clear();return false;}
            result.setDirty[i]=state[i+1];
        }
        const auto resources=word(globals);const auto address=pair(globals+8);
        if (resources>2048 || (!resources && address)) {clear();return false;}
        const auto *array=resources ? pointer(address,resources*8):nullptr;
        stage=5;
        if ((resources && !array) || !queues(base)) {clear();return false;}
        stage=6;uint64_t previous=0;
        for (unsigned i=0;i<resources;++i) {
            const auto *entry=pointer(pair(array+8*i),32);
            if (!entry || (i && pair(entry)<=previous) || !resource(entry)) {clear();return false;}
            previous=pair(entry);
        }
        stage=7;
        if (!unchanged() || !pin.matches(base,0x19000,memory)) {clear();return false;}
        const auto *p=reinterpret_cast<const uint8_t *>(&result);
        for (unsigned i=0;i<sizeof(result);++i) destination[i]=p[i];
        stage=8;ready=true;return true;
    }
    bool finish() {
        // EFI objects may be uninstalled now. Only previously bounded RAM is
        // compared; never rediscover a protocol or dereference a new pointer.
        if (!ready || !destination || !unchanged() || !equal(destination,&result,sizeof(result))) {clear();return false;}
        return true;
    }
};
}
