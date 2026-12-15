// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#define SONY_NPA_UEFI_ABI 1
#include "SonyNpaCaptureAbi.h"
#include "SonyNpaRun.h"
STATIC UINT8 SonyNpaCache[SONY_NPA_CACHE_BYTES];
STATIC SonyNpaCaptureReport SonyNpaReport;
STATIC UINT8 SonyNpaPacked[SONY_NPA_CACHE_BYTES+96];
STATIC UINT32 SonyNpaPackedBytes,SonyNpaPackedChecksum;
STATIC UINT32 SonyNpaChecksum(CONST UINT8 *P,UINT32 Bytes) {
    UINT32 H=2166136261u;for(UINT32 I=0;I<Bytes;++I)H=(H^P[I])*16777619u;return H;
}
STATIC VOID SonyNpaCaptureReadOnly(VOID) {
    CONST UINT32 Status=sony_npa_capture(SonyNpaCache,&SonyNpaReport);
    DEBUG((DEBUG_INFO,"SONY_NPA_CAPTURE run=%a status=%u stage=%u pages=%u candidates=%u base=%lx complete=%u bytes=%u fnv32=%08x writes=0 grants=0\n",
        SonyNpaRunId,Status,SonyNpaReport.stage,SonyNpaReport.pages,SonyNpaReport.candidates,(UINT64)SonyNpaReport.base,
        SonyNpaReport.complete,SonyNpaReport.cache_bytes,SonyNpaReport.cache_fnv32));
    if(Status || !SonyNpaReport.complete || SonyNpaReport.cache_bytes!=sizeof(SonyNpaCache))return;
    STATIC struct sdefl State;
    SonyNpaPackedBytes=SonyLogDeflate(SonyNpaCache,sizeof(SonyNpaCache),SonyNpaPacked,sizeof(SonyNpaPacked),&State);
    if(SonyNpaPackedBytes)SonyNpaPackedChecksum=SonyNpaChecksum(SonyNpaPacked,SonyNpaPackedBytes);
}
STATIC VOID SonyNpaExportReadOnly(VOID) {
    /* Export after XNU returns. The native boot replay stays within its 32KiB
     * ABI; the complete result uses the separate retained-console carrier. */
    if(!SonyNpaReport.complete || !SonyNpaPackedBytes || SonyNpaPackedBytes>sizeof(SonyNpaPacked) ||
       SonyNpaReport.cache_bytes!=sizeof(SonyNpaCache) ||
       SonyNpaChecksum(SonyNpaCache,sizeof(SonyNpaCache))!=SonyNpaReport.cache_fnv32 ||
       SonyNpaChecksum(SonyNpaPacked,SonyNpaPackedBytes)!=SonyNpaPackedChecksum) {
        DEBUG((DEBUG_INFO,"SONY_NPA_EXPORT run=%a complete=0\n",SonyNpaRunId));return;
    }
    DEBUG((DEBUG_INFO,"SONY_NPA_EXPORT run=%a complete=1 raw_bytes=%u packed_bytes=%u raw_fnv32=%08x packed_fnv32=%08x codec=zlib grants=0\n",
        SonyNpaRunId,SonyNpaReport.cache_bytes,SonyNpaPackedBytes,SonyNpaReport.cache_fnv32,SonyNpaPackedChecksum));
    CONST CHAR8 Digits[]="0123456789abcdef";
    /* SerialPortDebugLib has a 256-byte formatted-message buffer. Keep the
     * complete prefix, hex and newline below that bound. */
    for(UINT32 Offset=0;Offset<SonyNpaPackedBytes;Offset+=64) {
        CHAR8 Hex[129];UINT32 Count=SonyNpaPackedBytes-Offset;if(Count>64)Count=64;
        for(UINT32 I=0;I<Count;++I){Hex[2*I]=Digits[SonyNpaPacked[Offset+I]>>4];Hex[2*I+1]=Digits[SonyNpaPacked[Offset+I]&15];}
        Hex[2*Count]=0;
        DEBUG((DEBUG_INFO,"SONY_NPA_BLOB run=%a offset=%u bytes=%u hex=%a\n",SonyNpaRunId,Offset,Count,Hex));
    }
    DEBUG((DEBUG_INFO,"SONY_NPA_CAPTURE_END run=%a bytes=%u fnv32=%08x grants=0\n",SonyNpaRunId,SonyNpaPackedBytes,SonyNpaPackedChecksum));
}
