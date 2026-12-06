/* SPDX-License-Identifier: GPL-2.0-only
 * Sony MSM8998 PMIC arbiter v2/v3 observer-read transport.
 * Register/command ABI: pinned Sony drivers/spmi/spmi-pmic-arb.c.
 * No PMIC write command or regulator policy is exposed here.
 * Caller owns EE0 observer channels and serializes calls with other readers.
 */
#pragma once
#ifndef SONY_PMIC_TYPES_DEFINED
#include <stdint.h>
#endif
#define SONY_PMIC_CORE 0x0800f000u
#define SONY_PMIC_OBSERVER 0x09400000u
enum { PMIC_OK=0,PMIC_INVALID=-1,PMIC_VERSION=-2,PMIC_MISSING=-3,
       PMIC_AMBIGUOUS=-4,PMIC_TIMEOUT=-5,PMIC_TRANSFER=-6,PMIC_CLOCK=-7 };
typedef struct {
    void *context;
    uint32_t (*read32)(void *,uint32_t);
    void (*write32)(void *,uint32_t,uint32_t);
    int (*now_us)(void *,uint64_t *);
} SONY_PMIC_OBSERVER_OPS;
static inline int sony_pmic_observer_read(const SONY_PMIC_OBSERVER_OPS *b,
    unsigned sid,unsigned address,unsigned bytes,uint8_t *output,unsigned *actual_apid) {
    if(!b||!b->read32||!b->write32||!b->now_us||!output||!actual_apid||
       sid>15||address>65535||!bytes||bytes>8||(address&255u)+bytes>256)return PMIC_INVALID;
    uint64_t began=0,now=0,last=0;
    if(b->now_us(b->context,&began)||began>~(uint64_t)0-100u)return PMIC_CLOCK;
    last=began;
    uint32_t version=b->read32(b->context,SONY_PMIC_CORE);
    if(version<0x20010000u||version>=0x50000000u)return PMIC_VERSION;
    unsigned wanted=(sid<<8)|(address>>8),found=0,apid=0;
    for(unsigned i=0;i<511;++i) { /* DT reserved channel511 is never adopted. */
        uint32_t value=b->read32(b->context,SONY_PMIC_CORE+0x800u+4u*i);
        if(value&&((value>>8)&0xfffu)==wanted){++found;apid=i;}
    }
    if(!found)return PMIC_MISSING;
    if(found!=1)return PMIC_AMBIGUOUS;
    if(b->now_us(b->context,&now)||now<last)return PMIC_CLOCK;
    if(now-began>=20000)return PMIC_TIMEOUT;
    began=last=now; /* Sony's 100us budget applies to the transfer, after lookup. */
    uint32_t channel=SONY_PMIC_OBSERVER+0x8000u*apid;
    /* EXT_READL, local byte address, byte-count minus1; EE0 window. */
    b->write32(b->context,channel,(1u<<27)|((address&255u)<<4)|(bytes-1u));
    uint32_t status=0;unsigned polls=0;
    for(;polls<10000;++polls) {
        status=b->read32(b->context,channel+8);
        if(status&1u)break;
        if(b->now_us(b->context,&now)||now<last)return PMIC_CLOCK;
        if(now-began>=100)return PMIC_TIMEOUT;
        last=now;
    }
    if(polls==10000)return PMIC_CLOCK; /* Timer stopped, even if status stayed idle. */
    if((status&15u)!=1u)return PMIC_TRANSFER;
    if(b->now_us(b->context,&now)||now<last)return PMIC_CLOCK;
    if(now-began>=100)return PMIC_TIMEOUT;
    uint32_t words[2]={b->read32(b->context,channel+0x18),0};
    if(bytes>4)words[1]=b->read32(b->context,channel+0x1c);
    for(unsigned i=0;i<bytes;++i)output[i]=(uint8_t)(words[i/4]>>((i%4)*8));
    *actual_apid=apid;return PMIC_OK;
}
