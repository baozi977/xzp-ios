/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#define SONY_PMIC_TYPES_DEFINED 1
#define SONY_TOUCH_RAIL_TYPES_DEFINED 1
#define SONY_QUP_TYPES_DEFINED 1
typedef UINT8 uint8_t;typedef UINT16 uint16_t;typedef UINT32 uint32_t;typedef UINT64 uint64_t;
#include "SonyPmicObserver.h"
#include "SonyTouchNativeLease.h"
#ifndef SONY_TOUCH_SESSION_RUNID
#define SONY_TOUCH_SESSION_RUNID "unbound-model-only"
#endif
typedef struct {unsigned timing_failed;} SONY_TOUCH_NATIVE_CONTEXT;
static UINT32 SonySessionLoad(VOID *C,UINT32 A){(VOID)C;UINT32 V=*(volatile UINT32 *)(UINTN)A;__asm__ volatile("dmb sy":::"memory");return V;}
static VOID SonySessionWrite(VOID *C,UINT32 A,UINT32 V){(VOID)C;__asm__ volatile("dsb sy":::"memory");*(volatile UINT32 *)(UINTN)A=V;__asm__ volatile("dsb sy":::"memory");}
static int SonySessionNow(VOID *C,UINT64 *Us){
 (VOID)C;UINT64 Counter,Hz;__asm__ volatile("mrs %0,cntpct_el0":"=r"(Counter));__asm__ volatile("mrs %0,cntfrq_el0":"=r"(Hz));
 if(!Hz||Hz>1000000000u)return -1;
 *Us=(Counter/Hz)*1000000u+(Counter%Hz)*1000000u/Hz;return 0;
}
static int SonySessionWait(VOID *C,unsigned Us){
 SONY_TOUCH_NATIVE_CONTEXT *Context=C;UINT64 Start,Now;
 if(Context->timing_failed||Us>100000||SonySessionNow(C,&Start)){Context->timing_failed=1;return -1;}
 for(unsigned Poll=0;Poll<40000000u;++Poll){
  if(SonySessionNow(C,&Now)||Now<Start)break;
  if(Now-Start>=Us)return 0;
 }
 Context->timing_failed=1;return -1;
}
static VOID SonySessionDelay(VOID *C,unsigned Us){(VOID)SonySessionWait(C,Us);}
static int SonySessionRailRead(VOID *C,unsigned Sid,unsigned Address,unsigned Bytes,UINT8 *Data,unsigned *Apid){return sony_pmic_observer_read((CONST SONY_PMIC_OBSERVER_OPS *)C,Sid,Address,Bytes,Data,Apid);}
static SONY_TOUCH_NATIVE_CONTEXT SonyNativeTouchContext;
static SONY_TOUCH_NATIVE_LEASE SonyNativeTouchLease;
static int SonyNativeTouchPrimary;
static EFI_STATUS SonyTouchNativePrepare(VOID){
 SONY_PMIC_OBSERVER_OPS Pmic={NULL,SonySessionLoad,SonySessionWrite,SonySessionNow};SONY_TOUCH_RAIL_SNAPSHOT Rails;
 DEBUG((DEBUG_INFO,"SONY_TOUCH_SESSION_BEGIN source=hardware run=%a PMIC_state_writes=0 IRQ_enable=0\n",SONY_TOUCH_SESSION_RUNID));
 int Read=sony_touch_rail_collect(SonySessionRailRead,&Pmic,&Rails);
 DEBUG((DEBUG_INFO,"SONY_TOUCH_SESSION_RAILS status=%d valid=%x qualified=%u\n",Read,Rails.valid_mask,sony_touch_rails_qualified(&Rails)));
 if(Read){SonyNativeTouchPrimary=Read;return EFI_DEVICE_ERROR;}
 SONY_TOUCH_RESET_OPS Reset={&SonyNativeTouchContext,SonySessionLoad,SonySessionWrite,SonySessionWait};
 SONY_TOUCH_HW Bus={&SonyNativeTouchContext,SonySessionLoad,SonySessionWrite,SonySessionDelay};
 int Rc=sony_touch_native_open(&SonyNativeTouchLease,&Reset,&Bus,&Rails);SonyNativeTouchPrimary=Rc;
 if(Rc)return EFI_DEVICE_ERROR;
 SONY_TOUCH_NATIVE_LEASE *S=&SonyNativeTouchLease;
 DEBUG((DEBUG_INFO,"SONY_TOUCH_NATIVE_READY run=%a phase=%u f01_control=%x irq_bytes=%u report_control=%x originals_fnv=%x\n",SONY_TOUCH_SESSION_RUNID,S->phase,S->identity.f01_control,S->identity.irq_bytes,S->identity.f12_control+S->identity.control_offsets[28],S->originals_fnv));
 return SonyNativeTouchContext.timing_failed?EFI_DEVICE_ERROR:EFI_SUCCESS;
}
static EFI_STATUS SonyTouchNativeEnter(VOID){
 int Rc=sony_touch_native_enter(&SonyNativeTouchLease);
 if(Rc){SonyNativeTouchPrimary=Rc;return EFI_DEVICE_ERROR;}
 DEBUG((DEBUG_INFO,"SONY_TOUCH_NATIVE_ENTER run=%a phase=%u\n",SONY_TOUCH_SESSION_RUNID,SonyNativeTouchLease.phase));
 return EFI_SUCCESS;
}
/* Called only after the actual loader_save_ctx return path has resumed. */
static VOID SonyTouchNativeReturned(UINT64 Reason){
 int Rc=sony_touch_native_returned(&SonyNativeTouchLease);
 if(Rc){SonyNativeTouchPrimary=Rc;return;}
 DEBUG((DEBUG_INFO,"SONY_TOUCH_NATIVE_RETURN run=%a phase=%u loader_reason=%lu\n",SONY_TOUCH_SESSION_RUNID,SonyNativeTouchLease.phase,Reason));
}
/* The ResidentApp wrapper invokes this on every returning error/success exit. */
static EFI_STATUS SonyTouchNativeFinish(VOID){
 SONY_TOUCH_NATIVE_LEASE *S=&SonyNativeTouchLease;
 int Restore=sony_touch_native_close(S),Rc=SonyNativeTouchPrimary?SonyNativeTouchPrimary:Restore;
 if(SonyNativeTouchContext.timing_failed&&!Rc)Rc=-170;
 if(!Rc&&S->controls_verified==3&&S->irq_restored&&!sony_touch_native_owned(S)&&S->restored_fnv==S->originals_fnv)
  DEBUG((DEBUG_INFO,"SONY_TOUCH_NATIVE_CLOSED run=%a rc=0 controls_verified=%u irq_restored=%u still_owned=0 originals_fnv=%x restored_fnv=%x\n",SONY_TOUCH_SESSION_RUNID,S->controls_verified,S->irq_restored,S->originals_fnv,S->restored_fnv));
 else if(!Rc)Rc=-171;
 DEBUG((DEBUG_INFO,"SONY_TOUCH_SESSION_RESULT rc=%d reset_open=%d bus_open=%d identity=%d bus_restore=%d reset_restore=%d bus_owned=%u reset_owned=%u timing_failed=%u\n",Rc,S->reset_open_error,S->bus_open_error,S->identity_error,Restore,Restore,S->bus.clock_owned|S->bus.pins_owned|S->bus.qup_owned,S->reset.owned,SonyNativeTouchContext.timing_failed));
 DEBUG((DEBUG_INFO,"SONY_TOUCH_SESSION_QUP status=%x error=%x operation=%x reads=%u\n",S->bus.qup.last_status,S->bus.qup.last_error,S->bus.qup.last_operation,S->identity.reads));
 DEBUG((DEBUG_INFO,"SONY_TOUCH_SESSION_ID product=%a f01=%x f12_query=%x f12_control=%x f12_data=%x x=%u y=%u fingers=%u mask=%x objects=%x attention=%x\n",S->identity.product,S->identity.f01_query,S->identity.f12_query,S->identity.f12_control,S->identity.f12_data,S->identity.max_x,S->identity.max_y,S->identity.max_fingers,S->identity.reporting_mask,S->identity.objects,S->identity.attention));
 DEBUG((DEBUG_INFO,"SONY_TOUCH_SESSION_END IRQ=not_exercised HID=not_exercised physical_contacts=not_exercised\n"));
 return Rc?EFI_DEVICE_ERROR:EFI_SUCCESS;
}
