/* SPDX-License-Identifier: GPL-2.0-only
 * Read-only F01/F12 discovery for the independently captured SO-04J S3500.
 * read() may change the RMI page selector; it must not change controls/flash.
 */
#pragma once
#include "SonyQupPio.h"
typedef int (*SONY_RMI_READ)(void *,uint16_t,uint8_t *,unsigned);
typedef struct {
    uint16_t f01_query,f01_control,f01_data,f12_query,f12_control,f12_data,objects,attention;
    uint16_t max_x,max_y;
    uint8_t max_fingers,reporting_mask,control_offsets[48],data_offsets[48];
    char product[11];
    unsigned reads,irq_bytes;
} SONY_RMI_IDENTITY;
static inline int sony_rmi_read_checked(SONY_RMI_READ read,void *context,uint16_t address,uint8_t *data,unsigned length,SONY_RMI_IDENTITY *id){
    if(!read||!data||!id||!length||length>255||length>255-(address&255u))return -101;
    ++id->reads;return read(context,address,data,length);
}
static inline int sony_rmi_offsets(SONY_RMI_READ read,void *context,uint16_t address,uint8_t *offsets,SONY_RMI_IDENTITY *id){
    uint8_t size=0,first=0,bytes[35];int e;
    if((e=sony_rmi_read_checked(read,context,address,&size,1,id)))return e;
    if(!size||size>32)return -102;
    if((e=sony_rmi_read_checked(read,context,address+1,&first,1,id)))return e;
    unsigned n=size+(first?1u:3u);if(n>sizeof bytes)return -102;
    if((e=sony_rmi_read_checked(read,context,address+1,bytes,n,id)))return e;
    return sq_presence_offsets(bytes,n,size,offsets)?-102:0;
}
/* On error the caller receives diagnostics but no READY flag. There is no
 * fallback identity: the expected geometry must be read from this controller.
 */
static inline int sony_rmi_identify(SONY_RMI_READ read,void *context,SONY_RMI_IDENTITY *out){
    if(!read||!out)return -100;
    SONY_RMI_IDENTITY id={0};uint8_t b[6];unsigned f01=0,f12=0,irqs=0;int e=0;
    for(unsigned page=0;page<5;++page){
        for(int off=0xe9;off>=5;off-=6){
            if((e=sony_rmi_read_checked(read,context,(uint16_t)((page<<8)+(unsigned)off),b,6,&id)))goto Done;
            if(!b[5]||b[5]==255)break;
            irqs+=b[4]&7u;if(irqs>32){e=-111;goto Done;}
            if(b[5]==1){if(f01++){e=-103;goto Done;}id.f01_query=(uint16_t)((page<<8)|b[0]);id.f01_control=(uint16_t)((page<<8)|b[2]);id.f01_data=(uint16_t)((page<<8)|b[3]);}
            if(b[5]==0x12){if(f12++){e=-103;goto Done;}id.f12_query=(uint16_t)((page<<8)|b[0]);id.f12_control=(uint16_t)((page<<8)|b[2]);id.f12_data=(uint16_t)((page<<8)|b[3]);}
        }
    }
    id.irq_bytes=(irqs+7u)/8u;
    if(!id.irq_bytes||f01!=1||f12!=1){e=-104;goto Done;}
    if((e=sony_rmi_read_checked(read,context,id.f01_query+11,(uint8_t *)id.product,10,&id)))goto Done;
    static const char expected[10]={'P','L','G','1','1','6','3','-','C','1'};
    for(unsigned i=0;i<10;++i)if(id.product[i]!=expected[i]){e=-105;goto Done;}
    if((e=sony_rmi_offsets(read,context,id.f12_query+4,id.control_offsets,&id)))goto Done;
    if((e=sony_rmi_offsets(read,context,id.f12_query+7,id.data_offsets,&id)))goto Done;
    if(id.control_offsets[8]==255||id.control_offsets[23]==255||id.control_offsets[28]==255||id.data_offsets[1]==255||id.data_offsets[15]==255){e=-106;goto Done;}
    if((e=sony_rmi_read_checked(read,context,id.f12_control+id.control_offsets[8],b,4,&id)))goto Done;
    id.max_x=(uint16_t)(b[0]|((uint16_t)b[1]<<8));id.max_y=(uint16_t)(b[2]|((uint16_t)b[3]<<8));
    if(id.max_x!=2159||id.max_y!=3839){e=-107;goto Done;}
    if((e=sony_rmi_read_checked(read,context,id.f12_control+id.control_offsets[23],b,2,&id)))goto Done;
    id.max_fingers=b[1];if(id.max_fingers!=10){e=-108;goto Done;}
    if((e=sony_rmi_read_checked(read,context,id.f12_control+id.control_offsets[28],b,1,&id)))goto Done;
    id.reporting_mask=b[0];if(id.reporting_mask!=255){e=-109;goto Done;}
    id.objects=id.f12_data+id.data_offsets[1];id.attention=id.f12_data+id.data_offsets[15];
    if(80u>255u-(id.objects&255u)||2u>255u-(id.attention&255u)){e=-110;goto Done;}
Done:
    *out=id;return e;
}
