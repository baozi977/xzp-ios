// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>
namespace SonyFirmware {
struct ResidentSample {
    uint64_t midr,mpidr,currentEL,daif,vbar,pc,sp,services;
};
inline bool newResidentAddress(uint64_t p){return p>=0xa0000000 && p<0xa4000000;}
// Build qualification must first bind the one-core Resident image and its
// complete FV module list. This runtime check cannot qualify another image.
inline bool residentProducerStopped(const ResidentSample &s,uint64_t originalServices) {
    return s.midr==0x51af8014 && !(s.mpidr&0xff00ffffffULL) && s.currentEL==4 && (s.daif&0xc0)==0xc0 &&
        !(s.vbar&0x7ff) && newResidentAddress(s.vbar) && newResidentAddress(s.pc) &&
        newResidentAddress(s.sp) && newResidentAddress(s.services) && !(s.services&7) &&
        originalServices>=0x94000000 && originalServices<0x9d400000 &&
        !(originalServices&7) && originalServices!=s.services;
}
}
