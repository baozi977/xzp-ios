/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "SonyGpuStagePanel.h"
#include <Library/CacheMaintenanceLib.h>

// Slot 191 is emergency scratch until the normal return exporter starts.
// Existing kernel emergency capture can replace it once XNU is running.
#define SONY_GPU_TRACE_SLOT (SONY_AUX_BANKS - 1u)
#define SONY_GPU_TRACE_BASE 0xffc00000u
#define SONY_GPU_CONSOLE_BASE 0xffcc0000u

STATIC VOID SonyGpuTraceCheckpoint(CONST CHAR8 *Stage) {
    UINT64 Midr;
    __asm__ volatile("mrs %0,midr_el1" : "=r"(Midr));
    DEBUG((DEBUG_INFO,"SONY_GPU_STAGE run=%a stage=%a\n",SONY_USB_RUN,Stage));
    if (Midr != 0x51af8014) return;

    CONST volatile UINT32 *Header = (VOID *)(UINTN)SONY_GPU_CONSOLE_BASE;
    UINT32 Bytes = Header[2];
    if (Header[0] != 0x43474244u || Bytes != Header[1] || Bytes > 0x40000u - 12u) return;
    UINT32 Count = MIN(Bytes, SONY_AUX_PAYLOAD_BYTES);
    CONST UINT8 *Tail = (VOID *)(UINTN)(SONY_GPU_CONSOLE_BASE + 12u + Bytes - Count);
    unsigned Slot = SONY_GPU_TRACE_SLOT;
    if (SonyAuxWrite((VOID *)(UINTN)SONY_GPU_TRACE_BASE, SONY_AUX_REGION_BYTES, &Slot,
                     SonyAuxRunId, 3, Tail, Count, SONY_AUX_EPOCH) == 1)
        WriteBackDataCacheRange((VOID *)(UINTN)(SONY_GPU_TRACE_BASE + SONY_GPU_TRACE_SLOT * SONY_AUX_BANK_BYTES),
                                SONY_AUX_BANK_BYTES);
}

STATIC VOID SonyGpuPanelStage(CONST CHAR8 *Stage, CONST CHAR16 *Text) {
    SonyGpuTraceCheckpoint(Stage);
    SONY_GPU_STAGE_PANEL *Panel = NULL;
    EFI_STATUS Status = gBS->LocateProtocol(&SonyGpuStagePanelGuid, NULL, (VOID **)&Panel);
    if (!EFI_ERROR(Status) && Panel && Panel->Draw) Panel->Draw(Text);
}
