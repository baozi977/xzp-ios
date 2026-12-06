/* SPDX-License-Identifier: GPL-2.0-only
 * QUP v2 PIO adapted from DinnerABC/UniXNU-cheeseburger CheeseburgerTouch.cpp
 * ca295690b23d3bc39a849f1dd34faf2175f3ff05 and Sony's i2c-msm-v2.c.
 * Board setup remains in the Sony adapter; this engine only addresses QUP registers.
 */
#pragma once
#ifndef SONY_QUP_TYPES_DEFINED
#include <stdint.h>
#endif
typedef struct {
 void *context;uint32_t (*read)(void*,unsigned);void (*write)(void*,unsigned,uint32_t);void (*delay)(void*,unsigned);
 unsigned rx_block,rx_fifo,tx_fifo,clock_control,page;uint32_t last_status,last_error,last_operation;
} SONY_QUP;
static inline uint32_t sq_read(SONY_QUP*q,unsigned off){return q->read(q->context,off);}
static inline void sq_write(SONY_QUP*q,unsigned off,uint32_t value){q->write(q->context,off,value);}
static inline int sq_state(SONY_QUP*q,unsigned state){
 for(unsigned i=0;i<200;i++){
  if(sq_read(q,4)&4){sq_write(q,4,state);for(unsigned j=0;j<200;j++){if((sq_read(q,4)&7)==(state|4))return 0;q->delay(q->context,1);}break;}
  q->delay(q->context,1);
 }return -2;
}
static inline int sq_transfer(SONY_QUP*q,const uint8_t*tx,unsigned nt,uint8_t*rx,unsigned nr){
 if(!q||!q->read||!q->write||!q->delay||!tx||!nt||nt>16||nt>q->tx_fifo||nr>257||(nr&&!rx)||!q->rx_fifo||!q->rx_block)return -3;
 int error;sq_write(q,12,1);if((error=sq_state(q,0)))return error;
 if(sq_read(q,0x404)&0x100)return -4;
 sq_write(q,0,0x207|(nr?0:0x80));sq_write(q,0x408,1);if(!(sq_read(q,4)&16))return -5;
 unsigned block=nr>q->rx_fifo;sq_write(q,8,0xc000|(block?0x1000:0));
 sq_write(q,0x100,0);sq_write(q,0x150,nt);sq_write(q,0x200,block?nr:0);sq_write(q,0x208,block?0:nr);
 sq_write(q,0x20,0);sq_write(q,0x28,0);sq_write(q,0x1c,0x7c);
 if((error=sq_state(q,1)))return error;
 sq_write(q,0x400,q->clock_control);
 if((error=sq_state(q,3)))return error;
 for(unsigned a=0;a<nt;a+=4){uint32_t value=0;for(unsigned k=0;k<4&&a+k<nt;k++)value|=(uint32_t)tx[a+k]<<(8*k);sq_write(q,0x110,value);}
 if((error=sq_state(q,1)))return error;
 unsigned got=0;
 for(unsigned ms=0;ms<50;ms++){
  uint32_t operation=sq_read(q,0x18),status=sq_read(q,0x404),fault=sq_read(q,0x1c);
  q->last_status=status;q->last_error=fault;q->last_operation=operation;
  if((status&0x38000fc)||(fault&0x7c)){error=(status&8)?-6:-7;break;}
  if(operation&0x100)sq_write(q,0x18,0x100);
  if(nr&&(operation&0x200)){
   sq_write(q,0x18,0x200);unsigned take=block?((operation&0x2000)?q->rx_block:0):q->rx_fifo;
   if(take>nr-got)take=nr-got;
   for(unsigned i=0;i<take;i+=4){uint32_t word=sq_read(q,0x218);for(unsigned k=0;k<4&&i+k<take;k++)rx[got++]=(uint8_t)(word>>(8*k));}
  }
  if((!nr||got==nr)&&(operation&0x400)&&!(status&0x100)){error=sq_state(q,0);return error;}
  q->delay(q->context,1000);
 }
 if(!error)error=-8;
 sq_write(q,12,1);q->page=256;return error;
}
static inline int sq_rmi_read(SONY_QUP*q,uint16_t address,uint8_t*data,unsigned count){
 if(!q||!q->read||!q->write||!q->delay||!data||!count||count>255||(address&255)==255||count>255-(address&255))return -9;
 unsigned page=address>>8;int e;
 if(q->page!=page){uint8_t select[]={0x81,0x58,0x83,2,0xff,(uint8_t)page};e=sq_transfer(q,select,sizeof select,0,0);if(e){q->page=256;return e;}q->page=page;}
 // Sony's independently measured 7-bit device address is 0x2c: write/read bytes 0x58/0x59.
 uint8_t tags[]={0x81,0x58,0x82,1,(uint8_t)address,0x81,0x59,0x87,(uint8_t)count},raw[257];
 e=sq_transfer(q,tags,sizeof tags,raw,count+2);if(e){q->page=256;return e;}
 for(unsigned i=0;i<count;i++)data[i]=raw[i+2];
 return 0;
}
/* Bounded control restoration only: up to four bytes, never the page register.
 * A failed transfer invalidates the cached selector, including a lost ACK. */
static inline int sq_rmi_write_control(SONY_QUP *q,uint16_t address,const uint8_t *data,unsigned count){
 if(!q||!q->read||!q->write||!q->delay||!data||!count||count>4||(address&255u)==255||count>255u-(address&255u))return -9;
 unsigned page=address>>8;int e;
 if(q->page!=page){uint8_t select[]={0x81,0x58,0x83,2,0xff,(uint8_t)page};e=sq_transfer(q,select,sizeof select,0,0);if(e){q->page=256;return e;}q->page=page;}
 uint8_t tags[9]={0x81,0x58,0x83,(uint8_t)(count+1),(uint8_t)address};
 for(unsigned i=0;i<count;++i)tags[5+i]=data[i];
 e=sq_transfer(q,tags,5+count,0,0);if(e)q->page=256;return e;
}
static inline int sq_presence_offsets(const uint8_t*descriptor,unsigned length,unsigned presence,uint8_t offsets[48]){
 if(!descriptor||!offsets||!length||!presence||presence>32)return -1;
 unsigned skip=descriptor[0]?1:3;
 if(length!=skip+presence)return -1;
 unsigned next=0;for(unsigned i=0;i<48;i++){offsets[i]=255;if(i<presence*8&&(descriptor[skip+i/8]&(1u<<(i%8))))offsets[i]=(uint8_t)next++;}
 return 0;
}
