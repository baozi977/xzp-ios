/* SPDX-License-Identifier: GPL-2.0-only
 * Temporary ownership of idle Sony QUP5. No PMIC, reset or vddio writes.
 * A caller must verify the actual regulators ON in this firmware session.
 */
#pragma once
#include "SonyTouchHandoff.h"
#include "SonyRmiProbe.h"
typedef struct {void *context;SONY_TOUCH_READ32 read32;void (*write32)(void *,uint32_t,uint32_t);void (*delay)(void *,unsigned);} SONY_TOUCH_HW;
typedef struct {
    SONY_TOUCH_HW hw;SONY_TOUCH_HANDOFF before;SONY_QUP qup;
    uint32_t saved_qup[10];unsigned clock_owned,pins_owned,qup_owned;
    unsigned page_known;uint8_t initial_page;int restore_error;
} SONY_TOUCH_BUS;
/* Writable configuration only; never restore I2C status/interrupt W1C words. */
static const unsigned sony_touch_qup_save_offsets[10]={0,8,0x20,0x28,0x100,0x150,0x200,0x208,0x400,0x408};
static inline uint32_t stb_read(void *p,unsigned o){SONY_TOUCH_BUS *b=p;return b->hw.read32(b->hw.context,SONY_TOUCH_QUP_BASE+o);}
static inline void stb_write(void *p,unsigned o,uint32_t v){SONY_TOUCH_BUS *b=p;b->hw.write32(b->hw.context,SONY_TOUCH_QUP_BASE+o,v);}
static inline void stb_delay(void *p,unsigned us){SONY_TOUCH_BUS *b=p;b->hw.delay(b->hw.context,us);}
static inline void stb_update(SONY_TOUCH_BUS *b,uint32_t address,uint32_t mask,uint32_t value){uint32_t old=b->hw.read32(b->hw.context,address);b->hw.write32(b->hw.context,address,(old&~mask)|(value&mask));}
static inline int sony_touch_bus_close(SONY_TOUCH_BUS *b){
    if(!b||!b->hw.read32||!b->hw.write32||!b->hw.delay)return -120;
    int error=0;
    if(b->qup_owned){
        if(b->page_known&&b->qup.page!=b->initial_page){
            uint8_t select[]={0x81,0x58,0x83,2,0xff,b->initial_page};
            if(sq_transfer(&b->qup,select,sizeof select,0,0))error=-121;
            else {
                uint8_t tags[]={0x81,0x58,0x82,1,0xff,0x81,0x59,0x87,1},raw[3];
                if(sq_transfer(&b->qup,tags,sizeof tags,raw,sizeof raw)||raw[2]!=b->initial_page)error=-121;
                else b->qup.page=b->initial_page;
            }
        }
        stb_write(b,12,1);stb_delay(b,100);
        if(sq_state(&b->qup,0))error=-122;
        for(unsigned i=0;i<10;++i)stb_write(b,sony_touch_qup_save_offsets[i],b->saved_qup[i]);
        for(unsigned i=0;i<10;++i)if(stb_read(b,sony_touch_qup_save_offsets[i])!=b->saved_qup[i])error=-123;
    }
    if(b->pins_owned){
        for(unsigned i=0;i<2;++i)b->hw.write32(b->hw.context,b->before.pins[i].base,b->before.pins[i].cfg);
        for(unsigned i=0;i<2;++i)if(b->hw.read32(b->hw.context,b->before.pins[i].base)!=b->before.pins[i].cfg)error=-124;
    }
    if(b->clock_owned){
        stb_update(b,SONY_TOUCH_GCC_CORE_CBCR,1,b->before.core_cbcr);
        stb_update(b,SONY_TOUCH_GCC_VOTE,1u<<17,b->before.vote);
        if(((b->hw.read32(b->hw.context,SONY_TOUCH_GCC_CORE_CBCR)^b->before.core_cbcr)&1u)||
           ((b->hw.read32(b->hw.context,SONY_TOUCH_GCC_VOTE)^b->before.vote)&(1u<<17)))error=-125;
    }
    /* Preserve flags on failure: the caller must retain the snapshot rather
     * than advertise successful cleanup or silently reopen this object. */
    b->restore_error=error;
    if(!error)b->clock_owned=b->pins_owned=b->qup_owned=0;
    return error;
}
/* One-shot object: open initializes *b. Always close even when open fails;
 * do not reopen until its prior close succeeded. rails_verified is a real
 * on-session hardware readback, never a cached Android observation.
 * Merely matching GPIOs cannot establish rail power.
 */
