/* SPDX-License-Identifier: GPL-2.0-only
 * Read-only Sony incell rail evidence. The address map is derived from this
 * phone's original DALSys /pmic/common property 3 and /pmic/target property 0x83.
 * Runtime peripheral identities must be checked before interpreting voltages.
 */
#pragma once
#ifndef SONY_TOUCH_RAIL_TYPES_DEFINED
#include <stdint.h>
#endif
typedef struct { unsigned rail, sid, address, bytes; } SONY_TOUCH_RAIL_REQUEST;
static const SONY_TOUCH_RAIL_REQUEST sony_touch_rail_requests[]={
 {14,1,0x4d00,8},{14,1,0x4d08,1},{14,1,0x4d40,7},{14,1,0x4d68,2},
 {28,1,0x5b00,8},{28,1,0x5b08,1},{28,1,0x5b40,7},{28,1,0x5b68,2}
};
#define SONY_TOUCH_RAIL_REQUEST_COUNT 8u
typedef int (*SONY_TOUCH_RAIL_READ)(void *,unsigned,unsigned,unsigned,uint8_t *,unsigned *);
typedef struct { unsigned valid_mask,apid[8];int status[8];uint8_t data[8][8]; } SONY_TOUCH_RAIL_SNAPSHOT;
static inline int sony_touch_rail_collect(SONY_TOUCH_RAIL_READ read,void *context,SONY_TOUCH_RAIL_SNAPSHOT *out){
 if(!read||!out)return -1;
 SONY_TOUCH_RAIL_SNAPSHOT fresh={0};*out=fresh;int first=0;
 for(unsigned i=0;i<SONY_TOUCH_RAIL_REQUEST_COUNT;++i){
  const SONY_TOUCH_RAIL_REQUEST *r=&sony_touch_rail_requests[i];uint8_t data[8]={0};unsigned apid=0;
  int rc=read(context,r->sid,r->address,r->bytes,data,&apid);out->status[i]=rc;
  if(rc){if(!first)first=rc;continue;}
  for(unsigned j=0;j<r->bytes;++j)out->data[i][j]=data[j];
  out->apid[i]=apid;out->valid_mask|=1u<<i;
 }
 return first;
}
