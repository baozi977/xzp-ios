#include "SonyBootLogo.h"
#include "SonyBootLogoGop.h"
#include "SonyAuxProbeConfig.h"
extern UINT64 KernelEntryState[6];
// SPDX-License-Identifier: MIT
// boot_args ABI and return-slot convention from pinned xnuloader (see entry-plan.json).
#include <Library/PrintLib.h>
typedef struct { UINT64 Base,Display,RowBytes,Width,Height,Depth; } XNU_VIDEO;
typedef struct {
  UINT16 Revision,Version;
  UINT64 VirtBase,PhysBase,MemSize,Top;
  XNU_VIDEO Video;
  UINT32 MachineType;
  UINT64 DeviceTreeP;
  UINT32 DeviceTreeLength;
  CHAR8 CommandLine[1024];
  UINT64 BootFlags,MemSizeActual;
} XNU_BOOT_ARGS;
STATIC_ASSERT(OFFSET_OF(XNU_BOOT_ARGS,VirtBase)==8,"boot_args virtBase ABI");
STATIC_ASSERT(OFFSET_OF(XNU_BOOT_ARGS,DeviceTreeP)==96,"boot_args ADT ABI");
STATIC_ASSERT(sizeof(XNU_BOOT_ARGS)==1152,"boot_args size ABI");
#include "NvramImage.h"
// M1 has no Apple userland identity overlay.
#include "SonyUsbBootLogFormat.h"
STATIC UINT8 *DtCursor;
STATIC SonyUsbBootLogPacket *SonyUsbEarlyLog;

