/* SPDX-License-Identifier: MIT
 * Complete runtime evidence shares the verified 192 retained-RAM slots.
 * Console metadata is independent of the binary stream headers.
 */
#pragma once
#include "SonyRamoopsAux.h"
#include "SonyAuxProbeConfig.h"
static unsigned SonyRuntimeNextSlot;
static VOID SonyRuntimeAuxClean(VOID) {
    UINT64 Ctr;__asm__ volatile("mrs %0,ctr_el0":"=r"(Ctr));
    UINTN Line=4u<<((Ctr>>16)&15u);
    __asm__ volatile("dsb sy":::"memory");
    for(UINTN A=0xffc00000;A<0xffcc0000;A+=Line)
        __asm__ volatile("dc cvac,%0"::"r"(A):"memory");
    __asm__ volatile("dsb sy":::"memory");
}
static VOID SonyRuntimeAuxBegin(VOID) {
    SonyRuntimeNextSlot=0;
    SetMem((VOID *)(UINTN)0xffc00000,SONY_AUX_REGION_BYTES,0);
    SonyRuntimeAuxClean();
    DEBUG((DEBUG_INFO,"S2_AUX_RUNTIME_BEGIN banks=192 payload_budget=761856\n"));
    CHAR8 Id[33];
    CONST CHAR8 *Hex="0123456789abcdef";
    for(unsigned I=0;I<16;++I){Id[I*2]=Hex[SonyAuxRunId[I]>>4];Id[I*2+1]=Hex[SonyAuxRunId[I]&15];}
    Id[32]=0;
    DEBUG((DEBUG_INFO,"S2_AUX_RUN run_id=%a\n",Id));
}
static EFI_STATUS SonyRuntimeAuxWrite(unsigned Stream,const UINT8 *Data,unsigned Bytes) {
    unsigned Before=SonyRuntimeNextSlot;
    unsigned Count=SonyAuxWrite((unsigned char *)(UINTN)0xffc00000,
        SONY_AUX_REGION_BYTES,&SonyRuntimeNextSlot,SonyAuxRunId,Stream,
        Data,Bytes,SONY_AUX_EPOCH);
    SonyRuntimeAuxClean();
    if(!Count||!Bytes) {
        DEBUG((DEBUG_ERROR,"S2_AUX_STREAM_FAILED stream=%u bytes=%u used_slots=%u remaining_slots=%u\n",Stream,Bytes,Before,SONY_AUX_BANKS-Before));
        return EFI_BAD_BUFFER_SIZE;
    }
    DEBUG((DEBUG_INFO,"S2_AUX_STREAM stream=%u bytes=%u fnv32=%08x slots=%u\n",Stream,Bytes,SonyAuxFnv(Data,Bytes),Count));
    return EFI_SUCCESS;
}
