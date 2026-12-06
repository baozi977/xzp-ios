/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "SonyPasWatchdogAbi.h"
#include "SonyPasWatchdogRun.h"
/* The caller maps only this source-checked Sony watchdog page as DEVICE. */
#define SONY_PAS_WDOG_PA 0x17817000u
typedef struct {
    BOOLEAN Mock,Allowed;
    UINT32 Enable,Bark,Bite,Counter,Writes,Invalid;
} SonyPasWatchdogUefiState;
STATIC SonyPasWatchdogUefiState SonyPasWatchdogState;
STATIC SonyPasWatchdogReport SonyPasWatchdogLast;
STATIC unsigned SonyPasWatchdogRead(VOID *Context,unsigned Offset) {
    SonyPasWatchdogUefiState *S=Context;
    if(S!=&SonyPasWatchdogState || !S->Allowed || (Offset!=8 && Offset!=0x10 && Offset!=0x14)) {
        if(S)S->Invalid=1;
        return 0xffffffffu;
    }
    if(S->Mock)return Offset==8?S->Enable:Offset==0x10?S->Bark:S->Bite;
    const UINT32 Value=*(volatile UINT32 *)(UINTN)(SONY_PAS_WDOG_PA+Offset);
    __asm__ volatile("dmb sy":::"memory");return Value;
}
STATIC VOID SonyPasWatchdogWrite(VOID *Context,unsigned Offset,unsigned Value) {
    SonyPasWatchdogUefiState *S=Context;
    if(S!=&SonyPasWatchdogState || !S->Allowed || (Offset!=4 && Offset!=8 && Offset!=0x10 && Offset!=0x14)) {
        if(S)S->Invalid=1;
        return;
    }
    ++S->Writes;
    if(S->Mock) {
        if(Offset==4)S->Counter=0;
        else if(Offset==8)S->Enable=Value;
        else if(Offset==0x10)S->Bark=Value;
        else S->Bite=Value;
        return;
    }
    __asm__ volatile("dsb sy":::"memory");
    *(volatile UINT32 *)(UINTN)(SONY_PAS_WDOG_PA+Offset)=Value;
    __asm__ volatile("dsb sy":::"memory");
}
STATIC UINT32 SonyPasWatchdogCounter(VOID) {
    if(SonyPasWatchdogState.Mock)return SonyPasWatchdogState.Counter;
    UINT32 Raw=*(volatile UINT32 *)(UINTN)(SONY_PAS_WDOG_PA+0x0c);
    __asm__ volatile("dmb sy":::"memory");
    if(Raw==0xffffffffu)SonyPasWatchdogState.Invalid=1;
    return (Raw>>1)&0xfffffu;
}
STATIC EFI_STATUS SonyPasWatchdogProbeUefi(VOID) {
    SonyPasWatchdogUefiState *S=&SonyPasWatchdogState;
    UINT64 Midr,Frequency;
    __asm__ volatile("mrs %0,midr_el1":"=r"(Midr));
    __asm__ volatile("mrs %0,cntfrq_el0":"=r"(Frequency));
    if(S->Allowed || !Frequency || Frequency>1000000000u ||
       (Midr==0x51af8014 && Frequency!=19200000u))return EFI_UNSUPPORTED;
    S->Mock=Midr!=0x51af8014;S->Allowed=TRUE;
    if(S->Mock){S->Bark=0x7ffff;S->Bite=0xfffff;}
    const SonyPasWatchdogIo Io={S,SonyPasWatchdogRead,SonyPasWatchdogWrite};
    DEBUG((DEBUG_INFO,"SONY_WDOG_PROBE_BEGIN run=%a epoch=%lu hardware=%a pa=17817000 bytes=1000 bite_seconds=31 PAS_calls=0 XNU=not_exercised\n",
        SonyPasWatchdogRun,(UINT64)SONY_AUX_EPOCH,S->Mock?"mock":"sony"));
    const UINT32 Begun=sony_pas_watchdog_begin(&Io,SONY_AUX_EPOCH,1,&SonyPasWatchdogLast);
    DEBUG((DEBUG_INFO,"SONY_WDOG_PROBE_ARM run=%a result=%u flags=%x saved_enable=%x saved_bark=%x saved_bite=%x bite_ticks=%u\n",
        SonyPasWatchdogRun,Begun,SonyPasWatchdogLast.flags,SonyPasWatchdogLast.saved_enable,
        SonyPasWatchdogLast.saved_bark,SonyPasWatchdogLast.saved_bite,SonyPasWatchdogLast.bite_ticks));
    if(Begun)return EFI_NOT_READY;
    UINT64 Start,Now,End;
    __asm__ volatile("mrs %0,cntpct_el0":"=r"(Start));
    const UINT32 Before=SonyPasWatchdogCounter();
    const UINT64 Wait=(Frequency+19)/20; /* 50 ms; hardware bite covers a stuck CPU clock. */
    do{__asm__ volatile("mrs %0,cntpct_el0":"=r"(Now));}while(Now-Start<Wait);
    if(S->Mock)S->Counter=1638; /* Explicit QEMU-only fake watchdog tick source. */
    const UINT32 After=SonyPasWatchdogCounter();
    __asm__ volatile("mrs %0,cntpct_el0":"=r"(End));
    const UINT64 Delta=End-Start,Expected=(Delta*32765u)/Frequency;
    const UINT32 Observed=(After-Before)&0xfffffu;
    BOOLEAN CounterValid=S->Mock ? Observed==1638:
        Delta<=Frequency*2 && Expected>=1000 && Observed+8>=Expected*3/4 && Observed<=Expected*5/4+8;
    const UINT32 Ready=sony_pas_watchdog_ready(SONY_AUX_EPOCH,1,&SonyPasWatchdogLast);
    EFI_STATUS Usb=EFI_NOT_READY;
    if (CounterValid && !Ready && !S->Invalid && !S->Mock) Usb=SonyUsbTakeReset();
    const UINT32 Closed=sony_pas_watchdog_end(SONY_AUX_EPOCH,1,0,&SonyPasWatchdogLast);
    const UINT32 Enable=SonyPasWatchdogRead(S,8),Bark=SonyPasWatchdogRead(S,0x10),Bite=SonyPasWatchdogRead(S,0x14);
    DEBUG((DEBUG_INFO,"SONY_WDOG_PROBE_COUNTER run=%a before=%u after=%u delta=%u expected=%lu elapsed_ticks=%lu frequency=%lu valid=%u\n",
        SonyPasWatchdogRun,Before,After,Observed,Expected,Delta,Frequency,CounterValid));
    DEBUG((DEBUG_INFO,"SONY_WDOG_PROBE_RESTORE run=%a enable=%x bark=%x bite=%x flags=%x completed=%u\n",
        SonyPasWatchdogRun,Enable,Bark,Bite,SonyPasWatchdogLast.flags,SonyPasWatchdogLast.completed));
    DEBUG((DEBUG_INFO,"SONY_WDOG_PROBE_END run=%a epoch=%lu begin=%u ready=%u end=%u writes=%u invalid=%u counter_valid=%u hardware=%a\n",
        SonyPasWatchdogRun,(UINT64)SONY_AUX_EPOCH,Begun,Ready,Closed,S->Writes,S->Invalid,CounterValid,S->Mock?"mock":"sony"));
    return !EFI_ERROR(Usb) && !Ready && !Closed && !S->Invalid && CounterValid && SonyPasWatchdogLast.flags==20 &&
        Enable==SonyPasWatchdogLast.saved_enable && Bark==SonyPasWatchdogLast.saved_bark &&
        Bite==SonyPasWatchdogLast.saved_bite ? EFI_SUCCESS:EFI_DEVICE_ERROR;
}
