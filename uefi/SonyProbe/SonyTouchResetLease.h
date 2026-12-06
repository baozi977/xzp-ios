/* SPDX-License-Identifier: GPL-2.0-only
 * Sony hybrid-incell touch-reset lease. Regulators and active-low vddio133
 * remain owned by the existing panel state. Only GPIO89's output bit changes.
 * Sony DT specifies a 100ms down period and a 40ms EWU reset wait.
 */
#pragma once
#include "SonyTouchRailObserver.h"
#define SONY_TOUCH_RESET_CFG 0x03d59000u
#define SONY_TOUCH_VDDIO_CFG 0x03585000u
#define SONY_TOUCH_IRQ_CFG 0x03d7d000u
typedef struct {
 void *context;uint32_t (*read)(void *,uint32_t);void (*write)(void *,uint32_t,uint32_t);
 int (*delay_us)(void *,unsigned);
} SONY_TOUCH_RESET_OPS;
typedef struct {SONY_TOUCH_RESET_OPS ops;uint32_t cfg,io;unsigned owned;} SONY_TOUCH_RESET_LEASE;
static inline int sony_touch_rails_qualified(const SONY_TOUCH_RAIL_SNAPSHOT *s){
 if(!s||s->valid_mask!=0xff)return 0;
 for(unsigned rail=0;rail<2;++rail){unsigned i=rail*4;
  const uint8_t *id=s->data[i],*v=s->data[i+2];
  if(id[4]!=4||id[5]!=(rail?0x35:0x3c)||!(s->data[i+1][0]&0x80)||!(v[6]&0x80))return 0;
  unsigned programmed=v[0]|((unsigned)v[1]<<8),actual=v[2]|((unsigned)v[3]<<8);
  /* 1850mV / 3000mV requests; observed PM8998 stepper rounds upward to 8mV.
   * The bound permits one hardware step, never an arbitrary enabled rail. */
  unsigned target=rail?3000:1850;
  if(programmed<target||programmed>target+8||actual<target||actual>target+8)return 0;
 }
 return 1;
}
static inline int sony_touch_reset_open(SONY_TOUCH_RESET_LEASE *l,const SONY_TOUCH_RESET_OPS *ops,const SONY_TOUCH_RAIL_SNAPSHOT *rails){
 if(!l||!ops||!ops->read||!ops->write||!ops->delay_us||l->owned)return -1;
 SONY_TOUCH_RESET_LEASE fresh={0};fresh.ops=*ops;*l=fresh;
 if(!sony_touch_rails_qualified(rails))return -2;
 uint32_t cfg=ops->read(ops->context,SONY_TOUCH_RESET_CFG),io=ops->read(ops->context,SONY_TOUCH_RESET_CFG+4);
 uint32_t vc=ops->read(ops->context,SONY_TOUCH_VDDIO_CFG),vi=ops->read(ops->context,SONY_TOUCH_VDDIO_CFG+4);
 uint32_t ic=ops->read(ops->context,SONY_TOUCH_IRQ_CFG),irq=ops->read(ops->context,SONY_TOUCH_IRQ_CFG+8);
 if((cfg&0x23cu)!=0x200u||(vc&0x23cu)!=0x200u||(vi&2u)||(ic&0x23fu)!=3u||(irq&1u))return -3;
 l->cfg=cfg;l->io=io;
 if(io&2u)return 0; /* Adopt an already released reset without a pulse. */
 if(ops->delay_us(ops->context,100000))return -4;
 if(ops->read(ops->context,SONY_TOUCH_RESET_CFG)!=cfg)return -5;
 l->owned=1;uint32_t now=ops->read(ops->context,SONY_TOUCH_RESET_CFG+4);
 ops->write(ops->context,SONY_TOUCH_RESET_CFG+4,now|2u);
 if(!(ops->read(ops->context,SONY_TOUCH_RESET_CFG+4)&2u))return -6;
 if(ops->delay_us(ops->context,40000))return -4;
 return 0;
}
static inline int sony_touch_reset_close(SONY_TOUCH_RESET_LEASE *l){
 if(!l||!l->ops.read||!l->ops.write)return -1;
 if(!l->owned)return 0;
 if(l->ops.read(l->ops.context,SONY_TOUCH_RESET_CFG)!=l->cfg)return -7;
 uint32_t io=l->ops.read(l->ops.context,SONY_TOUCH_RESET_CFG+4);
 l->ops.write(l->ops.context,SONY_TOUCH_RESET_CFG+4,(io&~2u)|(l->io&2u));
 if((l->ops.read(l->ops.context,SONY_TOUCH_RESET_CFG+4)^l->io)&2u)return -8;
 l->owned=0;return 0;
}
