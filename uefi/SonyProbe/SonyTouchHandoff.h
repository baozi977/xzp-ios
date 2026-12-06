/* SPDX-License-Identifier: MIT
 * SO-04J touch handoff registers, from Sony's MSM8998 pinctrl and live DT.
 * This snapshot is read-only. GPIO agreement is not a regulator or bus probe.
 */
#pragma once
#ifndef SONY_QUP_TYPES_DEFINED
#include <stdint.h>
#endif

#define SONY_TOUCH_QUP_BASE 0x0c179000u
#define SONY_TOUCH_QUP_BYTES 0x600u
#define SONY_TOUCH_GCC_VOTE 0x00152004u
#define SONY_TOUCH_GCC_CORE_CBCR 0x00121008u
#define SONY_TOUCH_GCC_IFACE_CBCR 0x00117004u
#define SONY_TOUCH_GCC_CMD_RCGR 0x00121020u
#define SONY_TOUCH_GCC_CFG_RCGR 0x00121024u

typedef uint32_t (*SONY_TOUCH_READ32)(void *,uint32_t);
typedef struct {unsigned gpio;uint32_t base,cfg,io,irq_cfg,irq_status;} SONY_TOUCH_PIN;
typedef struct {
    SONY_TOUCH_PIN pins[5]; /* SDA87, SCL88, reset89, IRQ125, vddio133 */
    uint32_t vote,core_cbcr,iface_cbcr,cmd_rcgr,cfg_rcgr;
    uint32_t qup_config,qup_state,qup_modes,qup_status,qup_version;
    unsigned qup_read;
} SONY_TOUCH_HANDOFF;

static inline unsigned sony_touch_mux(const SONY_TOUCH_PIN *p){return (p->cfg>>2)&15u;}
static inline unsigned sony_touch_oe(const SONY_TOUCH_PIN *p){return (p->cfg>>9)&1u;}
static inline unsigned sony_touch_input(const SONY_TOUCH_PIN *p){return p->io&1u;}
static inline unsigned sony_touch_output(const SONY_TOUCH_PIN *p){return (p->io>>1)&1u;}
static inline unsigned sony_touch_pull(const SONY_TOUCH_PIN *p){return p->cfg&3u;}

static inline int sony_touch_handoff_pins_clocks(SONY_TOUCH_READ32 read32,void *context,SONY_TOUCH_HANDOFF *out){
    if(!read32||!out)return -1;
    SONY_TOUCH_HANDOFF initial={0};*out=initial;
    static const unsigned gpios[5]={87,88,89,125,133};
    static const uint32_t bases[5]={0x03d57000,0x03d58000,0x03d59000,0x03d7d000,0x03585000};
    for(unsigned i=0;i<5;++i){SONY_TOUCH_PIN *p=&out->pins[i];p->gpio=gpios[i];p->base=bases[i];
        p->cfg=read32(context,p->base);p->io=read32(context,p->base+4);
        p->irq_cfg=read32(context,p->base+8);p->irq_status=read32(context,p->base+12);}
    out->vote=read32(context,SONY_TOUCH_GCC_VOTE);out->core_cbcr=read32(context,SONY_TOUCH_GCC_CORE_CBCR);
    out->iface_cbcr=read32(context,SONY_TOUCH_GCC_IFACE_CBCR);out->cmd_rcgr=read32(context,SONY_TOUCH_GCC_CMD_RCGR);
    out->cfg_rcgr=read32(context,SONY_TOUCH_GCC_CFG_RCGR);return 0;
}
static inline int sony_touch_handoff_qup(SONY_TOUCH_READ32 read32,void *context,SONY_TOUCH_HANDOFF *out){
    if(!read32||!out)return -1;
    uint32_t core=read32(context,SONY_TOUCH_GCC_CORE_CBCR),iface=read32(context,SONY_TOUCH_GCC_IFACE_CBCR);
    if((core|iface)&0x80000000u)return -2;
    out->qup_config=read32(context,SONY_TOUCH_QUP_BASE);
    out->qup_state=read32(context,SONY_TOUCH_QUP_BASE+4);out->qup_modes=read32(context,SONY_TOUCH_QUP_BASE+8);
    out->qup_status=read32(context,SONY_TOUCH_QUP_BASE+0x404);out->qup_version=read32(context,SONY_TOUCH_QUP_BASE+0x30);
    out->qup_read=1;
    return 0;
}

/* A retained controller can be clock-gated. Never touch its registers until
 * both core/interface halt indications clear. Pins and GCC remain observable. */
static inline int sony_touch_handoff_capture(SONY_TOUCH_READ32 read32,void *context,SONY_TOUCH_HANDOFF *out){
    int e=sony_touch_handoff_pins_clocks(read32,context,out);if(e)return e;
    if((out->core_cbcr|out->iface_cbcr)&0x80000000u)return 0;
    return sony_touch_handoff_qup(read32,context,out);
}

/* Only the pin policy is evaluated here. A caller must separately establish
 * AVDD/vddio regulator ownership and obtain actual RMI identity before READY.
 * Sony panel power-on deliberately drives touch-vddio GPIO133 LOW.
 */
static inline unsigned sony_touch_pin_mismatch(const SONY_TOUCH_HANDOFF *h){
    if(!h)return 0xffffffffu;
    unsigned bad=0;
    if(sony_touch_mux(&h->pins[0])!=3||sony_touch_mux(&h->pins[1])!=3)bad|=1u;
    if(sony_touch_mux(&h->pins[2])!=0||!sony_touch_oe(&h->pins[2])||!sony_touch_output(&h->pins[2]))bad|=2u;
    if(sony_touch_mux(&h->pins[4])!=0||!sony_touch_oe(&h->pins[4])||sony_touch_output(&h->pins[4]))bad|=4u;
    if(sony_touch_mux(&h->pins[3])!=0||sony_touch_oe(&h->pins[3])||sony_touch_pull(&h->pins[3])!=3u)bad|=8u;
    return bad;
}
