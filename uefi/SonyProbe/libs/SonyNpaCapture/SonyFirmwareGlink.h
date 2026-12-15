// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "SonyNpaCodePin.h"
namespace SonyFirmware {
// This record describes bounded reads. Neither an empty FIFO nor the old
// reset byte proves that a producer has stopped; it grants no ownership.
struct GlinkObservation {
    uint32_t version=1,bytes=sizeof(GlinkObservation),complete=0,reserved=0;
    uint64_t image=0,transport=0,signal=0,ram=0,toc=0,event=0,services=0;
    uint32_t ramBytes=0,txOffset=0,txLength=0,rxOffset=0,rxLength=0;
    uint32_t txTail=0,txHead=0,rxTail=0,rxHead=0;
    uint32_t oldResetByte=0,oldMaskByte=0,tableWords=0;
    uint32_t table[64]{};
};
template<class Memory,class IO> class GlinkReader {
    Memory &memory;IO &io;CodePin<Memory> pin;
    static constexpr unsigned offsets[]={8,16,24,32,40,48,56,96,120,128,136,144,152};
    static constexpr unsigned targets[]={0x4ec0,0x5094,0x50ec,0x50f4,0x514c,0x5184,0x51dc,
        0x5234,0x527c,0x574c,0x52bc,0x57a8,0x5770};
    bool descriptor(const uint8_t *base,const uint8_t *transport,const GlinkObservation &o) const {
        const uint64_t address=reinterpret_cast<uintptr_t>(base);
        if(pair(base+0xaa58)!=0x17911008 || pair(base+0xaa60)!=o.transport ||
           pair(base+0xaa68)!=1 || pair(base+0xaa70)!=address+0x52b4 ||
           pair(base+0xaa78)!=0x778000 || word(base+0xaa80)!=0x7000 ||
           pair(base+0xaa88)!=0x778000 || pair(base+0xaa90)!=0x77ef00 ||
           pair(base+0x9190)!=o.event || pair(base+0x91a8)!=o.services)return false;
        for(unsigned i=0;i<sizeof(offsets)/sizeof(offsets[0]);++i)
            if(pair(transport+offsets[i])!=address+targets[i])return false;
        return pair(transport+0xb8)==address+0x7b38 &&
            pair(transport+0xc0)==o.ram+o.txOffset && pair(transport+0xc8)==o.ram+o.rxOffset &&
            pair(transport+0xd0)==o.ram+o.txOffset+8 && pair(transport+0xd8)==o.ram+o.rxOffset+8 &&
            word(transport+0xe0)==o.txLength && word(transport+0xe4)==o.rxLength &&
            transport[0x100]==o.oldResetByte && transport[0x101]==o.oldMaskByte;
    }
    bool table(GlinkObservation &o) {
        if(!io.read(0x6f00,o.table[0]) || !io.read(0x6f04,o.table[1]) ||
           o.table[0]!=0x67727430 || !o.table[1] || o.table[1]>20)return false;
        o.tableWords=2+3*o.table[1];
        for(unsigned i=2;i<o.tableWords;++i)if(!io.read(0x6f00+4*i,o.table[i]))return false;
        bool tx=false,rx=false;
        for(unsigned i=0;i<o.table[1];++i) {
            const auto id=o.table[2+3*i],at=o.table[3+3*i],length=o.table[4+3*i];
            if(id!=0x61703272 && id!=0x72326170)continue;
            if((at|length)&7 || length<512 || length>0x6ef8 || at>0x6ef8-length)return false;
            if(id==0x61703272){if(tx)return false;tx=true;o.txOffset=at;o.txLength=length;}
            else {if(rx)return false;rx=true;o.rxOffset=at;o.rxLength=length;}
        }
        return tx && rx && (o.txOffset+o.txLength+8<=o.rxOffset || o.rxOffset+o.rxLength+8<=o.txOffset);
    }
    bool cursors(GlinkObservation &o) {
        return io.read(o.txOffset,o.txTail) && io.read(o.txOffset+4,o.txHead) &&
            io.read(o.rxOffset,o.rxTail) && io.read(o.rxOffset+4,o.rxHead) &&
            o.txTail<o.txLength && o.txHead<o.txLength && o.rxTail<o.rxLength && o.rxHead<o.rxLength &&
            !((o.txTail|o.txHead|o.rxTail|o.rxHead)&7);
    }
public:
    GlinkReader(Memory &m,IO &i):memory(m),io(i){}
    // The caller supplies an image inside the original Sony DRAM ranges;
    // Memory enforces those ranges and a deadline before any dereference.
    bool capture(const void *image,const void *reference,unsigned referenceBytes,GlinkObservation &out) {
        out=GlinkObservation{};GlinkObservation o;
        if(!pin.prepare(reference,referenceBytes) || pin.size()!=0xc000 ||
           pin.textRVA()!=0x1000 || pin.textBytes()!=0x8000 || pin.interfaceRVA()!=0x90b0 ||
           pin.interfaceBytes()!=0x78 || !memory.contains(image,0xc000) || !pin.matches(image,0xc000,memory))return false;
        const auto *base=static_cast<const uint8_t *>(image);
        o.image=reinterpret_cast<uintptr_t>(image);o.transport=pair(base+0xaa60);o.ram=0x778000;
        o.signal=0x17911008;o.ramBytes=0x7000;o.toc=0x77ef00;
        o.event=pair(base+0x9190);o.services=pair(base+0x91a8);
        if(!o.event || !o.services || !o.transport || (o.transport&7) ||
           !memory.contains(reinterpret_cast<const void *>(o.transport),0x108))return false;
        const auto *transport=reinterpret_cast<const uint8_t *>(o.transport);
        o.oldResetByte=transport[0x100];o.oldMaskByte=transport[0x101];
        if(o.oldResetByte>1 || o.oldMaskByte>1 || !table(o) || !cursors(o) || !descriptor(base,transport,o))return false;
        __asm__ volatile("":::"memory");
        for(unsigned i=0;i<o.tableWords;++i) {
            uint32_t value=0;if(!io.read(0x6f00+4*i,value) || value!=o.table[i])return false;
        }
        GlinkObservation after=o;
        if(!cursors(after) || after.txTail!=o.txTail || after.txHead!=o.txHead ||
           after.rxTail!=o.rxTail || after.rxHead!=o.rxHead || !descriptor(base,transport,o) ||
           !pin.matches(image,0xc000,memory))return false;
        o.complete=1;out=o;return true;
    }
};
}
