/* SPDX-License-Identifier: GPL-2.0-only
 * Firmware-owned Sony touch state retained while native IOKit owns delivery.
 * The caller serializes entry/return and supplies same-session rail evidence.
 * This helper never enables an IRQ, changes a rail, or publishes a DT node.
 */
#pragma once
#include "SonyTouchResetLease.h"
#include "SonyTouchBus.h"

enum { SONY_TOUCH_LEASE_EMPTY,SONY_TOUCH_LEASE_READY,SONY_TOUCH_LEASE_NATIVE,
       SONY_TOUCH_LEASE_RETURNED,SONY_TOUCH_LEASE_CLOSED };
typedef struct {
 SONY_TOUCH_RESET_LEASE reset;
 SONY_TOUCH_BUS bus;
 SONY_RMI_IDENTITY identity;
 uint8_t control,irqs[4],report;
 uint32_t irq_config;
 uint32_t originals_fnv,restored_fnv;
 unsigned controls_verified,irq_restored;
 unsigned phase,config_saved,irq_saved;
 int primary_error,restore_error;
 int reset_open_error,bus_open_error,identity_error;
} SONY_TOUCH_NATIVE_LEASE;

static inline uint32_t sony_touch_native_hash(uint32_t hash,const uint8_t *p,unsigned count){
 for(unsigned i=0;i<count;++i)hash=(hash^p[i])*16777619u;
 return hash;
}

static inline int sony_touch_native_owned(const SONY_TOUCH_NATIVE_LEASE *s){
 return s&&(s->reset.owned||s->bus.clock_owned||s->bus.pins_owned||s->bus.qup_owned||s->config_saved||s->irq_saved);
}
/* The object must be zero-initialized. A failed close retains its snapshot;
 * reopening may not replace that original with partially restored hardware. */
static inline int sony_touch_native_open(SONY_TOUCH_NATIVE_LEASE *s,const SONY_TOUCH_RESET_OPS *reset,const SONY_TOUCH_HW *bus,const SONY_TOUCH_RAIL_SNAPSHOT *rails){
 if(!s||!reset||!bus||sony_touch_native_owned(s)||s->phase!=SONY_TOUCH_LEASE_EMPTY)return -160;
 if(!reset->read||!reset->write||!reset->delay_us||!bus->read32||!bus->write32||!bus->delay)return -160;
 int e=sony_touch_reset_open(&s->reset,reset,rails);
 s->reset_open_error=e;
 if(e)goto Failed;
 e=sony_touch_bus_open(&s->bus,bus,1);s->bus_open_error=e;if(e)goto Failed;
 e=sony_rmi_identify(sony_touch_bus_read,&s->bus,&s->identity);s->identity_error=e;if(e)goto Failed;
 if(!s->identity.irq_bytes||s->identity.irq_bytes>4){e=-161;goto Failed;}
 e=sony_touch_bus_read(&s->bus,s->identity.f01_control,&s->control,1);if(e)goto Failed;
 e=sony_touch_bus_read(&s->bus,s->identity.f01_control+1,s->irqs,s->identity.irq_bytes);if(e)goto Failed;
 e=sony_touch_bus_read(&s->bus,s->identity.f12_control+s->identity.control_offsets[28],&s->report,1);if(e)goto Failed;
 s->irq_config=bus->read32(bus->context,SONY_TOUCH_IRQ_CFG+8);
 if(s->irq_config&1u){e=-162;goto Failed;}
 s->originals_fnv=sony_touch_native_hash(2166136261u,&s->report,1);
 s->originals_fnv=sony_touch_native_hash(s->originals_fnv,s->irqs,s->identity.irq_bytes);
 s->originals_fnv=sony_touch_native_hash(s->originals_fnv,&s->control,1);
 s->config_saved=s->irq_saved=1;s->phase=SONY_TOUCH_LEASE_READY;return 0;
Failed:
 s->primary_error=e;return e;
}
/* These transitions are invoked by the actual firmware jump/return sites.
 * A deadline or a missing observation is not a native return. */