static inline int sony_touch_bus_open(SONY_TOUCH_BUS *b,const SONY_TOUCH_HW *hw,unsigned rails_verified){
    if(!b||!hw||!hw->read32||!hw->write32||!hw->delay)return -120;
    SONY_TOUCH_BUS initial={0};initial.hw=*hw;*b=initial;
    if(sony_touch_handoff_pins_clocks(hw->read32,hw->context,&b->before))return -126;
    if(!rails_verified)return -127;
    /* SDA/SCL can be assigned below; reset/vddio/IRQ must already match the
     * retained, active Sony panel contract. Cold incell power is separate. */
    if(sony_touch_pin_mismatch(&b->before)&~1u)return -128;
    if((b->before.cfg_rcgr&0x700u)||(b->before.cfg_rcgr&31u)>1u)return -129;
    b->clock_owned=1;stb_update(b,SONY_TOUCH_GCC_VOTE,1u<<17,1u<<17);stb_update(b,SONY_TOUCH_GCC_CORE_CBCR,1,1);
    unsigned tick;
    for(tick=0;tick<20000;++tick){if(!((hw->read32(hw->context,SONY_TOUCH_GCC_CORE_CBCR)|hw->read32(hw->context,SONY_TOUCH_GCC_IFACE_CBCR))&0x80000000u))break;hw->delay(hw->context,1);}
    if(tick==20000)return -131;
    if(sony_touch_handoff_qup(hw->read32,hw->context,&b->before))return -131;
    if((b->before.qup_state&3u)||(b->before.qup_status&0x100u))return -130;
    for(unsigned i=0;i<10;++i)b->saved_qup[i]=hw->read32(hw->context,SONY_TOUCH_QUP_BASE+sony_touch_qup_save_offsets[i]);
    b->pins_owned=1;
    for(unsigned i=0;i<2;++i)stb_update(b,b->before.pins[i].base,0x3cu|0x200u,3u<<2);
    unsigned modes=b->before.qup_modes,ob=modes&3u,ib=(modes>>5)&3u;static const unsigned sizes[3]={4,16,32};
    if(ob>2||ib>2)return -132;
    b->qup.context=b;b->qup.read=stb_read;b->qup.write=stb_write;b->qup.delay=stb_delay;b->qup.clock_control=0x35d;b->qup.page=256;
    b->qup.tx_fifo=sizes[ob]*(2u<<((modes>>2)&7));b->qup.rx_block=sizes[ib];b->qup.rx_fifo=sizes[ib]*(2u<<((modes>>7)&7));
    b->qup_owned=1;
    uint8_t tags[]={0x81,0x58,0x82,1,0xff,0x81,0x59,0x87,1},raw[3];
    int e=sq_transfer(&b->qup,tags,sizeof tags,raw,sizeof raw);if(e)return e;
    b->initial_page=raw[2];b->page_known=1;b->qup.page=raw[2];return 0;
}
static inline int sony_touch_bus_read(void *p,uint16_t a,uint8_t *data,unsigned n){
    SONY_TOUCH_BUS *b=p;if(!b||!b->qup_owned||!b->page_known)return -133;
    return sq_rmi_read(&b->qup,a,data,n);
}

typedef struct {int open_error,probe_error,restore_error;SONY_RMI_IDENTITY identity;SONY_TOUCH_HANDOFF before;} SONY_TOUCH_PROBE_RESULT;
/* No allocation and no early exit after acquiring hardware. A successful
 * cleanup cannot turn a failed identity probe into success. */
static inline int sony_touch_probe_once(const SONY_TOUCH_HW *hw,unsigned rails_verified,SONY_TOUCH_PROBE_RESULT *out){
    if(!out||!hw||!hw->read32||!hw->write32||!hw->delay)return -120;
    SONY_TOUCH_BUS bus={0};SONY_TOUCH_PROBE_RESULT result={0};
    result.open_error=sony_touch_bus_open(&bus,hw,rails_verified);
    result.before=bus.before;
    result.probe_error=result.open_error?result.open_error:sony_rmi_identify(sony_touch_bus_read,&bus,&result.identity);
    result.restore_error=sony_touch_bus_close(&bus);
    *out=result;
    return result.probe_error?result.probe_error:result.restore_error;
}
