// SPDX-License-Identifier: MIT
#pragma once
#include <Library/ArmLib.h>
#include <Protocol/Cpu.h>

extern EFI_STATUS sony_display_protocols_install(EFI_BOOT_SERVICES *, VOID *, BOOLEAN);
extern EFI_STATUS sony_display_protocols_uninstall(EFI_BOOT_SERVICES *);
extern EFI_STATUS sony_display_cpu_services(EFI_BOOT_SERVICES *, EFI_CPU_ARCH_PROTOCOL **);
extern INT32 bridge_display_dma_prepare(EFI_BOOT_SERVICES *, VOID *);
extern INT32 bridge_display_dma_finish(VOID *, UINT64, UINT64);
extern INT32 bridge_display_dma_release(UINT32 *, UINT64 *);

STATIC UINT32 *SonyFreshStatus;
STATIC BOOLEAN SonyFreshEntered;
STATIC BOOLEAN SonyFreshReleased;
STATIC EFI_STATUS SonyFreshReleaseStatus = EFI_SUCCESS;

UINT32 sony_resident_tree_capacity(VOID *Tree) {
  if (Tree != (VOID *)(UINTN)XNU_DT || XNU_ARGS <= XNU_DT ||
      XNU_ARGS - XNU_DT > MAX_UINT32) return 0;
  return (UINT32)(XNU_ARGS - XNU_DT);
}

STATIC VOID SonyDisplaySmmuEmitProperties(VOID) {
  STATIC CONST UINT8 BlankHandoff[4288] = {0};
  STATIC CONST UINT8 BlankContext[128] = {0};
  CONST UINT64 Reg[] = {0x0c900000,0x90000,0x0cd00000,0x40000,0x0c8c0000,0x40000};
  CONST UINT32 Irqs[] = {115,0,295,1,298,1,299,1,300,1,276,1,277,1,279,1,280,1,
      281,1,282,1,283,1,284,1,285,1,286,1,287,1,288,1,292,1,293,1,294,1,304,1};
  DtProp("reg",Reg,sizeof(Reg));
  DtU32("interrupt-parent",SONY_USB_GIC_HANDLE);
  DtProp("interrupts",Irqs,sizeof(Irqs));
  if ((UINTN)DtCursor + sizeof(BlankHandoff) + sizeof(BlankContext) + 2048 >= XNU_ARGS) return;
  DtProp("qcom,display-smmu-handoff",BlankHandoff,sizeof(BlankHandoff));
  DtProp("qcom,display-smmu-observed",BlankContext,sizeof(BlankContext));
  SonyFreshStatus = (UINT32 *)(VOID *)(DtCursor + 36);
  DtU32("qcom,display-smmu-status", 0);
}

STATIC EFI_STATUS SonyFreshRelease(VOID) {
  if (ArmReadMidr() != 0x51af8014U) return EFI_SUCCESS;
  if (!SonyFreshEntered) return EFI_SUCCESS;
  if (SonyFreshReleased) return SonyFreshReleaseStatus;
  UINT32 Complete = 0;
  UINT64 LastErr = 0;
  INT32 Rc = bridge_display_dma_release(&Complete, &LastErr);
  EFI_STATUS UninstallRc = sony_display_protocols_uninstall(gBS);
  SonyFreshReleased = TRUE;
  if (Rc != 0 || !Complete || LastErr != 0) {
    SonyFreshReleaseStatus = EFI_DEVICE_ERROR;
  } else if (EFI_ERROR(UninstallRc)) {
    SonyFreshReleaseStatus = UninstallRc;
  } else {
    SonyFreshReleaseStatus = EFI_SUCCESS;
  }
  DEBUG((DEBUG_INFO, "SONY_DISPLAY_FRESH_RELEASE rc=%d complete=%u err=%lx uninstall=%r\n",
         Rc, Complete, LastErr, UninstallRc));
  return SonyFreshReleaseStatus;
}

