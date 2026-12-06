/* SPDX-License-Identifier: MIT
 * Post-XNU, pre-menu lossless capture. No panel or storage writes.
 * Uses the interior of ResidentApp's already-owned 8 MiB guarded window.
 */
#pragma once
#include "SonyFramePngCore.h"
#include "SonyCompletedFrameUefi.h"
#if 0xa0801000ULL+SONY_PNG_RAW_BYTES>0xa1000000ULL-512ULL
#error PNG row storage exceeds the owned guarded window
#endif
static struct sdefl SonyFrameDeflateState;

static EFI_STATUS SonyExportReturnFrame(VOID) {
    UINT64 Midr;__asm__ volatile("mrs %0,midr_el1":"=r"(Midr));
    BOOLEAN Native=Midr==0x51af8014;
    if(!Native&&(Midr&0xff00fff0)!=0x4100d080)return EFI_UNSUPPORTED;
    EFI_STATUS Result=EFI_COMPROMISED_DATA;
    UINT8 *Panel=(UINT8 *)(UINTN)0x9d400000,*Synthetic=NULL,*Packed=NULL;
    UINT8 *Raw=(UINT8 *)(UINTN)0xa0801000;
    CONST CHAR8 *Origin=Native?"sony-panel-return":"qemu-synthetic-selftest";
    if(!Native) {
        if(EFI_ERROR(gBS->AllocatePool(EfiLoaderData,SONY_PNG_PANEL_BYTES,(VOID **)&Synthetic))) {
            DEBUG((DEBUG_INFO,"S2_PANEL_PNG_SKIPPED source=%a cause=selftest-allocation\n",Origin));return EFI_OUT_OF_RESOURCES;
        }
        Panel=Synthetic;
        for(unsigned y=0;y<SONY_PNG_HEIGHT;++y)for(unsigned x=0;x<SONY_PNG_WIDTH;++x) {
            unsigned i=y*SONY_PNG_STRIDE+x*3;
            Panel[i]=x<540?0:255;Panel[i+1]=(y/120u)&1u?128:0;Panel[i+2]=x<540?255:0;
        }
        if(!sony_cf_init((VOID *)(UINTN)SONY_CF_BASE,SONY_CF_CAPACITY,SONY_AUX_EPOCH,SonyAuxRunId) ||
           sony_cf_capture((VOID *)(UINTN)SONY_CF_BASE,SONY_CF_CAPACITY,Synthetic,SONY_CF_PIXELS,
             1080,1920,3240,SONY_CF_BGR888,SONY_AUX_EPOCH,SonyAuxRunId,1,1,1,1,0,1)!=1)goto Done;
        SonyCompletedFrame Meta;
        CONST UINT8 *Saved=sony_cf_read((VOID *)(UINTN)SONY_CF_BASE,SONY_CF_CAPACITY,SONY_AUX_EPOCH,SonyAuxRunId,&Meta);
        if(!Saved)goto Done;
        Panel=(UINT8 *)Saved;SonyLogCompletedFrame(&Meta,Origin);
    } else {
        SonyCompletedFrameCache(FALSE);
        SonyCompletedFrame Meta;
        CONST UINT8 *Saved=sony_cf_read((VOID *)(UINTN)SONY_CF_BASE,SONY_CF_CAPACITY,SONY_AUX_EPOCH,SonyAuxRunId,&Meta);
        if(Saved) {
            Panel=(UINT8 *)Saved;Origin="sony-completed-frame";SonyLogCompletedFrame(&Meta,Origin);
        } else DEBUG((DEBUG_INFO,"S2_COMPLETED_FRAME_UNAVAILABLE epoch=%u fallback=sony-panel-return\n",SONY_AUX_EPOCH));
        /* Same invalidation used by the existing SonyUiApp return readback. */
        UINT64 Ctr;__asm__ volatile("mrs %0,ctr_el0":"=r"(Ctr));
        UINTN Line=4u<<((Ctr>>16)&15u);
        __asm__ volatile("dsb sy":::"memory");
        for(UINTN A=(UINTN)Panel;A<(UINTN)Panel+SONY_PNG_PANEL_BYTES;A+=Line)
            __asm__ volatile("dc ivac,%0"::"r"(A):"memory");
        __asm__ volatile("dsb sy":::"memory");
    }
    unsigned SourceHash=0;
    if(!SonyPngPrepare(Panel,SONY_PNG_PANEL_BYTES,Raw,SONY_PNG_RAW_BYTES,&SourceHash)||
       SourceHash!=SonyPngFnv(Panel,SONY_PNG_PANEL_BYTES)) {
        DEBUG((DEBUG_INFO,"S2_PANEL_PNG_SKIPPED source=%a cause=raster-changed\n",Origin));goto Done;
    }
    if(EFI_ERROR(gBS->AllocatePool(EfiLoaderData,SONY_PNG_OUTPUT_BOUND,(VOID **)&Packed))) {
        DEBUG((DEBUG_INFO,"S2_PANEL_PNG_SKIPPED source=%a cause=output-allocation\n",Origin));goto Done;
    }
    unsigned Bytes=SonyPngBuild(Raw,SONY_PNG_RAW_BYTES,Packed,SONY_PNG_OUTPUT_BOUND,&SonyFrameDeflateState);
    if(!Bytes) {
        DEBUG((DEBUG_INFO,"S2_PANEL_PNG_SKIPPED source=%a cause=encoder\n",Origin));goto Done;
    }
    unsigned Hash=SonyPngFnv(Packed,Bytes);
    DEBUG((DEBUG_INFO,"S2_PANEL_PNG_AUX width=1080 height=1920 stride=3240 bytes=%u fnv32=%08x source_fnv32=%08x source=%a full_resolution=1 lossless=1\n",Bytes,Hash,SourceHash,Origin));
    Result=SonyRuntimeAuxWrite(2,Packed,Bytes);
Done:
    if(Packed)gBS->FreePool(Packed);
    if(Synthetic)gBS->FreePool(Synthetic);
    return Result;
}
