// SPDX-License-Identifier: MIT
#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/SerialPortLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "LoaderContext.h"
#include "LoaderJump.h"
#include "KernelStage.h"
#include "SonyUfsPrepare.h"
#include "SonyUsbRun.h"
#include "SonyUsbResidentHandoff.h"
STATIC VOID SonyDisplaySmmuEmitProperties(VOID);
#include "XnuBoot.h"
#include "SonyFreshDisplay.h"
#include "SonyOsmUefi.h"
#include "SonyPasWatchdogUefi.h"
#include "SonyRuntimeAux.h"
#include "SonyGpuBootTrace.h"
#include "SonyGpuResidentUefi.h"
#define XZPIOS_UEFI_LOG_TRANSPORT
#include "SonyLogTransport.h"
#include "SonyNpaCaptureUefi.h"
#include "SonyReturnFrame.h"
#include "SonyTouchNativeRun.h"
#include "SonyTouchNativeSessionUefi.h"
#include "SonyWledSample.h"
static int SonyWledPmicRead(void *context, unsigned sid, unsigned address, unsigned char *bytes, unsigned count) {
    unsigned apid;
    return sony_pmic_observer_read(context, sid, address, count, bytes, &apid);
}
static void SonyWledHandoffRead(void) {
    SONY_PMIC_OBSERVER_OPS bus={NULL,SonySessionLoad,SonySessionWrite,SonySessionNow};
    SonyWledSample sample=sony_wled_sample(SonyWledPmicRead,&bus);
    DEBUG((DEBUG_INFO,"SONY_DISPLAY_WLED stage=handoff valid=%x enable=%x fault=%x sink=%x brightness=%u,%u,%u writes=0\n",
        sample.valid,sample.enable,sample.fault,sample.sink,sample.brightness[0],sample.brightness[1],sample.brightness[2]));
}

#include "SonyTouchGicUefi.h"
STATIC BOOLEAN SonyTouchNativePrepared;
#define GIC_STAGE_TAG "_M2RO83"
#include "GicPrepare.h"

VOID resident_payload_stub (VOID);
STATIC UINT8 MapBuffer[65536];
STATIC UINT64 SavedTcr, SavedSctlr;
UINT64 KernelEntryState[6];

