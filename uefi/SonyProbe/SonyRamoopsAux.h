/* SPDX-License-Identifier: MIT
 * Project binary carriers in already-reserved Linux ramoops dmesg slots.
 * This is diagnostic transport, not a claim that Linux logged a panic.
 * The caller validates the physical DT layout and cleans caches before reset.
 */
#pragma once
#define SONY_AUX_BANK_BYTES 4096u
#define SONY_AUX_BANKS 192u
#define SONY_AUX_REGION_BYTES (SONY_AUX_BANK_BYTES*SONY_AUX_BANKS)
#define SONY_AUX_PAYLOAD_BYTES 3968u
#define SONY_AUX_MAX_BYTES (SONY_AUX_PAYLOAD_BYTES*SONY_AUX_BANKS)

static unsigned SonyAuxFnv(const unsigned char *p,unsigned n) {
    unsigned h=2166136261u;
    for(unsigned i=0;i<n;++i)h=(h^p[i])*16777619u;
    return h;
}
static void SonyAuxPut32(unsigned char *p,unsigned value) {
    for(unsigned i=0;i<4;++i)p[i]=(unsigned char)(value>>(i*8));
}
static int SonyAuxOverlaps(const void *a,unsigned an,const void *b,unsigned bn) {
    unsigned long x=(unsigned long)a,y=(unsigned long)b;
    if(x>~0ul-an||y>~0ul-bn)return 1;
    return an&&bn&&x<y+bn&&y<x+an;
}
/* Return number of committed slots, or zero without changing any bytes.
 * Stream 1 = compressed kernel log; 2 = complete PNG; 3 = explicit selftest.
 * Empty streams are represented by one zero-length payload record.
 */
static unsigned SonyAuxWrite(unsigned char *region,unsigned region_bytes,
    unsigned *next_slot,const unsigned char run_id[16],unsigned stream,
    const unsigned char *input,unsigned length,unsigned epoch) {
    static const unsigned char magic[8]={'X','Z','P','A','U','X','1',0};
    if(!region||!next_slot||!run_id||(!input&&length)||
       region_bytes!=SONY_AUX_REGION_BYTES||length>SONY_AUX_MAX_BYTES||
       stream<1||stream>3||!epoch||sizeof(unsigned)!=4||sizeof(unsigned long)!=sizeof(void *))return 0;
    /* Validate alignment before the counter read or any unsigned stores.
     * The hardware region is page aligned; reject invalid model/caller input. */
    if((unsigned long)region%__alignof__(unsigned)||
       (unsigned long)next_slot%__alignof__(unsigned))return 0;
    if(SonyAuxOverlaps(region,region_bytes,input,length)||
       SonyAuxOverlaps(region,region_bytes,run_id,16)||
       SonyAuxOverlaps(region,region_bytes,next_slot,sizeof(*next_slot))||
       SonyAuxOverlaps(next_slot,sizeof(*next_slot),run_id,16)||
       SonyAuxOverlaps(next_slot,sizeof(*next_slot),input,length))return 0;
    unsigned first=*next_slot,count=length?(length+SONY_AUX_PAYLOAD_BYTES-1)/SONY_AUX_PAYLOAD_BYTES:1;
    if(first>SONY_AUX_BANKS||count>SONY_AUX_BANKS-first)return 0;
    unsigned nonzero=0;for(unsigned i=0;i<16;++i)nonzero|=run_id[i];
    if(!nonzero)return 0;
    unsigned whole_hash=SonyAuxFnv(input,length);
    unsigned char stamp[32],digits[10];unsigned used=0,dn=0,value=epoch;
    for(unsigned i=0;i<4;++i)stamp[used++]='=';
    do{digits[dn++]=(unsigned char)('0'+value%10);value/=10;}while(value);
    while(dn)stamp[used++]=digits[--dn];
    stamp[used++]='.';stamp[used++]='0';stamp[used++]='-';stamp[used++]='D';stamp[used++]='\n';
    if(used+64+SONY_AUX_PAYLOAD_BYTES>SONY_AUX_BANK_BYTES-12)return 0;
    for(unsigned i=0;i<count;++i) {
        unsigned offset=i*SONY_AUX_PAYLOAD_BYTES,part=length-offset;
        if(part>SONY_AUX_PAYLOAD_BYTES)part=SONY_AUX_PAYLOAD_BYTES;
        unsigned char *bank=region+(first+i)*SONY_AUX_BANK_BYTES;
        volatile unsigned *ram_header=(volatile unsigned *)(void *)bank;
        ram_header[0]=0;
        for(unsigned j=0;j<used;++j)bank[12+j]=stamp[j];
        unsigned char *header=bank+12+used;
        for(unsigned j=0;j<8;++j)header[j]=magic[j];
        for(unsigned j=0;j<16;++j)header[8+j]=run_id[j];
        unsigned fields[10]={1,64,stream,i,count,offset,part,length,whole_hash,SonyAuxFnv(input?input+offset:input,part)};
        for(unsigned j=0;j<10;++j)SonyAuxPut32(header+24+j*4,fields[j]);
        for(unsigned j=0;j<part;++j)header[64+j]=input[offset+j];
        unsigned size=used+64+part;
        ram_header[1]=size;ram_header[2]=size;
        __sync_synchronize();
        ram_header[0]=0x43474244u;
    }
    __sync_synchronize();*next_slot=first+count;
    return count;
}
