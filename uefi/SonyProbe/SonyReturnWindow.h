// SPDX-License-Identifier: BSD-2-Clause
#pragma once
/* Inspect the complete map before using the return-image HOB reservation. */
STATIC BOOLEAN SonyReturnWindowOwned(CONST VOID *Map,UINTN Bytes,UINTN Stride) {
  CONST UINT64 First=0xa0800000,End=0xa1000000;
  UINT64 Covered=First;
  if(!Map || Stride<sizeof(EFI_MEMORY_DESCRIPTOR) || !Bytes || Bytes%Stride)return FALSE;
  /* UEFI maps are not required to be sorted. Find each exact next segment,
   * rejecting duplicates, overlap, gaps, overflow and wrong allocation type. */
  for(UINTN Pass=0;Covered<End;++Pass) {
    UINT64 Next=0;UINTN Matches=0;
    if(Pass>=Bytes/Stride)return FALSE;
    for(UINTN Offset=0;Offset<Bytes;Offset+=Stride) {
      CONST EFI_MEMORY_DESCRIPTOR *D=(CONST EFI_MEMORY_DESCRIPTOR *)((CONST UINT8 *)Map+Offset);
      if(D->NumberOfPages>(MAX_UINT64-D->PhysicalStart)/4096)return FALSE;
      UINT64 Limit=D->PhysicalStart+D->NumberOfPages*4096;
      if(Limit<=First || D->PhysicalStart>=End)continue;
      if(D->Type!=EfiReservedMemoryType || D->PhysicalStart<First || Limit>End || !D->NumberOfPages)return FALSE;
      if(D->PhysicalStart<Covered && Limit>Covered)return FALSE;
      if(D->PhysicalStart==Covered){Next=Limit;++Matches;}
    }
    if(Matches!=1 || Next<=Covered)return FALSE;
    Covered=Next;
  }
  return Covered==End;
}
