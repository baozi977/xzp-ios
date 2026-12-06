// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <Library/ArmSmcLib.h>
#include <Library/CacheMaintenanceLib.h>
// Clang's freestanding aggregate copies may call memmove. EDK CopyMem has
// the required overlap semantics; keep it in the same Resident link unit.
VOID *memmove(VOID *Destination,CONST VOID *Source,UINTN Bytes) {
 return CopyMem(Destination,Source,Bytes);
}
extern UINT32 sony_npa_captured_next_id(VOID);
extern UINT32 sony_glink_find_services(UINT64 *);
extern BOOLEAN sony_resident_rpm_fence_begin(UINT64,UINT64,UINT64);
extern BOOLEAN sony_resident_rpm_fence_check(VOID *,UINT64);
extern VOID sony_resident_rpm_fence_end(VOID);
extern INT32 sony_gpu_bind_tree(VOID *,UINT32);
extern INT32 bridge_gpu_prepare(EFI_BOOT_SERVICES *,VOID *);
extern INT32 bridge_gpu_takeover(VOID *,UINT64,UINT64);
extern INT32 bridge_gpu_stop(VOID);
#include "SonyGpuCachePlan.h"
extern INT32 bridge_gpu_pas_cache_exclusions(UINT64 *, unsigned);
STATIC SONY_GPU_CACHE_SPAN SonyPasSpans[SONY_GPU_PAS_SPANS];
STATIC BOOLEAN SonyGpuEntered,SonyGpuReady;
STATIC UINT32 SonyGpuNextId;
UINT32 sony_gpu_rpm_next_id(VOID){return SonyGpuNextId;}
INT32 sony_gpu_owner_check(VOID){return sony_resident_rpm_fence_check(NULL,SONY_AUX_EPOCH)?1:0;}
VOID sony_gpu_smc_checkpoint(unsigned Phase,UINT64 Function,UINT64 A,UINT64 B) {
 DEBUG((DEBUG_INFO,"SONY_GPU_SMC run=%a phase=%u function=%lx a=%lx b=%lx\n",SONY_USB_RUN,Phase,Function,A,B));
 SonyGpuTraceCheckpoint(Phase ? "scm-return" : "scm-enter");
 WriteBackDataCacheRange((VOID *)(UINTN)0xffcc0000,0x40000);
}
STATIC VOID SonyGpuColdReset(VOID) {
 WriteBackDataCacheRange((VOID *)(UINTN)0xffcc0000,0x40000);
 ARM_SMC_ARGS A={0};A.Arg0=0xc2000901;A.Arg1=1;ArmCallSmc(&A);
 A.Arg0=0xc2000902;A.Arg1=1;A.Arg2=A.Arg3=A.Arg4=A.Arg5=A.Arg6=A.Arg7=0;ArmCallSmc(&A);
 *(volatile UINT32 *)(UINTN)0x010ac000=0;__asm__ volatile("dsb sy":::"memory");
 for(;;)__asm__ volatile("wfe");
}
STATIC EFI_STATUS SonyGpuResidentPrepare(VOID *Tree,UINT32 Bytes) {
 UINT64 Midr,OldServices=0;__asm__ volatile("mrs %0,midr_el1":"=r"(Midr));
 if(Midr!=0x51af8014){DEBUG((DEBUG_INFO,"SONY_GPU_RESIDENT hardware=not-executed\n"));return EFI_SUCCESS;}
 if(SonyGpuEntered)return EFI_ALREADY_STARTED;
 SonyGpuEntered=TRUE;SonyGpuNextId=sony_npa_captured_next_id();
 SonyGpuPanelStage("glink-discovery",L"GPU 10  Find Sony GLINK");
 UINT32 Discovery=sony_glink_find_services(&OldServices);
 DEBUG((DEBUG_INFO,"SONY_GPU_DISCOVERY run=%a status=%u old_services=%lx next_id=%u\n",SONY_USB_RUN,Discovery,OldServices,SonyGpuNextId));
 SonyGpuPanelStage("rpm-fence",L"GPU 11  Verify RPM channel ownership");
 if(Discovery || !SonyGpuNextId || sony_gpu_bind_tree(Tree,Bytes) ||
    !sony_resident_rpm_fence_begin(SONY_AUX_EPOCH,(UINT64)(UINTN)gBS,OldServices))return EFI_NOT_READY;
 const SonyPasWatchdogIo Io={&SonyPasWatchdogState,SonyPasWatchdogRead,SonyPasWatchdogWrite};
 UINT32 Guard=sony_pas_watchdog_begin(&Io,SONY_AUX_EPOCH,2,&SonyPasWatchdogLast);
 if(Guard){sony_resident_rpm_fence_end();return EFI_NOT_READY;}
 DEBUG((DEBUG_INFO,"SONY_GPU_PREPARE run=%a watchdog=31s policy=Sony-new-boot\n",SONY_USB_RUN));
 SonyGpuTraceCheckpoint("bridge-prepare");
 INT32 Prepared=bridge_gpu_prepare(gBS,Tree),Taken=-1;
 if(!Prepared) {
  SonyGpuTraceCheckpoint("gpu-takeover");
  Taken=bridge_gpu_takeover(Tree,XNU_BASE,XNU_SIZE);
 }
 DEBUG((DEBUG_INFO,"SONY_GPU_RESULT run=%a prepare=%d takeover=%d\n",SONY_USB_RUN,Prepared,Taken));
 if(Prepared || Taken){
  // A partial PAS/power transaction must retain all reservations until reset.
  DEBUG((DEBUG_ERROR,"SONY_GPU_RESET_REQUIRED run=%a\n",SONY_USB_RUN));
  SonyGpuTraceCheckpoint("gpu-reset-required");SonyGpuColdReset();
 }
 UINT32 Closed=sony_pas_watchdog_end(SONY_AUX_EPOCH,2,0,&SonyPasWatchdogLast);
 if(Closed)SonyGpuColdReset();
 UINT64 Bounds[2*SONY_GPU_PAS_SPANS];
 if (bridge_gpu_pas_cache_exclusions(Bounds,2*SONY_GPU_PAS_SPANS))SonyGpuColdReset();
 for (unsigned Index=0;Index<SONY_GPU_PAS_SPANS;++Index) {
  SonyPasSpans[Index].First=Bounds[2*Index];
  SonyPasSpans[Index].End=Bounds[2*Index+1];
 }
 if (!SonyGpuValidateCacheExclusions(SonyPasSpans))SonyGpuColdReset();
 DEBUG((DEBUG_INFO,"SONY_GPU_PAS_CACHE_EXCLUSIONS run=%a first=%lx end=%lx second=%lx end2=%lx\n",
    SONY_USB_RUN,SonyPasSpans[0].First,SonyPasSpans[0].End,SonyPasSpans[1].First,SonyPasSpans[1].End));
 SonyGpuReady=TRUE;sony_resident_rpm_fence_end();
 SonyGpuPanelStage("gpu-ready",L"GPU 12  A540 ready, starting XNU");
 return EFI_SUCCESS;
}
STATIC EFI_STATUS SonyGpuResidentReturn(VOID) {
 if(!SonyGpuReady)return EFI_SUCCESS;
 const SonyPasWatchdogIo Io={&SonyPasWatchdogState,SonyPasWatchdogRead,SonyPasWatchdogWrite};
 if(sony_pas_watchdog_begin(&Io,SONY_AUX_EPOCH,3,&SonyPasWatchdogLast))SonyGpuColdReset();
 INT32 Status=bridge_gpu_stop();DEBUG((DEBUG_INFO,"SONY_GPU_RETURN_FENCE run=%a status=%d\n",SONY_USB_RUN,Status));
 if(Status)SonyGpuColdReset();
 if(sony_pas_watchdog_end(SONY_AUX_EPOCH,3,0,&SonyPasWatchdogLast))SonyGpuColdReset();
 return EFI_SUCCESS;
}
