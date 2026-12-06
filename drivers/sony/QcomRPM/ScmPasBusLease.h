// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "RPMInterconnect.h"
namespace QcomPower {
// Sony subsys-pil-tz.c scm_pas: AB393.6MB/s, IB3.936GB/s. Clock requests
// cover the path's fabric widths, with BIMC's conservative 8-byte peak.
// Backend calls the shared RPM voter with ScmPasBusConsumer, not raw RPM.
template<class Backend> class ScmPasBusLease {
    Backend &backend;
    struct Vote {uint32_t id;bool clock;uint64_t value;};
    static constexpr Vote requests[]={
        {0x2002,true,492000000},{0x2001,true,246000000},{0x2003,true,246000000},
        {0x2104,false,393600000},{0x2103,false,393600000},{0x2102,false,393600000},
        {0x2204,false,393600000},{0x2203,false,393600000},{0x2202,false,393600000},
        {0x2200,false,393600000}};
    unsigned held=0;uint64_t epoch=0;bool fault=false,granted=false;
    static bool uncertain(Status s){return s==TimedOut || s==Stale || s==Failed;}
public:
    explicit ScmPasBusLease(Backend &value):backend(value){}
    ScmPasBusLease(const ScmPasBusLease &)=delete;
    ScmPasBusLease &operator=(const ScmPasBusLease &)=delete;
    bool empty()const{return !held && !fault && !granted;}
    bool pinned()const{return fault;}
    Status acquire(uint64_t runEpoch){
        if(!runEpoch)return Invalid;
        if(!empty())return Busy;
        // Complete capability/capacity validation precedes the first vote.
        for(const auto &r:requests){
            uint64_t cap=0;auto s=backend.limit(r.id,r.clock,cap);
            if(s!=OK)return s;
            if(r.value>cap)return Unsupported;
        }
        epoch=runEpoch;
        for(const auto &r:requests){
            auto s=backend.vote(r.id,r.clock,r.value,ScmPasBusConsumer);
            if(s!=OK){
                if(uncertain(s)){fault=true;return s;}
                const auto cleanup=release(runEpoch);
                return cleanup==OK?s:cleanup;
            }
            ++held;
        }
        granted=true;return check(runEpoch);
    }
    Status check(uint64_t runEpoch){
        if(!runEpoch || runEpoch!=epoch)return Invalid;
        if(fault)return Stale;
        if(!granted)return NotReady;
        for(const auto &r:requests){
            uint64_t value=0;const auto s=backend.get(r.id,r.clock,value);
            if(s!=OK || value<r.value){fault=true;return s==OK?Stale:s;}
        }
        return OK;
    }
    Status release(uint64_t runEpoch){
        if(!runEpoch || runEpoch!=epoch)return Invalid;
        if(fault)return Stale;
        granted=false;
        while(held){
            const auto &r=requests[held-1];
            const auto s=backend.vote(r.id,r.clock,0,ScmPasBusConsumer);
            if(s!=OK){if(uncertain(s))fault=true;return s;}
            --held;
        }
        epoch=0;return OK;
    }
};
}
