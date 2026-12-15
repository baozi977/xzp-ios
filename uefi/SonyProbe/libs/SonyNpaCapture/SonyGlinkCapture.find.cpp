// SPDX-License-Identifier: GPL-2.0-only
#include "SonyFirmwareGlink.h"
#include "SonyGlinkPinBytes.h"
namespace {
struct Memory {
    uint64_t deadline;
    bool contains(const void *p,uint64_t bytes)const {
        uint64_t now=0;__asm__ volatile("mrs %0,cntpct_el0":"=r"(now));
        if(!deadline || now>deadline)return false;
        const uint64_t first=reinterpret_cast<uintptr_t>(p);
        const SonyFirmware::Range ranges[]={{0x94000000,0x09400000},{0x9f800000,0x00200000}};
        if(!first || !bytes || first>UINT64_MAX-bytes)return false;
        bool allowed=false;
        for(const auto &r:ranges)if(first>=r.first && first-r.first<r.bytes && bytes<=r.bytes-(first-r.first))allowed=true;
        if(!allowed)return false;
        const auto end=(first+bytes-1)&~4095ULL;
        for(uint64_t page=first&~4095ULL;;page+=4096) {
            uint64_t par=0;
            __asm__ volatile("at s1e1r,%1\n\tisb\n\tmrs %0,par_el1":"=r"(par):"r"(page):"memory");
            if((par&1) || (par&0x0000fffffffff000ULL)!=page)return false;
            if(page==end)break;
        }return true;
    }
};
struct SRAM {
    bool read(unsigned offset,uint32_t &out) {
        if((offset&3) || offset>0x6ffc)return false;
        __asm__ volatile("dmb oshld":::"memory");
        out=*reinterpret_cast<volatile uint32_t *>(uintptr_t(0x778000)+offset);
        __asm__ volatile("dmb oshld":::"memory");return true;
    }
};
}
// Deliberately no writes, kicks, old callbacks or ownership record creation.
extern "C" uint32_t sony_glink_observe(uint64_t image,SonyFirmware::GlinkObservation *out) {
    if(!out)return 1;*out=SonyFirmware::GlinkObservation{};
    uint64_t midr=0,now=0,hz=0;
    __asm__ volatile("mrs %0,midr_el1":"=r"(midr));if(midr!=0x51af8014)return 2;
    __asm__ volatile("mrs %0,cntpct_el0":"=r"(now));__asm__ volatile("mrs %0,cntfrq_el0":"=r"(hz));
    if(!hz || hz>1000000000ULL || now>UINT64_MAX-hz*2)return 3;
    Memory memory{now+hz*2};SRAM sram;SonyFirmware::GlinkReader<Memory,SRAM> reader(memory,sram);
    return reader.capture(reinterpret_cast<const void *>(image),SonyGlinkPin,sizeof(SonyGlinkPin),*out)?0:4;
}

extern "C" uint32_t sony_glink_find_services(uint64_t *services) {
 if(!services)return 1;*services=0;
 uint64_t midr=0,now=0,hz=0;__asm__ volatile("mrs %0,midr_el1":"=r"(midr));
 if(midr!=0x51af8014)return 2;
 __asm__ volatile("mrs %0,cntpct_el0":"=r"(now));__asm__ volatile("mrs %0,cntfrq_el0":"=r"(hz));
 if(!hz || hz>1000000000ULL || now>UINT64_MAX-hz*2)return 3;
 Memory memory{now+hz*2};SonyFirmware::CodePin<Memory> pin;
 if(!pin.prepare(SonyGlinkPin,sizeof(SonyGlinkPin)))return 4;
 const SonyFirmware::Range ranges[]={{0x94000000,0x09400000},{0x9f800000,0x00200000}};
 uint64_t found=0;unsigned candidates=0;
 for(const auto &r:ranges)for(uint64_t at=r.first;at+pin.size()<=r.first+r.bytes;at+=4096) {
  const auto *p=reinterpret_cast<const uint8_t *>(at);
  if(!memory.contains(p,64))return 5;
  if(p[0]!='M' || p[1]!='Z')continue;
  if(!memory.contains(p,pin.size()))return 5;
  if(pin.matches(p,pin.size(),memory)){found=at;++candidates;}
 }
 if(candidates!=1)return 6;
 SonyFirmware::GlinkObservation observation;
 const auto status=sony_glink_observe(found,&observation);
 if(status || !observation.complete)return 7;
 *services=observation.services;return 0;
}
