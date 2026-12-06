/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once

// This callback belongs to the active Sony UI application. Call only from
// firmware application context, before taking the RPM interrupt fence.
typedef VOID (EFIAPI *SONY_GPU_DRAW_STAGE)(CONST CHAR16 *Text);
typedef struct { SONY_GPU_DRAW_STAGE Draw; } SONY_GPU_STAGE_PANEL;
static EFI_GUID SonyGpuStagePanelGuid =
    {0x8704fc1a,0xfc3c,0x4957,{0xbb,0x6e,0xb7,0xfe,0x42,0x8b,0x0d,0x88}};