STATIC VOID SonyUsbSnapshotBootLog(VOID) {
  if (!SonyUsbEarlyLog) return;
  const volatile UINT32 *Header = (const volatile UINT32 *)(UINTN)0xffcc0000;
  const UINT32 Count = Header[1];
  if (Header[0] != 0x43474244 || Header[2] != Count || !Count || Count > 0x40000u - 12u) return;
  const UINT32 Used = Count > SONY_USB_BOOT_LOG_BYTES ? SONY_USB_BOOT_LOG_BYTES : Count;
  CopyMem(SonyUsbEarlyLog->bytes, (const VOID *)(UINTN)0xffcc000c, Used);
  if (Header[1] != Count || Header[2] != Count) return;
  SonyUsbEarlyLog->used = Used;
  SonyUsbEarlyLog->dropped = Count - Used;
  SonyUsbEarlyLog->checksum = SonyUsbBootLogFNV(SonyUsbEarlyLog->bytes, Used);
  SonyUsbEarlyLog->signature = SONY_USB_BOOT_LOG_SIGNATURE;
}
STATIC UINT32 *DtStack[8];
STATIC UINTN DtDepth;
STATIC VOID DtProp(CONST CHAR8 *Name,CONST VOID *Value,UINT32 Size) {
  UINTN NameSize=AsciiStrLen(Name);
  ASSERT(DtDepth && NameSize<32 && DtCursor+36+ALIGN_VALUE(Size,4)<(UINT8 *)(UINTN)(XNU_ARGS));
  ZeroMem(DtCursor,36+ALIGN_VALUE(Size,4));CopyMem(DtCursor,Name,NameSize);
  CopyMem(DtCursor+32,&Size,4);CopyMem(DtCursor+36,Value,Size);
  ++DtStack[DtDepth-1][0];DtCursor+=36+ALIGN_VALUE(Size,4);
}
STATIC VOID DtString(CONST CHAR8 *Name,CONST CHAR8 *Value) { DtProp(Name,Value,(UINT32)AsciiStrLen(Value)+1); }
STATIC VOID DtU32(CONST CHAR8 *Name,UINT32 Value) { DtProp(Name,&Value,4); }
STATIC VOID DtU64(CONST CHAR8 *Name,UINT64 Value) { DtProp(Name,&Value,8); }
STATIC VOID DtBegin(CONST CHAR8 *Name) {
  ASSERT(DtDepth<8);
  if (DtDepth) ++DtStack[DtDepth-1][1];
  DtStack[DtDepth++]=(UINT32 *)DtCursor;ZeroMem(DtCursor,8);DtCursor+=8;DtString("name",Name);
}
STATIC VOID DtEnd(VOID) { ASSERT(DtDepth);--DtDepth; }
#include "FirmwareFilesystem.h"
#include "SonyChipInfo.h"
#include "SonyTouchNativeTree.h"
#include "SonyUsbRetainedTree.h"
#include "SonyOsmProviders.h"
STATIC EFI_STATUS PrepareXnuBoot(BOOLEAN TouchReady) {
  UINTN I,J,Slots=0;UINT64 Midr,Frequency;
  UINT32 RootCrc;
  UINT64 Mmfr1;
  UINTN PanInstructions=0;UINT32 TimerIntid=19;
  UINT8 Seed[64];
  EFI_STATUS RootStatus;
  XNU_BOOT_ARGS *Args=(XNU_BOOT_ARGS *)(UINTN)XNU_ARGS;
  UINT64 Gic[4]={0x17a00000,0x10000,0x17b00000,0x100000};
  UINT64 Ranges[3]={0,0,0x200000};
  RootStatus=gBS->CalculateCrc32((VOID *)(UINTN)(SOURCE_BASE+SOURCE_SIZE),PID1_SIZE,&RootCrc);
  DEBUG((DEBUG_INFO,"S2_PID1_SOURCE_M2RO83 crc=%x status=%r\n",RootCrc,RootStatus));
  if (EFI_ERROR(RootStatus)) return RootStatus;
  if (RootCrc!=PID1_CRC32) return EFI_COMPROMISED_DATA;
#if TRUSTCACHE_SIZE > 0
  RootStatus=gBS->CalculateCrc32((VOID *)(UINTN)(SOURCE_BASE+SOURCE_SIZE+PID1_SIZE),TRUSTCACHE_SIZE,&RootCrc);
  if (EFI_ERROR(RootStatus) || RootCrc!=TRUSTCACHE_CRC32) return EFI_COMPROMISED_DATA;
  ZeroMem((VOID *)(UINTN)XNU_TRUSTCACHE,XNU_TRUSTCACHE_SIZE);
  CopyMem((VOID *)(UINTN)XNU_TRUSTCACHE,(VOID *)(UINTN)(SOURCE_BASE+SOURCE_SIZE+PID1_SIZE),TRUSTCACHE_SIZE);
  DEBUG((DEBUG_INFO,"S2_TRUSTCACHE_M2RO83 pa=%lx bytes=%lu crc=%x\n",XNU_TRUSTCACHE,TRUSTCACHE_SIZE,RootCrc));
#endif
  // Source code disables PAN; audit the staged executable bytes without edits.
  __asm__ volatile("mrs %0,id_aa64mmfr1_el1":"=r"(Mmfr1));
  for (I=0;I<SegmentCount;I++) {
    MACH_SEG *S=&Segments[I];
    if (!(S->Prot&4)) continue;
    for(J=0;J+4<=S->FileSize;J+=4) {
      UINT32 Op=*(UINT32 *)(UINTN)(XNU_BASE+S->Vm-XNU_VIRTUAL+J);
      if (Op==0xd500409f || Op==0xd500419f ||
          (Op&0xffffffe0)==0xd5384260 || (Op&0xffffffe0)==0xd5184260) PanInstructions++;
    }
  }
  DEBUG((DEBUG_INFO,"S3_SOURCE_NO_PAN_M2RO83 feature=%lu instructions=%lu\n",(Mmfr1>>20)&15,(UINT64)PanInstructions));
  if (PanInstructions) return EFI_UNSUPPORTED;
  for (I=0;I<SegmentCount;I++) {
    MACH_SEG *S=&Segments[I];UINT64 Pa=XNU_BASE+S->Vm-XNU_VIRTUAL;
    for (J=0;J+32<=S->FileSize;J+=8) {
      UINT64 *Slot=(UINT64 *)(UINTN)(Pa+J);
      if (*Slot!=0x545352444c554e58ULL) continue;
      if(sizeof(KernelEntryState)>512 || ((UINTN)KernelEntryState&7) || (UINTN)KernelEntryState<0xa0200000ULL || (UINTN)KernelEntryState>0xa4000000ULL-512)return EFI_BAD_BUFFER_SIZE;
      Slot[1]=(UINT64)(UINTN)loader_return_stub;Slot[2]=(UINT64)(UINTN)KernelEntryState|1ULL;Slot[3]=XNU_BASE-XNU_VIRTUAL;Slots++;
      DEBUG((DEBUG_INFO,"S2_XNU_SLOT_M2RO83 pa=%lx stub=%lx scratch=%lx scratch_bytes=%u abi=1\n",Pa+J,Slot[1],Slot[2]&~7ULL,(UINT32)sizeof(KernelEntryState)));
    }
  }
  if (Slots!=1) return EFI_COMPROMISED_DATA;
  __asm__ volatile("mrs %0,midr_el1":"=r"(Midr));
  __asm__ volatile("mrs %0,cntfrq_el0":"=r"(Frequency));
  if ((Midr&0xff00fff0)==0x4100d080) { Gic[0]=0x08000000;Gic[2]=0x080a0000;TimerIntid=27; }
  else if (Midr!=0x51af8014 || Frequency!=19200000) return EFI_UNSUPPORTED;
  // XNU treats a zero SoC base as missing hardware and skips clock setup.
  // Use the measured GIC distributor base as the parent translation window.
  Ranges[1]=Gic[0];Gic[2]-=Ranges[1];Gic[0]=0;
  ZeroMem((VOID *)(UINTN)XNU_RAMDISK,XNU_RAMDISK_SIZE);CopyMem((VOID *)(UINTN)XNU_RAMDISK,(VOID *)(UINTN)(SOURCE_BASE+SOURCE_SIZE),PID1_SIZE);
  ZeroMem((VOID *)(UINTN)XNU_DT,(UINTN)(XNU_ARGS-XNU_DT));DtCursor=(UINT8 *)(UINTN)XNU_DT;DtDepth=0;
  DtBegin("device-tree");if(Midr==0x51af8014)DtString("model","iPhoneXZP,1");else DtString("model","SO-04J");{ CONST CHAR8 Names[]="sony,maple\0generic,arm-platform";DtProp("compatible",Names,sizeof(Names)); }DtString("target-type","SDM835");DtString("platform-name","SDM835");DtString("xzpios,physical-model","SO-04J");DtU32("#address-cells",2);DtU32("#size-cells",2);DtU32("non-coherent",1);
  for (I=0;I<sizeof(Seed);I++) {
    UINT64 Ticks;__asm__ volatile("mrs %0,cntvct_el0":"=r"(Ticks));Seed[I]=(UINT8)(Ticks>>(I&7))^(UINT8)(I*37);
  }
  DtBegin("product");DtString("product-name","Sony Xperia XZ Premium SO-04J");DtString("product-soc-name","Qualcomm Snapdragon 835");if(Midr==0x51af8014){DtString("artwork-device-idiom","phone");DtU32("artwork-scale-factor",3);}DtEnd();
  if(Midr==0x51af8014){DtBegin("buttons");DtString("compatible","buttons");DtString("device_type","buttons");CONST CHAR8 Buttons[]="hold\0voldown\0volup";DtProp("button-names",Buttons,sizeof(Buttons));DtU32("home-button-type",2);DtEnd();}
  if(Midr==0x51af8014){SonyReadChipInfo();}
  DtBegin("chosen");if(Midr==0x51af8014){CONST UINT8 SonyWifiMac[6]={0x84,0xc7,0xea,0x39,0xaa,0xd3};DtProp("mac-address-wifi0",SonyWifiMac,sizeof(SonyWifiMac));}if(Midr!=0x51af8014)DtU32("ephemeral-storage",1);if(Midr==0x51af8014){DtU32("certificate-production-status",0);DtU32("effective-production-status-ap",0);DtU32("certificate-security-mode",1);DtU32("effective-security-mode-sep",1);DtU32("sony-lab-aks-state",1);}if(SonyChipInfoValid){DtU64("unique-chip-id",SonyUniqueChipId);DtU32("chip-id",SonyChipId);}DtProp("random-seed",Seed,sizeof(Seed));DtU64("dram-base",XNU_BASE);DtU64("dram-size",Midr==0x51af8014?SONY_MEMORY_TOTAL:XNU_SIZE);if(Midr==0x51af8014){DtU32("boot-memory-count",SONY_MEMORY_BANK_COUNT);DtProp("boot-memory-ranges",SonyMemoryBanks,sizeof(SonyMemoryBanks));DtU64("boot-memory-bootstrap-end",SONY_MEMORY_BOOTSTRAP_END);}DtString("psci-method",(Midr==0x51af8014)?"smc":"hvc");DtU32("debug-enabled",1);DtU32("display-scale",3);DtU32("display-rotation",0);DtU32("embedded-panic-log-size",0x80000);DtU32("nvram-bank-size",8192);DtU32("nvram-bank-count",1);DtU32("nvram-current-bank",0);DtProp("nvram-proxy-data",NvramImage,sizeof(NvramImage));
  // Native 22H374 Image4/AMFI interface inputs, matching the pinned bridge ABI.
  DtString("crypto-hash-method","sha2-384");DtU32("amfi-only-platform-code",1);
  if(Midr==0x51af8014){DtString("boot-uuid","F8732E2C-21F9-4216-B8F2-93B289C980D1");DtString("root-matching","<dict><key>IOProviderClass</key><string>IOMedia</string><key>IOPropertyMatch</key><dict><key>UUID</key><string>F8732E2C-21F9-4216-B8F2-93B289C980D1</string></dict></dict>");}
  if (SonyUsbHandoff[0] == 1) {
    DtString("sony-usb-cdc-run", SONY_USB_RUN);
    STATIC CONST SonyUsbBootLogPacket EmptyLog = {0};
    SonyUsbEarlyLog = (SonyUsbBootLogPacket *)(VOID *)(DtCursor + 36);
    DtProp(SONY_USB_BOOT_LOG_PROPERTY, &EmptyLog, sizeof(EmptyLog));
    DtProp("sony,maple-usb-firmware-proof", SonyUsbHandoff, sizeof(SonyUsbHandoff));
  }
  DtBegin("manifest-properties");DtEnd();
  DtBegin("memory-map");{ UINT64 Rd[2]={XNU_RAMDISK,XNU_RAMDISK_SIZE};DtProp("RAMDisk",Rd,sizeof(Rd)); }
#if TRUSTCACHE_SIZE > 0
  { UINT64 Tc[2]={XNU_TRUSTCACHE,TRUSTCACHE_SIZE};DtProp("TrustCache",Tc,sizeof(Tc)); }
#endif
  DtEnd();DtEnd();
  ZeroMem((VOID *)(UINTN)0xf1000000,0x80000);
  DtBegin("pram");{ UINT64 Pram[2]={0xf1000000,0x80000};DtProp("reg",Pram,sizeof(Pram)); }DtEnd();
  SonyFirmwareFilesystems();
  DtBegin("defaults");DtU32("sleep-disabled",1);DtU32("kern.vm_compressor",2);if(Midr==0x51af8014){DtU32("sony-emergency-enabled",1);DtU32("sony-emergency-address",0xffcbf000);DtU32("sony-emergency-bytes",4096);DtProp("sony-emergency-run",SonyAuxRunId,sizeof(SonyAuxRunId));DtU32("sony-emergency-epoch",SONY_AUX_EPOCH);}if(Midr==0x51af8014)DtU32("kern.maxvnodes",16384);DtEnd();
  DtBegin("options");DtEnd();
  DtBegin("psci");DtString("compatible","arm,psci-1.0");DtString("method",(Midr==0x51af8014)?"smc":"hvc");DtEnd();
  DtBegin("cpus");DtU32("#address-cells",1);DtU32("#size-cells",0);DtBegin("cpu0");DtString("device_type","cpu");DtString("compatible","qcom,kryo280");DtString("state","running");DtString("enable-method","psci");DtU32("reg",0);DtU32("cpu-id",0);DtU32("l2-cache-id",0);DtU32("cluster-type",0x45);DtU32("cluster-core-id",0);DtU32("die-cluster-id",0);DtU32("timebase-frequency",(UINT32)Frequency);DtU32("fixed-frequency",(UINT32)Frequency);DtU32("clock-frequency",1900800000);DtEnd();
  if(Midr==0x51af8014){DtBegin("cpu1");DtString("device_type","cpu");DtString("compatible","qcom,kryo280");DtString("state","stopped");DtString("enable-method","psci");DtU32("reg",1);DtU32("cpu-id",1);DtU32("l2-cache-id",0);DtU32("cluster-type",0x45);DtU32("cluster-core-id",1);DtU32("die-cluster-id",0);DtU32("timebase-frequency",(UINT32)Frequency);DtU32("fixed-frequency",(UINT32)Frequency);DtU32("clock-frequency",1900800000);DtEnd();}
  if(Midr==0x51af8014){DtBegin("cpu2");DtString("device_type","cpu");DtString("compatible","qcom,kryo280");DtString("state","stopped");DtString("enable-method","psci");DtU32("reg",2);DtU32("cpu-id",2);DtU32("l2-cache-id",0);DtU32("cluster-type",0x45);DtU32("cluster-core-id",2);DtU32("die-cluster-id",0);DtU32("timebase-frequency",(UINT32)Frequency);DtU32("fixed-frequency",(UINT32)Frequency);DtU32("clock-frequency",1900800000);DtEnd();}
  if(Midr==0x51af8014){DtBegin("cpu3");DtString("device_type","cpu");DtString("compatible","qcom,kryo280");DtString("state","stopped");DtString("enable-method","psci");DtU32("reg",3);DtU32("cpu-id",3);DtU32("l2-cache-id",0);DtU32("cluster-type",0x45);DtU32("cluster-core-id",3);DtU32("die-cluster-id",0);DtU32("timebase-frequency",(UINT32)Frequency);DtU32("fixed-frequency",(UINT32)Frequency);DtU32("clock-frequency",1900800000);DtEnd();}
  if(Midr==0x51af8014){DtBegin("cpu4");DtString("device_type","cpu");DtString("compatible","qcom,kryo280");DtString("state","stopped");DtString("enable-method","psci");DtU32("reg",256);DtU32("cpu-id",4);DtU32("l2-cache-id",1);DtU32("cluster-type",0x50);DtU32("cluster-core-id",0);DtU32("die-cluster-id",1);DtU32("timebase-frequency",(UINT32)Frequency);DtU32("fixed-frequency",(UINT32)Frequency);DtEnd();}
  if(Midr==0x51af8014){DtBegin("cpu5");DtString("device_type","cpu");DtString("compatible","qcom,kryo280");DtString("state","stopped");DtString("enable-method","psci");DtU32("reg",257);DtU32("cpu-id",5);DtU32("l2-cache-id",1);DtU32("cluster-type",0x50);DtU32("cluster-core-id",1);DtU32("die-cluster-id",1);DtU32("timebase-frequency",(UINT32)Frequency);DtU32("fixed-frequency",(UINT32)Frequency);DtEnd();}
  if(Midr==0x51af8014){DtBegin("cpu6");DtString("device_type","cpu");DtString("compatible","qcom,kryo280");DtString("state","stopped");DtString("enable-method","psci");DtU32("reg",258);DtU32("cpu-id",6);DtU32("l2-cache-id",1);DtU32("cluster-type",0x50);DtU32("cluster-core-id",2);DtU32("die-cluster-id",1);DtU32("timebase-frequency",(UINT32)Frequency);DtU32("fixed-frequency",(UINT32)Frequency);DtEnd();}
  if(Midr==0x51af8014){DtBegin("cpu7");DtString("device_type","cpu");DtString("compatible","qcom,kryo280");DtString("state","stopped");DtString("enable-method","psci");DtU32("reg",259);DtU32("cpu-id",7);DtU32("l2-cache-id",1);DtU32("cluster-type",0x50);DtU32("cluster-core-id",3);DtU32("die-cluster-id",1);DtU32("timebase-frequency",(UINT32)Frequency);DtU32("fixed-frequency",(UINT32)Frequency);DtEnd();}
  DtEnd();
  DtBegin("arm-io");DtString("device_type","msm8998");DtString("compatible","arm-io,generic");if(SonyUsbHandoff[0]==1)SonyUsbEmitRanges(Ranges,TouchReady);else if(TouchReady)SonyTouchEmitArmIoRanges(Ranges);else DtProp("ranges",Ranges,sizeof(Ranges));DtU32("#address-cells",2);DtU32("#size-cells",2);
  DtBegin("gic");DtString("device_type","interrupt-controller");if(TouchReady || SonyUsbHandoff[0]==1)SonyTouchEmitGicProperties();else DtString("compatible","arm,gic-v3");DtProp("reg",Gic,sizeof(Gic));DtEnd();
  if(TouchReady)SonyTouchEmitProviders(SonyUsbHandoff[0]!=1);
  if(SonyUsbHandoff[0]==1)SonyUsbEmitProviders(SonyUsbSpmiTrigger,SONY_USB_VID,SONY_USB_PID,TouchReady);
  if(SonyUsbHandoff[0]==1)SonyGpuEmitProviders();
  if(SonyUsbHandoff[0]==1 && Midr==0x51af8014)SonyOsmEmitProviders();
if(Midr==0x51af8014){DtBegin("sony-display");DtString("device_type","display-subsystem");DtString("compatible","sony,xzpremium-retained-display");DtU32("display-width",1080);DtU32("display-height",1920);DtU32("canvas-width",1080);DtU32("canvas-height",1920);DtU32("display-row-bytes",4320);DtU32("display-refresh-hz",60);DtU32("dot-pitch",401);DtU64("framebuffer-address",0xe8000000);DtU64("framebuffer-size",0x800000);DtU64("sony-completed-frame-address",0xe8800000);DtU64("sony-completed-frame-size",0x800000);DtU32("sony-completed-frame-epoch",SONY_AUX_EPOCH);DtProp("sony-completed-frame-run",SonyAuxRunId,16);DtString("display-uuid","9119B56D-E0DE-531C-B5F8-7D0BA5E7F013");SonyDisplaySmmuEmitProperties();DtEnd();}
if(Midr==0x51af8014){DtBegin("sony-watchdog");DtString("compatible","sony,xzpremium-watchdog");DtEnd();DtBegin("sony-boot-record");DtString("compatible","sony,xzpremium-boot-record");DtEnd();}
  DtBegin("timer");DtU32("p8,timer-intid",TimerIntid);DtEnd();DtEnd();DtEnd();
  DEBUG((DEBUG_INFO,"S3_SOURCE_TIMER_DT_M2RO83 intid=%u\n",TimerIntid));
  ZeroMem(Args,sizeof(*Args));Args->Revision=2;Args->Version=2;Args->VirtBase=XNU_VIRTUAL;Args->PhysBase=XNU_BASE;Args->MemSize=XNU_SIZE;Args->MemSizeActual=Midr==0x51af8014?SONY_MEMORY_TOTAL:XNU_SIZE;Args->Top=XNU_TOP;
  Args->Video.Base=0xe8000000;Args->Video.Display=1;Args->Video.RowBytes=4320;Args->Video.Width=1080;Args->Video.Height=1920;Args->Video.Depth=32;
  if(!SonyRenderBootLogo((unsigned char *)(UINTN)0xe8000000,0x800000,1080,1920,4320))return EFI_COMPROMISED_DATA;
  DEBUG((DEBUG_INFO,"SONY_BOOT_LOGO source=ProgressUI-22H374 width=600 height=600 framebuffer=e8000000 native_content=0\n"));
  if(EFI_ERROR(SonyBootLogoPresentGop()))return EFI_DEVICE_ERROR;
  {UINT64 A,C,L;__asm__ volatile("mrs %0,ctr_el0":"=r"(C));L=4ULL<<((C>>16)&15);for(A=0xe8000000;A<0xe8800000;A+=L)__asm__ volatile("dc civac,%0"::"r"(A):"memory");__asm__ volatile("dsb sy":::"memory");}
  Args->DeviceTreeP=XNU_DT-XNU_BASE+XNU_VIRTUAL;Args->DeviceTreeLength=(UINT32)(DtCursor-(UINT8 *)(UINTN)XNU_DT);
  CopyMem(Args->CommandLine,"-v serial=3 mirror-console=1 disable-uart-irq=1 debug=0x8 cpus=1 rd=md0 loader_return_after=120",sizeof("-v serial=3 mirror-console=1 disable-uart-irq=1 debug=0x8 cpus=1 rd=md0 loader_return_after=120"));

  // QEMU host throttling exceeds Apple development scheduling-debug deadlines.
  if (Midr!=0x51af8014) AsciiSPrint(Args->CommandLine,sizeof(Args->CommandLine),"-v serial=3 mirror-console=1 disable-uart-irq=1 debug=0x8 cpus=1 rd=md0 loader_return_after=120 validation_disables=0x10040");
  DEBUG((DEBUG_INFO,"S2_XNU_BOOT_M2RO83 entry=%lx args=%lx dt=%lx size=%u top=%lx gicd=%lx gicr=%lx cntfrq=%lx\n",XNU_ENTRY,XNU_ARGS,XNU_DT,Args->DeviceTreeLength,XNU_TOP,Gic[0]+Ranges[1],Gic[2]+Ranges[1],Frequency));
  return EFI_SUCCESS;
}
STATIC VOID FlushXnu(VOID) {
  UINT64 Address,Ctr,Line;
  __asm__ volatile("mrs %0,ctr_el0":"=r"(Ctr));Line=4ULL<<((Ctr>>16)&15);
  for(Address=XNU_BASE;Address<XNU_TOP;Address+=Line) __asm__ volatile("dc civac,%0"::"r"(Address):"memory");
  __asm__ volatile("dsb sy":::"memory");
}