STATIC EFI_STATUS SonyFreshPrepare(BOOLEAN RpmTakeoverReady) {
  if (ArmReadMidr() != 0x51af8014U) {
    EFI_GUID ClockGuid = {0x241afae6, 0x885f, 0x4f6c, {0xa7, 0xea, 0xc2, 0x8e, 0xab, 0x79, 0xc3, 0xe5}};
    EFI_GUID CpuGuid = EFI_CPU_ARCH_PROTOCOL_GUID;
    VOID *FoundClock = NULL;
    VOID *FoundCpu = NULL;
    EFI_CPU_ARCH_PROTOCOL *DirectCpu = NULL;
    EFI_STATUS SmokeRc = sony_display_protocols_install(gBS, (VOID *)(UINTN)XNU_DT, FALSE);
    if (EFI_ERROR(SmokeRc)) return SmokeRc;
    SmokeRc = gBS->LocateProtocol(&ClockGuid, NULL, &FoundClock);
    if (EFI_ERROR(SmokeRc) || !FoundClock) {
      (VOID)sony_display_protocols_uninstall(gBS);
      return EFI_NOT_FOUND;
    }
    if (!EFI_ERROR(gBS->LocateProtocol(&CpuGuid, NULL, &FoundCpu)) || FoundCpu != NULL) {
      (VOID)sony_display_protocols_uninstall(gBS);
      return EFI_SECURITY_VIOLATION;
    }
    SmokeRc = sony_display_cpu_services(gBS, &DirectCpu);
    if (EFI_ERROR(SmokeRc) || !DirectCpu || !DirectCpu->FlushDataCache || !DirectCpu->SetMemoryAttributes) {
      (VOID)sony_display_protocols_uninstall(gBS);
      return EFI_DEVICE_ERROR;
    }
    SmokeRc = sony_display_protocols_uninstall(gBS);
    if (EFI_ERROR(SmokeRc)) return SmokeRc;
    DEBUG((DEBUG_INFO, "SONY_DISPLAY_QEMU_PROTOCOL_SMOKE rc=0\n"));
    return EFI_SUCCESS;
  }
  if (!SonyFreshStatus) return EFI_BUFFER_TOO_SMALL;
  SonyFreshEntered = TRUE;
  SonyFreshReleased = FALSE;
  SonyFreshReleaseStatus = EFI_SUCCESS;
  EFI_STATUS ProtoStatus = sony_display_protocols_install(gBS, (VOID *)(UINTN)XNU_DT, RpmTakeoverReady);
  if (EFI_ERROR(ProtoStatus)) {
    DEBUG((DEBUG_ERROR, "SONY_DISPLAY_PROTOCOLS_INSTALL rc=%r\n", ProtoStatus));
    (VOID)SonyFreshRelease();
    return ProtoStatus;
  }
  INT32 Rc = bridge_display_dma_prepare(gBS, (VOID *)(UINTN)XNU_DT);
  DEBUG((DEBUG_INFO, "SONY_DISPLAY_FRESH_PREPARE rc=%d state=%u\n", Rc, *SonyFreshStatus));
  if (Rc || *SonyFreshStatus) {
    (VOID)SonyFreshRelease();
    return EFI_NOT_READY;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS SonyFreshFinish(VOID) {
  if (ArmReadMidr() != 0x51af8014U) return EFI_SUCCESS;
  INT32 Rc = bridge_display_dma_finish((VOID *)(UINTN)XNU_DT, 0x9d400000, 0x5ef000);
  DEBUG((DEBUG_INFO, "SONY_DISPLAY_FRESH_FINISH rc=%d state=%u\n", Rc, *SonyFreshStatus));
  if (Rc || (*SonyFreshStatus != 5 && *SonyFreshStatus != 6)) {
    (VOID)SonyFreshRelease();
    return EFI_DEVICE_ERROR;
  }
  return EFI_SUCCESS;
}