STATIC EFI_STATUS CleanArena (VOID) {
  UINT64 Ctr;
  __asm__ volatile ("mrs %0, ctr_el0" : "=r" (Ctr));
  const UINTN Line = 4U << ((Ctr >> 16) & 15);
  if (Line > 4096)return EFI_UNSUPPORTED;
  SONY_GPU_CACHE_SPAN Writable[SONY_GPU_PAS_SPANS+1];
  const unsigned Count=SonyGpuWritableCacheSpans(SonyPasSpans,
      SonyGpuReady?SONY_GPU_PAS_SPANS:0,Writable);
  for (unsigned Index=0;Index<Count;++Index) {
    for (UINTN Address=Writable[Index].First;Address<Writable[Index].End;Address+=Line)
      __asm__ volatile ("dc cvac, %0" :: "r" (Address) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
  return EFI_SUCCESS;
}

STATIC EFI_STATUS CheckMap (CONST CHAR8 *Phase) {
  UINTN Size=sizeof(MapBuffer), Key=0, DescSize=0, Offset;
  UINT32 Version=0;
  EFI_STATUS Status;
  EFI_MEMORY_DESCRIPTOR *Desc;
  Status=gBS->GetMemoryMap (&Size,(EFI_MEMORY_DESCRIPTOR *)MapBuffer,&Key,&DescSize,&Version);
  DEBUG ((DEBUG_INFO,"S2_MAP %a status=%r bytes=%lx key=%lx desc=%lx version=%u\n",Phase,Status,Size,Key,DescSize,Version));
  if (EFI_ERROR(Status) || DescSize<sizeof(EFI_MEMORY_DESCRIPTOR) || Size%DescSize) return EFI_COMPROMISED_DATA;
  for (Offset=0;Offset<Size;Offset+=DescSize) {
    UINT64 End;
    Desc=(EFI_MEMORY_DESCRIPTOR *)(MapBuffer+Offset);
    End=Desc->PhysicalStart+EFI_PAGES_TO_SIZE(Desc->NumberOfPages);
    DEBUG ((DEBUG_INFO,"S2_MEM type=%u base=%lx end=%lx attr=%lx\n",Desc->Type,Desc->PhysicalStart,End,Desc->Attribute));
    if (End<Desc->PhysicalStart) return EFI_COMPROMISED_DATA;
    if (Desc->Type==EfiConventionalMemory && (Desc->PhysicalStart<0xa0200000 || End>0xa4000000)) return EFI_COMPROMISED_DATA;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI SonyTouchResidentBody (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
  EFI_STATUS Status;
  EFI_STATUS DiagnosticStatus=EFI_SUCCESS;
  EFI_PHYSICAL_ADDRESS Address, Scratch;
  UINT64 Sre,Tcr,Sctlr,Midr;
  UINTN Index;
  DEBUG ((DEBUG_INFO,"XZPIOS_S2_APP_ENTER_M2RO83 handle=%p bs=%p\n",ImageHandle,SystemTable->BootServices));
  SonyRuntimeAuxBegin();
  SonyGpuPanelStage("resident-entry",L"GPU 04  Stage XNU and allocate RAM");
  Status=StageKernel();
  if (EFI_ERROR(Status)) return Status;
  Status=CheckMap("before");
  if (EFI_ERROR(Status)) return Status;
  Address=0xffcc0000;
  Status=gBS->AllocatePages(AllocateAddress,EfiLoaderData,1,&Address);
  DEBUG ((DEBUG_INFO,"S2_PROTECTED_ALLOC status=%r\n",Status));
  if (Status!=EFI_NOT_FOUND) return EFI_COMPROMISED_DATA;
  Address=0xa0800000;
  Status=gBS->AllocatePages(AllocateAddress,EfiLoaderData,2048,&Address);
  DEBUG ((DEBUG_INFO,"S2_WINDOW_ALLOC status=%r base=%lx bytes=800000\n",Status,Address));
  if (EFI_ERROR(Status) || Address!=0xa0800000) return EFI_OUT_OF_RESOURCES;
  for (Index=0;Index<64;Index++) {
    ((volatile UINT64 *)(UINTN)Address)[Index]=0x5352494f53000000ULL+Index;
    ((volatile UINT64 *)(UINTN)(Address+0x800000-512))[Index]=0x5352494f53100000ULL+Index;
  }
  __asm__ volatile ("mrs %0, S3_0_C12_C12_5" : "=r"(Sre));
  if (!(Sre&1)) {
    Sre|=1;
    __asm__ volatile("msr S3_0_C12_C12_5,%0\nisb"::"r"(Sre):"memory");
    __asm__ volatile("mrs %0,S3_0_C12_C12_5":"=r"(Sre));
  }
  DEBUG ((DEBUG_INFO,"S2_ICC_SRE=%lx\n",Sre));
  if (!(Sre&1)) return EFI_UNSUPPORTED;
  __asm__ volatile("mrs %0,tcr_el1":"=r"(SavedTcr));
  __asm__ volatile("mrs %0,sctlr_el1":"=r"(SavedSctlr));
  SonyGpuPanelStage("ufs-prepare",L"GPU 05  Prepare UFS");
  Status=SonyUfsPrepare();
  if (EFI_ERROR(Status)) return Status;
  UINT64 UsbMidr;
  __asm__ volatile("mrs %0,midr_el1" : "=r"(UsbMidr));
  if (UsbMidr==0x51af8014) {
    UINT64 Mpidr;
    __asm__ volatile("mrs %0,mpidr_el1":"=r"(Mpidr));
    if ((Mpidr & 0xffffff) != 0) return EFI_UNSUPPORTED;
    SonyGpuPanelStage("watchdog-probe",L"GPU 06  Verify watchdog");
    Status=SonyPasWatchdogProbeUefi();
    if (EFI_ERROR(Status)) return Status;
  }
  if (UsbMidr==0x51af8014) {
    SonyTouchNativePrepared=TRUE;
    SonyGpuPanelStage("touch-prepare",L"GPU 07  Prepare Sony touch");
    Status=SonyTouchNativePrepare();
    if(!EFI_ERROR(Status))SonyWledHandoffRead();
    if (EFI_ERROR(Status)) return Status;
  }
  SonyGpuPanelStage("npa-capture",L"GPU 08  Read Sony RPM cache");
  SonyNpaCaptureReadOnly();
  SonyGpuPanelStage("xnu-dt",L"GPU 09  Build XNU device tree");
  Status=PrepareXnuBoot(SonyTouchNativePrepared);
  if (EFI_ERROR(Status)) return Status;
  { UINT64 ProbeMidr; __asm__ volatile("mrs %0,midr_el1":"=r"(ProbeMidr)); CHAR8 *Cmd=((XNU_BOOT_ARGS *)(UINTN)XNU_ARGS)->CommandLine; if(ProbeMidr==0x51af8014)AsciiSPrint(Cmd,1024,"-progress serial=3 mirror-console=1 disable-uart-irq=1 debug=8 cpus=8 rd=uuid boot-uuid=F8732E2C-21F9-4216-B8F2-93B289C980D1 loader_return_after=900 development-unsealed-root=1 aks-endpoint=0 sony_ufs_publish=1 sony_m2_root_audit=1 sony_m2_data_audit=1 sony_m2_persist=1 sony_return_on_panic=1 sony_m2_crash_trace=1 sony_display=1 sony_watchdog=1 display-scanout-capture=1 sony_m2_apple_exec=1 launchdsuffix=release -apfs_shared_datavolume imageboot-attach=file:///usr/standalone/firmware/Cryptex1/SystemOS.dmg imageboot-mountpoint=/private/preboot/Cryptexes imageboot-fstype=apfs imageboot-volume-uuid=4A77BA00-2826-44C4-B883-1FA92AC36880 imageboot-parent-role=preboot imageboot-parent-mountpoint=/private/preboot imageboot-probe=/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64 sony_m2_late_services=1 sony_m2_initial_setup=2 gpu-performance-observe=1 gpu-md=1 sony_boot_progress=0 input-report-trace=1"); if(ProbeMidr!=0x51af8014)AsciiStrCatS(Cmd,1024," aks-endpoint=0 sony_m2_cow_selftest=1 sony_m2_stackshot_selftest=1 sony_m2_stackshot_budget_selftest=1"); UINTN Used=AsciiStrLen(Cmd); if(Used>=1024 || 1024-Used<sizeof(" sony_ufs_context=0xFFFFFFFFFFFFFFFF ufs_native_slots=2 sony_m2_probe_delay=4294967295"))return EFI_BAD_BUFFER_SIZE; AsciiSPrint(Cmd+Used,1024-Used," sony_ufs_context=0x%lx ufs_native_slots=2 sony_m2_probe_delay=%u",SonyUfsContextPa,ProbeMidr==0x51af8014?8:40); }
  Status=SonyGpuResidentPrepare((VOID *)(UINTN)XNU_DT,
    ((XNU_BOOT_ARGS *)(UINTN)XNU_ARGS)->DeviceTreeLength);
  if(EFI_ERROR(Status))return Status;
  Status=SonyCpuOsmHandoff((VOID *)(UINTN)XNU_DT,
    ((XNU_BOOT_ARGS *)(UINTN)XNU_ARGS)->DeviceTreeLength);
  if(EFI_ERROR(Status)){if(SonyGpuReady)SonyGpuColdReset();return Status;}
  Status=SonyFreshPrepare(SonyGpuReady);
  if(EFI_ERROR(Status)){(VOID)SonyFreshRelease();if(SonyGpuReady)SonyGpuColdReset();return Status;}
  SonyGpuTraceCheckpoint("gic-prepare");
  Status=PrepareGicForKernel();
  if (EFI_ERROR(Status)) {(VOID)SonyFreshRelease();return Status;}
  SonyGpuTraceCheckpoint("gic-ready");
  if(SonyTouchNativePrepared){Status=SonyTouchGicPrepare();if(EFI_ERROR(Status)){(VOID)SonyFreshRelease();return Status;}}
  DEBUG ((DEBUG_INFO,"S2_HANDOFF_BEGIN_M2RO83 TCR=%lx SCTLR=%lx\n",SavedTcr,SavedSctlr));
  if (loader_save_ctx()==0) {
    if (loader_ctx[CTX_SP]<0xa3fc0000 || loader_ctx[CTX_SP]>=0xa4000000) {(VOID)SonyFreshRelease();return EFI_COMPROMISED_DATA;}
    SonyGpuTraceCheckpoint("arena-clean");
    Status=CleanArena();
    if (EFI_ERROR(Status)) {
      (VOID)SonyFreshRelease();
      if (SonyGpuReady)SonyGpuColdReset();
      return Status;
    }
    SonyGpuTraceCheckpoint("arena-cleaned");
    Status=SonyFreshFinish();
    if(EFI_ERROR(Status)){(VOID)SonyFreshRelease();if(SonyGpuReady)SonyGpuColdReset();return Status;}
    SonyUsbSnapshotBootLog();
    FlushXnu();
    if(SonyTouchNativePrepared){Status=SonyTouchNativeEnter();if(EFI_ERROR(Status)){(VOID)SonyFreshRelease();return Status;}SonyTouchGicNativeEntered=TRUE;}
    Status=SonyInitCompletedFrame();if(EFI_ERROR(Status)){(VOID)SonyFreshRelease();return Status;}
    SonyUsbEnteredKernel=TRUE;
    SonyGpuTraceCheckpoint("jump-xnu");
    jump_to_kernel(XNU_ENTRY,XNU_ARGS);
  }
  Status=SonyGpuResidentReturn();
  if(EFI_ERROR(Status)){(VOID)SonyFreshRelease();return Status;}
  { EFI_STATUS DispRel=SonyFreshRelease(); if(EFI_ERROR(DispRel)&&!EFI_ERROR(DiagnosticStatus))DiagnosticStatus=DispRel; }
  const EFI_STATUS UsbFence=SonyUsbFenceOnReturn();
  if(SonyTouchNativePrepared){SonyTouchNativeReturned(loader_ctx[CTX_REASON]);(VOID)SonyTouchGicMaskReturned();}
  __asm__ volatile("mrs %0,tcr_el1":"=r"(Tcr));
  __asm__ volatile("mrs %0,sctlr_el1":"=r"(Sctlr));
  DEBUG ((DEBUG_INFO,"S2_XNU_RETURN_M2RO83 reason=%lx code=%lx elr=%lx far=%lx lr=%lx sp=%lx\n",
    loader_ctx[CTX_REASON],loader_ctx[CTX_ESR],loader_ctx[CTX_ELR],loader_ctx[CTX_FAR],loader_ctx[CTX_LR],loader_ctx[CTX_KSP]));
  DEBUG ((DEBUG_INFO,"S2_RESTORED TCR=%lx SCTLR=%lx\n",Tcr,Sctlr));
  if (loader_ctx[CTX_LOG_PA]>=XNU_BASE && loader_ctx[CTX_LOG_PA]<XNU_BASE+XNU_SIZE && loader_ctx[CTX_LOG_LEN]<=XNU_BASE+XNU_SIZE-loader_ctx[CTX_LOG_PA]) {
    UINTN Length=(UINTN)loader_ctx[CTX_LOG_LEN];
    DEBUG ((DEBUG_INFO,"S2_XNU_LOG_BEGIN_M2RO83 total_bytes=%lu transport=zlib-full\n",(UINT64)Length));
    Status=SonyExportKernelLog((UINT8 *)(UINTN)loader_ctx[CTX_LOG_PA],Length);
    if(EFI_ERROR(Status))DiagnosticStatus=Status;
    DEBUG ((DEBUG_INFO,"\nS2_XNU_LOG_END_M2RO83\n"));
  } else {
    DiagnosticStatus=EFI_COMPROMISED_DATA;
    DEBUG((DEBUG_ERROR,"S2_XNU_LOG_AUX_INVALID_RANGE\n"));
  }
  Status=SonyExportReturnFrame();
  if(EFI_ERROR(Status)&&!EFI_ERROR(DiagnosticStatus))DiagnosticStatus=Status;
  SonyNpaExportReadOnly();
  Status=SonyUfsFinish();
  DEBUG ((DEBUG_INFO,"M2B3_UEFI_FINISH status=%r\n",Status));
  if(EFI_ERROR(Status))return Status;
  /* The retained log and panel export only read frozen XNU data. If USB
   * still owns DMA, return before testing or freeing any loader memory. */
  if(EFI_ERROR(UsbFence))return UsbFence;
  DEBUG ((DEBUG_INFO,"S2_KERNEL_REGS_M2RO83 SCTLR=%lx TCR=%lx TTBR0=%lx TTBR1=%lx MAIR=%lx MMFR0=%lx\n",KernelEntryState[0],KernelEntryState[1],KernelEntryState[2],KernelEntryState[3],KernelEntryState[4],KernelEntryState[5]));
  if (loader_ctx[CTX_REASON]!=0 ||
      Tcr!=SavedTcr || Sctlr!=SavedSctlr || !SystemTable->BootServices) return EFI_COMPROMISED_DATA;
  for (Index=0;Index<64;Index++) {
    if (((volatile UINT64 *)0xa0800000)[Index]!=0x5352494f53000000ULL+Index ||
        ((volatile UINT64 *)(0xa1000000-512))[Index]!=0x5352494f53100000ULL+Index) return EFI_COMPROMISED_DATA;
  }
  Status=CheckMap("after");
  if (EFI_ERROR(Status)) return Status;
  Scratch=0;
  Status=gBS->AllocatePages(AllocateAnyPages,EfiLoaderData,1,&Scratch);
  DEBUG ((DEBUG_INFO,"S2_POST_RETURN_ALLOC status=%r base=%lx\n",Status,Scratch));
  if (EFI_ERROR(Status)) return Status;
  Status=gBS->FreePages(Scratch,1);
  if (EFI_ERROR(Status)) return Status;
  Status=gBS->FreePages(0xa0800000,2048);
  if (EFI_ERROR(Status)) return Status;
  DEBUG((DEBUG_INFO,"S2_RETURN_CHECKS_COMPLETED diagnostic=%r\n",DiagnosticStatus));
  if(EFI_ERROR(DiagnosticStatus))return DiagnosticStatus;
  DEBUG ((DEBUG_INFO,"XZPIOS_S2_XNU_RETURN_PASS_M2RO83\n"));
  return EFI_SUCCESS;
}

EFI_STATUS EFIAPI ResidentAppEntry(EFI_HANDLE ImageHandle,EFI_SYSTEM_TABLE *SystemTable){
 EFI_STATUS Primary=SonyTouchResidentBody(ImageHandle,SystemTable);
 EFI_STATUS DispClean=SonyFreshRelease();
 if(EFI_ERROR(DispClean) && !EFI_ERROR(Primary))Primary=DispClean;
 EFI_STATUS Usb=SonyUsbEnteredKernel ? EFI_SUCCESS : SonyUsbCancelReset();
 EFI_STATUS Ufs=SonyUfsFinish();
 if(EFI_ERROR(Usb) && !EFI_ERROR(Primary))Primary=Usb;
 EFI_STATUS Touch=EFI_SUCCESS;
 if(SonyTouchNativePrepared){
  Touch=SonyTouchGicMaskReturned();
  if(!EFI_ERROR(Touch))Touch=SonyTouchNativeFinish();
  if(!EFI_ERROR(Touch))Touch=SonyTouchGicFinish();
 }
 DEBUG((DEBUG_INFO,"SONY_TOUCH_WRAPPER_RESULT primary=%r ufs=%r touch=%r\n",Primary,Ufs,Touch));
 if(EFI_ERROR(Primary))return Primary;
 if(EFI_ERROR(Ufs))return Ufs;
 return Touch;
}
