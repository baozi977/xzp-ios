// SPDX-License-Identifier: GPL-2.0-only
#include "SonyResidentRPMFence.h"
#include "SonyResidentBuildPin.h"
static_assert(SonyResidentCoreCount==1 && SonyResidentFirmwareModuleCount==8,"qualified Sony Resident image");
namespace {
struct Owner {uint64_t epoch=0,services=0,oldServices=0,savedDAIF=0;bool active=false,attempted=false;} owner;
SonyFirmware::ResidentSample sample(uint64_t services) {
    SonyFirmware::ResidentSample s{};s.services=services;
    __asm__ volatile("mrs %0,midr_el1":"=r"(s.midr));__asm__ volatile("mrs %0,mpidr_el1":"=r"(s.mpidr));
    __asm__ volatile("mrs %0,CurrentEL":"=r"(s.currentEL));__asm__ volatile("mrs %0,daif":"=r"(s.daif));
    __asm__ volatile("mrs %0,vbar_el1":"=r"(s.vbar));__asm__ volatile("adr %0,.":"=r"(s.pc));
    __asm__ volatile("mov %0,sp":"=r"(s.sp));return s;
}
}
extern "C" bool sony_resident_rpm_fence_begin(uint64_t epoch,uint64_t services,uint64_t originalServices) {
    if(owner.attempted || !epoch)return false;owner.attempted=true;
    const auto before=sample(services);owner.savedDAIF=before.daif;
    if(before.midr!=0x51af8014 || before.currentEL!=4)return false;
    __asm__ volatile("msr daifset,#3\n\tisb":::"memory");
    const auto current=sample(services);
    if(!SonyFirmware::residentProducerStopped(current,originalServices)) {
        __asm__ volatile("msr daif,%0\n\tisb"::"r"(owner.savedDAIF):"memory");return false;
    }
    owner.epoch=epoch;owner.services=services;owner.oldServices=originalServices;owner.active=true;return true;
}
extern "C" bool sony_resident_rpm_fence_check(void *,uint64_t epoch) {
    return owner.active && owner.epoch==epoch &&
        SonyFirmware::residentProducerStopped(sample(owner.services),owner.oldServices);
}
extern "C" void sony_resident_rpm_fence_end() {
    if(!owner.active)return;owner.active=false;
    __asm__ volatile("msr daif,%0\n\tisb"::"r"(owner.savedDAIF):"memory");
}