static inline int sony_touch_native_enter(SONY_TOUCH_NATIVE_LEASE *s){
 if(!s||s->phase!=SONY_TOUCH_LEASE_READY||!s->config_saved||!s->irq_saved)return -163;
 s->phase=SONY_TOUCH_LEASE_NATIVE;return 0;
}
static inline int sony_touch_native_returned(SONY_TOUCH_NATIVE_LEASE *s){
 if(!s||s->phase!=SONY_TOUCH_LEASE_NATIVE)return -164;
 s->bus.qup.page=256;s->phase=SONY_TOUCH_LEASE_RETURNED;return 0;
}
static inline int sony_touch_native_restore_control(SONY_TOUCH_NATIVE_LEASE *s,uint16_t address,const uint8_t *data,unsigned count){
 uint8_t actual[4];
 int e=sq_rmi_write_control(&s->bus.qup,address,data,count);if(e)return e;
 e=sony_touch_bus_read(&s->bus,address,actual,count);if(e)return e;
 s->restored_fnv=sony_touch_native_hash(s->restored_fnv,actual,count);
 for(unsigned i=0;i<count;++i)if(actual[i]!=data[i])return -165;
 ++s->controls_verified;
 return 0;
}
static inline int sony_touch_native_close(SONY_TOUCH_NATIVE_LEASE *s){
 if(!s)return -160;
 if(s->phase==SONY_TOUCH_LEASE_NATIVE)return -166;
 if(s->phase==SONY_TOUCH_LEASE_CLOSED)return 0;
 int error=0,e;
 if(s->bus.qup_owned){
  /* A previous partial bus rollback may already have restored gated clocks.
   * Re-establish our retained vote before any QUP MMIO on a close retry. */
  SONY_TOUCH_BUS *b=&s->bus;
  stb_update(b,SONY_TOUCH_GCC_VOTE,1u<<17,1u<<17);
  stb_update(b,SONY_TOUCH_GCC_CORE_CBCR,1u,1u);
  unsigned poll;
  for(poll=0;poll<20000;++poll){
   if(!((b->hw.read32(b->hw.context,SONY_TOUCH_GCC_CORE_CBCR)|b->hw.read32(b->hw.context,SONY_TOUCH_GCC_IFACE_CBCR))&0x80000000u))break;
   b->hw.delay(b->hw.context,1);
  }
  if(poll==20000){s->restore_error=-169;return -169;}
 }
 if(s->irq_saved){
  SONY_TOUCH_HW *h=&s->bus.hw;
  uint32_t cfg=h->read32(h->context,SONY_TOUCH_IRQ_CFG+8);
  h->write32(h->context,SONY_TOUCH_IRQ_CFG+8,cfg&~1u);
  if(h->read32(h->context,SONY_TOUCH_IRQ_CFG+8)&1u){s->restore_error=-167;return -167;}
 }
 if(s->config_saved){
  s->restored_fnv=2166136261u;s->controls_verified=0;
  /* Native QcomI2C may have changed the page behind the firmware's cache. */
  s->bus.qup.page=256;
  e=sony_touch_native_restore_control(s,s->identity.f12_control+s->identity.control_offsets[28],&s->report,1);if(e)error=e;
  e=sony_touch_native_restore_control(s,s->identity.f01_control+1,s->irqs,s->identity.irq_bytes);if(e)error=e;
  e=sony_touch_native_restore_control(s,s->identity.f01_control,&s->control,1);if(e)error=e;
  if(error){s->restore_error=error;return error;}
  s->config_saved=0;
 }
 if(s->irq_saved){
  SONY_TOUCH_HW *h=&s->bus.hw;
  uint32_t status=h->read32(h->context,SONY_TOUCH_IRQ_CFG+12);
  h->write32(h->context,SONY_TOUCH_IRQ_CFG+12,status&~1u);
  h->write32(h->context,SONY_TOUCH_IRQ_CFG+8,s->irq_config);
  if(h->read32(h->context,SONY_TOUCH_IRQ_CFG+8)!=s->irq_config){s->restore_error=-168;return -168;}
  s->irq_restored=1;
  s->irq_saved=0;
 }
 if(s->bus.hw.read32){e=sony_touch_bus_close(&s->bus);if(e){s->restore_error=e;return e;}}
 if(s->reset.ops.read){e=sony_touch_reset_close(&s->reset);if(e){s->restore_error=e;return e;}}
 s->phase=SONY_TOUCH_LEASE_CLOSED;s->restore_error=0;return 0;
}
