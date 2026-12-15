/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace QcomPower {
// This ARM64 Apple DT is little-endian and only four-byte aligned. Decode bytes,
// validate both supported complete sets, then cross-check every NoC clock.
template<class T> T rpmHandoffLoad(const uint8_t *p) {
    T value=0;for(size_t i=0;i<sizeof(T);++i)value|=T(p[i])<<(8*i);return value;
}
template<class Bus,class Clocks>
bool readRPMBusHandoff(const void *bytes,size_t length,Bus &bus,const Clocks &clocks) {
    if(!bytes || (length!=8*32 && length!=13*32))return false;
    const auto count=length/32;const auto *p=static_cast<const uint8_t *>(bytes);
    for(size_t i=0;i<count;++i) {
        uint32_t id=rpmHandoffLoad<uint32_t>(p+32*i),reserved=rpmHandoffLoad<uint32_t>(p+32*i+4);
        uint64_t v[3]{};for(unsigned j=0;j<3;++j)v[j]=rpmHandoffLoad<uint64_t>(p+32*i+8+8*j);
        if(reserved || !bus.configure(id,v[0],v[1],v[2]))return false;
    }
    if(!bus.configurationComplete() || bus.configuredCount()!=count)return false;
    for(unsigned i=0;i<RPMBusResourceCount;++i) {
        const auto &r=rpmBusResources[i];if(!r.clock)continue;
        uint64_t maximum=0;if(bus.limit(r.id,true,maximum)!=OK) {
            if(count==8 && i>=RPMUSBBusResourceCount)continue;
            return false;
        }
        for(unsigned set=0;set<2;++set) {
            uint32_t hz=0,cap=0;uint64_t floor=0;
            if(clocks.floor(r.type,r.resource,0x007a484b,set,hz)!=OK ||
               clocks.limit(r.type,r.resource,set,cap)!=OK || bus.floor(r.id,set,floor)!=OK ||
               floor!=uint64_t(hz)*1000 || (cap && maximum>uint64_t(cap)*1000))return false;
        }
    }
    return true;
}
}
