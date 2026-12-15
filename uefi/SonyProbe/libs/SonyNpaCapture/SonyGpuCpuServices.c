// SPDX-License-Identifier: GPL-2.0-only
#include <Uefi.h>
#include <Protocol/Cpu.h>
#include <Library/ArmMmuLib.h>
#include <Library/CacheMaintenanceLib.h>
#include "SonyGpuCpuServices.h"
static EFI_BOOT_SERVICES *SonyGpuBS;
static EFI_MEMORY_DESCRIPTOR SonyGpuMap[512];
static BOOLEAN Inside(UINT64 A,UINT64 N,UINT64 B,UINT64 L) {
 return N && A>=B && A-B<L && N<=L-(A-B);
}
static BOOLEAN OwnedRam(UINT64 A,UINT64 N) {
 if(!SonyGpuBS || !Inside(A,N,0xa0200000,0x03e00000) ||
    (A<0xa1000000 && 0xa0800000<A+N))return FALSE;
 UINTN Bytes=sizeof(SonyGpuMap),Key,Stride;UINT32 Version;
 if(EFI_ERROR(SonyGpuBS->GetMemoryMap(&Bytes,SonyGpuMap,&Key,&Stride,&Version)) ||
    Stride<sizeof(EFI_MEMORY_DESCRIPTOR) || Bytes%Stride)return FALSE;
 for(UINTN At=0;At<Bytes;At+=Stride) {
  EFI_MEMORY_DESCRIPTOR *D=(VOID *)((UINT8 *)SonyGpuMap+At);
  if(D->Type==EfiLoaderData && D->NumberOfPages<=0x4000 &&
     Inside(A,N,D->PhysicalStart,D->NumberOfPages<<12))return TRUE;
 }return FALSE;
}
static BOOLEAN MMIO(UINT64 A,UINT64 N) {
 const UINT64 Regions[][2]={{0x05000000,0x40000},{0x05040000,0x10000},{0x01000000,0x80000},
  {0x00100000,0x94000},{0x05065000,0x9000},{0x00778000,0x7000},{0x17911000,0x1000},
  {0x08400000,0x1000000},{0x0a400000,0x220000}};
 for(UINTN I=0;I<sizeof(Regions)/sizeof(Regions[0]);++I)
  if(Inside(A,N,Regions[I][0],Regions[I][1]))return TRUE;
 return FALSE;
}
static EFI_STATUS EFIAPI Flush(EFI_CPU_ARCH_PROTOCOL *This,EFI_PHYSICAL_ADDRESS A,UINT64 N,EFI_CPU_FLUSH_TYPE Type) {
 (VOID)This;if(!OwnedRam(A,N))return EFI_ACCESS_DENIED;
 if(Type==EfiCpuFlushTypeWriteBack)WriteBackDataCacheRange((VOID *)(UINTN)A,N);
 else if(Type==EfiCpuFlushTypeInvalidate)InvalidateDataCacheRange((VOID *)(UINTN)A,N);
 else if(Type==EfiCpuFlushTypeWriteBackInvalidate)WriteBackInvalidateDataCacheRange((VOID *)(UINTN)A,N);
 else return EFI_UNSUPPORTED;
 return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Attributes(EFI_CPU_ARCH_PROTOCOL *This,EFI_PHYSICAL_ADDRESS A,UINT64 N,UINT64 Attr) {
 (VOID)This;if((A|N)&4095)return EFI_INVALID_PARAMETER;
 if(MMIO(A,N)) {
  if(Attr!=(EFI_MEMORY_UC|EFI_MEMORY_XP))return EFI_ACCESS_DENIED;
 }else if(!OwnedRam(A,N) || (Attr!=(EFI_MEMORY_UC|EFI_MEMORY_XP) && Attr!=EFI_MEMORY_WB))return EFI_ACCESS_DENIED;
 return ArmSetMemoryAttributes(A,N,Attr);
}
EFI_STATUS sony_gpu_cpu_services(EFI_BOOT_SERVICES *BS,EFI_CPU_ARCH_PROTOCOL **Out) {
 static EFI_CPU_ARCH_PROTOCOL Services;
 if(!BS || !Out || (SonyGpuBS && SonyGpuBS!=BS))return EFI_INVALID_PARAMETER;
 SonyGpuBS=BS;Services.FlushDataCache=Flush;Services.SetMemoryAttributes=Attributes;
 *Out=&Services;return EFI_SUCCESS;
}
