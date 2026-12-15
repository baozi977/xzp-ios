// SPDX-License-Identifier: GPL-2.0-only
#include "SonyNpaCaptureAbi.h"
#include "SonyFirmwareNpa.h"
#include "SonyNpaPinBytes.h"
inline void *operator new(size_t,void *p)noexcept{return p;}
namespace {
constexpr SonyFirmware::Range ranges[]={{0x94000000,0x09400000},{0x9f800000,0x00200000}};
struct Memory {
    uint64_t deadline=0;
    Memory(){uint64_t now=0,hz=0;__asm__ volatile("mrs %0,cntpct_el0":"=r"(now));
        __asm__ volatile("mrs %0,cntfrq_el0":"=r"(hz));
        if(hz && hz<=1000000000ULL && now<=UINT64_MAX-hz*20)deadline=now+hz*20;}
    bool contains(const void *p,uint64_t bytes)const {
        uint64_t now=0;__asm__ volatile("mrs %0,cntpct_el0":"=r"(now));
        if(!deadline || now>deadline)return false;
        const auto first=reinterpret_cast<uintptr_t>(p);
        if(!first || !bytes || first>UINT64_MAX-bytes)return false;
        bool bounded=false;
        for(const auto &r:ranges)if(first>=r.first && first-r.first<r.bytes && bytes<=r.bytes-(first-r.first))bounded=true;
        if(!bounded)return false;
        const auto end=(first+bytes-1)&~4095ULL;
        for(uint64_t page=first&~4095ULL;;page+=4096) {
            uint64_t par=0;
            __asm__ volatile("at s1e1r,%1\n\tisb\n\tmrs %0,par_el1":"=r"(par):"r"(page):"memory");
            if((par&1) || (par&0x0000fffffffff000ULL)!=page)return false;
            if(page==end)break;
        }
        return true;
    }
};
struct State {Memory memory;SonyFirmware::RPMRequests<Memory> reader;State():reader(memory){}};
alignas(State) unsigned char stateBytes[sizeof(State)];
bool attempted=false;State *completedState=nullptr;
uint32_t fnv(const void *data,unsigned bytes) {
    const auto *p=static_cast<const uint8_t *>(data);uint32_t h=2166136261u;
    for(unsigned i=0;i<bytes;++i)h=(h^p[i])*16777619u;return h;
}
}
extern "C" uint32_t sony_npa_capture(void *cache,SonyNpaCaptureReport *report) {
    if(!cache || !report || attempted)return 1;
    attempted=true;*report={1,sizeof(*report),0,0,0,0,0,0,0};
    uint64_t midr=0;__asm__ volatile("mrs %0,midr_el1":"=r"(midr));
    if(midr!=0x51af8014)return 2;
    auto *state=new(stateBytes) State;
    auto &reader=state->reader;
    const bool captured=reader.prepare(SonyNpaPin,sizeof(SonyNpaPin),cache,SONY_NPA_CACHE_BYTES,ranges,2);
    report->stage=reader.stage;report->pages=reader.pages;report->candidates=reader.candidates;report->base=reader.foundBase;
    if(!captured || !reader.finish())return 3;
    const auto *result=static_cast<const QcomPower::FirmwareRequests *>(cache);
    if(result->grants || result->bytes!=SONY_NPA_CACHE_BYTES)return 4;
    completedState=state;report->complete=1;report->cache_bytes=SONY_NPA_CACHE_BYTES;report->cache_fnv32=fnv(cache,SONY_NPA_CACHE_BYTES);
    return 0;
}

extern "C" uint32_t sony_npa_captured_next_id(){return completedState?completedState->reader.nextMessageID():0;}
