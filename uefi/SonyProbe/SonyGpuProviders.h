// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Include after Sony's Dt helpers. Output versions remain zero until takeover.
STATIC VOID SonyGpuEmitRpmPolicy(VOID) {
 CONST UINT32 Domains[][4]={{4096,384,384,0},{4097,384,384,0},{4098,384,384,0},{4099,384,384,0}};
 CONST UINT32 Clocks[][4]={{0,277144,277144,0},{1,246000,246000,0},{2,492000,492000,0},{3,277144,277144,0},{4,51200,51200,0},{5,323200,323200,0},{6,1,1,0},{7,19200,19200,0},{8,85710,85710,0},{9,1,1,0},{10,1,1,0},{11,1,1,0},{12,0,0,0},{13,1,1,0},{14,1,1,0},{15,1,1,0},{16,0,0,0},{17,0,0,0},{18,1,1,0},{19,0,0,0},{20,1,1,0},{21,1,1,0},{22,1,1,0},{23,0,0,0},{24,1,1,0},{25,0,0,0},{26,0,0,0}};
 CONST UINT32 Limits[][4]={{0,300000,300000,0},{1,300000,300000,0},{2,2000000,2000000,0},{3,600000,600000,0},{4,4294967295,4294967295,0},{5,4294967295,4294967295,0},{6,1,1,0},{7,4294967295,4294967295,0},{8,4294967295,4294967295,0},{12,4294967295,4294967295,0},{19,4,4,0},{26,4294967295,4294967295,0}};
 CONST struct {UINT32 Id,Reserved;UINT64 Maximum,Active,Sleep;} Bus[]={{8192,0,300000000ULL,277144000ULL,277144000ULL},{8193,0,600000000ULL,277144000ULL,277144000ULL},{8194,0,2000000000ULL,492000000ULL,492000000ULL},{8448,0,16000000000ULL,240000000ULL,240000000ULL},{8449,0,16000000000ULL,240000000ULL,240000000ULL},{8450,0,16000000000ULL,240000000ULL,240000000ULL},{8451,0,16000000000ULL,240000000ULL,240000000ULL},{8452,0,16000000000ULL,240000000ULL,240000000ULL},{8195,0,300000000ULL,246000000ULL,246000000ULL},{8704,0,16000000000ULL,0ULL,0ULL},{8706,0,16000000000ULL,0ULL,0ULL},{8707,0,16000000000ULL,0ULL,0ULL},{8708,0,16000000000ULL,0ULL,0ULL}};
 CONST UINT32 EmptyTransport[12]={0};
 DtU32("qcom,rpm-handoff-version",2);
 DtProp("qcom,rpm-domain-handoff",Domains,sizeof(Domains));
 DtProp("qcom,rpm-clock-handoff",Clocks,sizeof(Clocks));
 DtProp("qcom,rpm-clock-limit-handoff",Limits,sizeof(Limits));
 DtProp("qcom,rpm-interconnect-handoff",Bus,sizeof(Bus));
 DtProp("qcom,rpm-transport-handoff",EmptyTransport,sizeof(EmptyTransport));
 DtU32("qcom,rpm-usb-core-clock-hz",60000000);
}
STATIC VOID SonyGpuEmitSpmiPolicy(VOID) {
 CONST UINT32 Rail[]={1,5,524000,1088000,0},Empty[4]={0};
 DtProp("qcom,pm8005-regulators",Rail,sizeof(Rail));
 DtProp("qcom,gpu-gfx-handoff",Empty,sizeof(Empty));
}
STATIC VOID SonyGpuEmitProviders(VOID) {
 CONST UINT64 Cc[]={0x05065000,0x9000,0x00200000,0x94000};
 CONST UINT32 Roots[]={2,19200000,3,670067049,4,19200000,5,19200000};
 CONST UINT32 Clocks[]={6,7,8,9,10},Domains[]={1,2},Resets[]={0,1,2,3};
 CONST UINT32 Supplies[]={
  2,19200000,2,0x1000,384,2,19200000,2,0x1001,384,
  3,670067049,2,0x1000,384,3,670067049,2,0x1001,384,
  4,19200000,2,0x1000,384,4,19200000,2,0x1001,384,
  5,19200000,2,0x1000,384,5,19200000,2,0x1001,384,
  0x80000001,0,2,0x1000,384,0x80000001,0,2,0x1001,384,
  0x80000002,0,2,0x1000,384,0x80000002,0,2,0x1001,384};
 DtBegin("gpucc");DtString("compatible","qcom,msm8998-gpucc");DtProp("reg",Cc,sizeof(Cc));
 DtProp("qcom,owned-roots",Roots,sizeof(Roots));DtProp("qcom,owned-clocks",Clocks,sizeof(Clocks));
 DtProp("qcom,owned-domains",Domains,sizeof(Domains));DtProp("qcom,owned-resets",Resets,sizeof(Resets));
 DtProp("qcom,supply-points",Supplies,sizeof(Supplies));DtEnd();
 { CONST UINT64 Reg[]={0x01660000,0x60000};CONST UINT32 Ports[]={2};
  DtBegin("interconnect@1660000");DtString("compatible","qcom,msm8998-a1noc");DtProp("reg",Reg,sizeof(Reg));
  DtProp("qcom,owned-qos-ports",Ports,sizeof(Ports));DtEnd(); }
 // The native QcomSCM start contract expects an SMC method with no MMIO.
 DtBegin("scm");
 DtString("compatible","qcom,scm-msm8998");
 DtString("method","smc");
 DtEnd();
 DtBegin("gpu@5000000");DtString("compatible","qcom,adreno-540.1");
 { CONST UINT64 Reg[]={0x05000000,0x40000,0x05040000,0x10000,0x01000000,0x80000};
   // The Apple GIC specifier uses 1 for level, 0 for edge, with SPI ID + 32.
   CONST UINT32 Irq[]={332,1,361,1};DtProp("reg",Reg,sizeof(Reg));
   DtU32("interrupt-parent",SONY_USB_GIC_HANDLE);DtProp("interrupts",Irq,sizeof(Irq)); }
 { CONST UINT8 Cp[40]={0},Fw[64]={0};CONST UINT32 Gfx[4]={0},Power[]={1,670000048,1024000,0};
   CONST struct {UINT32 Values[8];UINT64 Ttbr,First,End;UINT32 Streams[16];} Smmu={{0},0,0x10000000,0x30000000,{0}};
   CONST struct {UINT32 Version,Flags;UINT64 Average,Peak;UINT32 Port,Reserved;} Noc={0,0,6400000000ULL,14431200000ULL,1,0};
   DtProp("qcom,gpu-handoff",Cp,sizeof(Cp));DtProp("qcom,gpu-firmware-handoff",Fw,sizeof(Fw));
   DtProp("qcom,gpu-gfx-handoff",Gfx,sizeof(Gfx));DtProp("qcom,gpu-firmware-power",Power,sizeof(Power));
   DtProp("qcom,adreno-smmu-handoff",&Smmu,sizeof(Smmu));DtProp("qcom,gpu-noc-handoff",&Noc,sizeof(Noc)); }
 DtEnd();
}
