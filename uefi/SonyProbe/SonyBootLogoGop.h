// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <Protocol/GraphicsOutput.h>
STATIC EFI_STATUS SonyBootLogoPresentGop(VOID) {
  EFI_GUID Guid=EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop=NULL;
  EFI_STATUS Status=gBS->LocateProtocol(&Guid,NULL,(VOID **)&Gop);
  if(EFI_ERROR(Status))return Status;
  if(!Gop || !Gop->Blt || !Gop->Mode || !Gop->Mode->Info ||
     Gop->Mode->Info->HorizontalResolution!=1080 || Gop->Mode->Info->VerticalResolution!=1920)
    return EFI_UNSUPPORTED;
  Status=Gop->Blt(Gop,(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)(UINTN)0xe8000000,
      EfiBltBufferToVideo,0,0,0,0,1080,1920,4320);
  DEBUG((DEBUG_INFO,"SONY_BOOT_LOGO_PANEL status=%r width=1080 height=1920 source=ProgressUI-22H374 native_content=0\n",Status));
  return Status;
}
