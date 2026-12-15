/* SPDX-License-Identifier: MIT
 * Host runner for the exact portable writer, built only on the local Linux VM.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "SonyRamoopsAux.h"

static unsigned char *allocation,*region,*saved;
_Alignas(unsigned) static unsigned char run_id[16],source[64];
static unsigned cursor,negative_cases;

static void reset_state(void) {
    memset(allocation,0x93,SONY_AUX_REGION_BYTES+128);
    memset(region,0xa7,SONY_AUX_REGION_BYTES);
    memcpy(saved,region,SONY_AUX_REGION_BYTES);
    for(unsigned i=0;i<16;++i)run_id[i]=(unsigned char)(17+i);
    for(unsigned i=0;i<sizeof(source);++i)source[i]=(unsigned char)(119+i);
    cursor=0;
}
static void expect_rejected(unsigned char *r,unsigned rn,unsigned *next,
    const unsigned char *id,unsigned stream,const unsigned char *data,unsigned n,unsigned epoch) {
    unsigned char id_before[16],source_before[sizeof(source)];
    memcpy(id_before,run_id,16);memcpy(source_before,source,sizeof(source));
    unsigned cursor_before=cursor;
    assert(SonyAuxWrite(r,rn,next,id,stream,data,n,epoch)==0);
    assert(memcmp(region,saved,SONY_AUX_REGION_BYTES)==0);
    assert(memcmp(run_id,id_before,16)==0);
    assert(memcmp(source,source_before,sizeof(source))==0);
    assert(cursor==cursor_before);
    for(unsigned i=0;i<64;++i)assert(allocation[i]==0x93&&allocation[SONY_AUX_REGION_BYTES+64+i]==0x93);
    ++negative_cases;
}
#define REJECT(r,rn,next,id,stream,data,n,epoch) do {reset_state();expect_rejected((r),(rn),(next),(id),(stream),(data),(n),(epoch));} while(0)
static int selftest(void) {
    allocation=malloc(SONY_AUX_REGION_BYTES+128);saved=malloc(SONY_AUX_REGION_BYTES);
    assert(allocation&&saved);region=allocation+64;
    REJECT(NULL,SONY_AUX_REGION_BYTES,&cursor,run_id,1,source,1,1);
    REJECT(region,0,&cursor,run_id,1,source,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES-1,&cursor,run_id,1,source,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES,NULL,run_id,1,source,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES,&cursor,NULL,1,source,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES,&cursor,run_id,1,NULL,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES,&cursor,run_id,0,source,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES,&cursor,run_id,4,source,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES,&cursor,run_id,1,source,1,0);
    REJECT(region,SONY_AUX_REGION_BYTES,&cursor,run_id,1,source,SONY_AUX_MAX_BYTES+1,1);
    REJECT(region+1,SONY_AUX_REGION_BYTES,&cursor,run_id,1,source,1,1);
    REJECT(region+2,SONY_AUX_REGION_BYTES,&cursor,run_id,1,source,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES,(unsigned *)(void *)(source+1),run_id,1,NULL,0,1);
    REJECT(region,SONY_AUX_REGION_BYTES,&cursor,run_id,1,region+300,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES,&cursor,region+300,1,source,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES,(unsigned *)(void *)(region+300),run_id,1,source,1,1);
    reset_state();memset(run_id,0,4);expect_rejected(region,SONY_AUX_REGION_BYTES,(unsigned *)(void *)run_id,run_id,1,source,1,1);
    reset_state();memset(source,0,4);expect_rejected(region,SONY_AUX_REGION_BYTES,(unsigned *)(void *)source,run_id,1,source,sizeof(source),1);
    reset_state();memset(source,0,4);expect_rejected(region,SONY_AUX_REGION_BYTES,(unsigned *)(void *)source,run_id,1,source+1,sizeof(source)-1,1);
    reset_state();memset(run_id,0,16);expect_rejected(region,SONY_AUX_REGION_BYTES,&cursor,run_id,1,source,1,1);
    reset_state();cursor=193;expect_rejected(region,SONY_AUX_REGION_BYTES,&cursor,run_id,1,source,1,1);
    reset_state();cursor=192;expect_rejected(region,SONY_AUX_REGION_BYTES,&cursor,run_id,1,NULL,0,1);
    reset_state();cursor=191;expect_rejected(region,SONY_AUX_REGION_BYTES,&cursor,run_id,1,source,SONY_AUX_PAYLOAD_BYTES+1,1);
    REJECT((unsigned char *)(uintptr_t)(~(uintptr_t)0-4095),SONY_AUX_REGION_BYTES,&cursor,run_id,1,source,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES,&cursor,run_id,1,(unsigned char *)(uintptr_t)(~(uintptr_t)0-2),4,1);
    REJECT(region,SONY_AUX_REGION_BYTES,&cursor,(unsigned char *)(uintptr_t)(~(uintptr_t)0-2),1,source,1,1);
    REJECT(region,SONY_AUX_REGION_BYTES,(unsigned *)(uintptr_t)(~(uintptr_t)0-3),run_id,1,source,1,1);
    /* Success must preserve all input bytes and the guards too. */
    reset_state();unsigned char id_copy[16],source_copy[sizeof(source)];
    memcpy(id_copy,run_id,16);memcpy(source_copy,source,sizeof(source));
    assert(SonyAuxWrite(region,SONY_AUX_REGION_BYTES,&cursor,run_id,3,source,sizeof(source),0xffffffffu)==1&&cursor==1);
    assert(!memcmp(id_copy,run_id,16)&&!memcmp(source_copy,source,sizeof(source)));
    for(unsigned i=0;i<64;++i)assert(allocation[i]==0x93&&allocation[SONY_AUX_REGION_BYTES+64+i]==0x93);
    printf("{\"passed\":true,\"rejection_cases\":%u,\"guard_bytes_checked\":128,\"immutable_inputs\":true}\n",negative_cases);
    free(saved);free(allocation);return 0;
}
static unsigned parse_unsigned(const char *s) {
    char *end;unsigned long n=strtoul(s,&end,10);
    assert(*s&&!*end&&n<=0xfffffffful);return (unsigned)n;
}
/* output start-slot run-id-hex epoch stream:fixture [stream:fixture ...] */
static int write_files(int argc,char **argv) {
    assert(argc>=6&&strlen(argv[3])==32);
    unsigned char id[16];
    for(unsigned i=0;i<16;++i){char hex[3]={argv[3][2*i],argv[3][2*i+1],0};char *end;unsigned long n=strtoul(hex,&end,16);assert(!*end);id[i]=(unsigned char)n;}
    unsigned next=parse_unsigned(argv[2]),epoch=parse_unsigned(argv[4]);
    unsigned char *guard=malloc(SONY_AUX_REGION_BYTES+128);assert(guard);
    memset(guard,0x93,SONY_AUX_REGION_BYTES+128);unsigned char *banks=guard+64;
    memset(banks,0,SONY_AUX_REGION_BYTES);
    printf("{\"writes\":[");
    for(int a=5;a<argc;++a) {
        const char *colon=strchr(argv[a],':');assert(colon&&colon==argv[a]+1&&argv[a][0]>='1'&&argv[a][0]<='3');
        FILE *in=fopen(colon+1,"rb");assert(in);assert(!fseek(in,0,SEEK_END));long length=ftell(in);assert(length>=0&&length<=(long)SONY_AUX_MAX_BYTES+1);rewind(in);
        unsigned char *data=malloc((size_t)length+1);assert(data);assert(fread(data,1,(size_t)length,in)==(size_t)length);fclose(in);
        unsigned char *copy=malloc((size_t)length+1);assert(copy);memcpy(copy,data,(size_t)length);
        unsigned result=SonyAuxWrite(banks,SONY_AUX_REGION_BYTES,&next,id,(unsigned)(argv[a][0]-'0'),data,(unsigned)length,epoch);
        assert(!memcmp(copy,data,(size_t)length));free(copy);free(data);
        if(a>5)printf(",");
        printf("{\"stream\":%u,\"slots\":%u,\"next_slot\":%u}",(unsigned)(argv[a][0]-'0'),result,next);
    }
    printf("],\"next_slot\":%u,\"guards_unchanged\":true}\n",next);
    for(unsigned i=0;i<64;++i)assert(guard[i]==0x93&&guard[SONY_AUX_REGION_BYTES+64+i]==0x93);
    FILE *out=fopen(argv[1],"wb");assert(out);assert(fwrite(banks,1,SONY_AUX_REGION_BYTES,out)==SONY_AUX_REGION_BYTES);assert(!fclose(out));free(guard);return 0;
}
int main(int argc,char **argv) {
    if(argc==2&&!strcmp(argv[1],"--selftest"))return selftest();
    return write_files(argc,argv);
}
