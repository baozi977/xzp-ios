/* SPDX-License-Identifier: MIT
 * Full kernel-log export in the existing retained console. The compressor's
 * worst-case output has separate scratch space; only a complete, fitting
 * zlib stream is copied to the retained console.
 *
 * ro146 isolated copy: uses SDEFL_LVL_MAX (8) for higher zlib compression ratio.
 */
#pragma once
#ifdef XZPIOS_UEFI_LOG_TRANSPORT
#define SONY_UEFI_SDEFL
#define assert(value) ASSERT(value)
#define memcpy(destination,source,length) CopyMem(destination,source,length)
#define memset(destination,value,length) SetMem(destination,length,value)
#define size_t UINTN
#ifndef CHAR_BIT
#define CHAR_BIT 8
#define SONY_DEFINED_CHAR_BIT
#endif
#endif
#define SDEFL_IMPLEMENTATION
#include "sdefl.h"
#undef SDEFL_IMPLEMENTATION
#ifdef XZPIOS_UEFI_LOG_TRANSPORT
#undef assert
#undef memcpy
#undef memset
#undef size_t
#ifdef SONY_DEFINED_CHAR_BIT
#undef CHAR_BIT
#undef SONY_DEFINED_CHAR_BIT
#endif
#endif

#define SONY_DEFLATE_INPUT_MAX 4194304u
/* Each 256 KiB compression block can require five separate 65535-byte
 * stored blocks. The upstream bound misses that fragmentation at 4 MiB.
 * Reserve 32 bytes per compression block plus 64 bytes for alignment/framing. */
#define SONY_DEFLATE_SCRATCH_BYTES (SONY_DEFLATE_INPUT_MAX + 32u*((SONY_DEFLATE_INPUT_MAX+262143u)/262144u) + 64u)
static unsigned SonyLogDeflateBound(unsigned length) {
    if(length>SONY_DEFLATE_INPUT_MAX)return 0;
    return length+32u*((length+262143u)/262144u)+64u;
}
static unsigned SonyLogDeflate(const unsigned char *input,unsigned length,
    unsigned char *output,unsigned capacity,struct sdefl *state) {
    if(length>SONY_DEFLATE_INPUT_MAX || !output || !state || (!input&&length))return 0;
    unsigned required=SonyLogDeflateBound(length);
    if(!required || required>capacity)return 0;
    if(!length) {
        /* The pinned encoder omits a DEFLATE block for empty input. */
        static const unsigned char empty[8]={0x78,0x01,0x03,0x00,0x00,0x00,0x00,0x01};
        for(unsigned i=0;i<sizeof(empty);i++)output[i]=empty[i];
        return sizeof(empty);
    }
    int count=zsdeflate(state,output,input,(int)length,SDEFL_LVL_MAX);
    return count>0 && (unsigned)count<=required ? (unsigned)count : 0;
}

#ifdef XZPIOS_UEFI_LOG_TRANSPORT
#include "SonyRuntimeAux.h"
static EFI_STATUS SonyExportKernelLog(const UINT8 *Input,UINTN Length) {
    #if 0xa0801000ULL+SONY_DEFLATE_SCRATCH_BYTES>0xa1000000ULL-512ULL
    #error Sony kernel-log scratch exceeds reserved return window
    #endif
    UINT8 *Packed=(UINT8 *)(UINTN)0xa0801000;
    static struct sdefl State;
    if(!Length||Length>SONY_DEFLATE_INPUT_MAX)return EFI_BAD_BUFFER_SIZE;
    unsigned Count=SonyLogDeflate(Input,(unsigned)Length,Packed,SONY_DEFLATE_SCRATCH_BYTES,&State);
    if(!Count)return EFI_COMPROMISED_DATA;
    DEBUG((DEBUG_INFO,"S2_XNU_LOG_AUX bytes=%lu packed=%u fnv32=%08x codec=zlib\n",(UINT64)Length,Count,SonyAuxFnv(Input,(unsigned)Length)));
    return SonyRuntimeAuxWrite(1,Packed,Count);
}
#endif
