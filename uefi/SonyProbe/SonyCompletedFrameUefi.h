/* SPDX-License-Identifier: MIT */
#pragma once
#include "SonyAuxProbeConfig.h"
#define SONY_CF_EXTERNAL_TYPES 1
typedef UINT8 uint8_t;
typedef UINT32 uint32_t;
typedef UINT64 uint64_t;
typedef UINTN uintptr_t;
typedef UINTN size_t;
#ifndef UINTPTR_MAX
#define UINTPTR_MAX ((UINTN)~0ULL)
#endif
#define SONY_CF_COPY(p,s,n) CopyMem((p),(s),(n))
#define SONY_CF_ZERO(p,v,n) SetMem((p),(n),(v))
#define SONY_CF_COMPARE(p,q,n) CompareMem((p),(q),(n))
#include "SonyCompletedFrame.h"
#include "SonyCompletedFrameBuffer.h"

static VOID SonyCompletedFrameCache(BOOLEAN Clean) {
    UINT64 Ctr;__asm__ volatile("mrs %0,ctr_el0":"=r"(Ctr));
    UINTN Line=4u<<((Ctr>>16)&15u);
    __asm__ volatile("dsb sy":::"memory");
    for(UINTN Address=SONY_CF_BASE;Address<SONY_CF_BASE+SONY_CF_CAPACITY;Address+=Line) {
        if(Clean)__asm__ volatile("dc cvac,%0"::"r"(Address):"memory");
        else __asm__ volatile("dc ivac,%0"::"r"(Address):"memory");
    }
    __asm__ volatile("dsb sy":::"memory");
}
static EFI_STATUS SonyInitCompletedFrame(VOID) {
    UINT64 Midr;__asm__ volatile("mrs %0,midr_el1":"=r"(Midr));
    if(Midr!=0x51af8014)return EFI_SUCCESS;
    if(!sony_cf_init((VOID *)(UINTN)SONY_CF_BASE,SONY_CF_CAPACITY,SONY_AUX_EPOCH,SonyAuxRunId))
        return EFI_COMPROMISED_DATA;
    SonyCompletedFrameCache(TRUE);
    DEBUG((DEBUG_INFO,"S2_COMPLETED_FRAME_INIT address=E8800000 capacity=800000 epoch=%u\n",SONY_AUX_EPOCH));
    return EFI_SUCCESS;
}
static VOID SonyLogCompletedFrame(CONST SonyCompletedFrame *Meta,CONST CHAR8 *Origin) {
    CHAR8 Run[33];static CONST CHAR8 Hex[]="0123456789abcdef";
    for(unsigned I=0;I<16;++I){Run[I*2]=Hex[SonyAuxRunId[I]>>4];Run[I*2+1]=Hex[SonyAuxRunId[I]&15];}
    Run[32]=0;
    DEBUG((DEBUG_INFO,"S2_COMPLETED_FRAME_EXPORT run=%a epoch=%u frame=%Lu time_ns=%Lu surface=%u sequence=%u intent=%u generation=%u pixel_fnv32=%08x selection=last-nonblack-visible source=%a\n",
        Run,SONY_AUX_EPOCH,Meta->frame,Meta->time_ns,Meta->surface,Meta->sequence,Meta->intent,
        Meta->generation,Meta->pixel_hash,Origin));
}
