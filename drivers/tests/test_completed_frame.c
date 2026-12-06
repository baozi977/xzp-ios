#include <stdio.h>
#include <stdlib.h>
#include "SonyCompletedFrame.h"
static unsigned checks=0;
#define CHECK(x) do {++checks;if(!(x)){fprintf(stderr,"check %u failed: %s at %d\n",checks,#x,__LINE__);exit(1);}}while(0)
static uint8_t run[16]={1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
static int capture(void *s,const void *p,uint64_t f,uint32_t surface,uint32_t seq,uint32_t intent,int visible) {
    return sony_cf_capture(s,SONY_CF_BYTES,p,SONY_CF_PIXELS,1080,1920,3240,24,17,run,f,1000+f,surface,seq,intent,visible);
}
int main(void) {
    uint8_t *s=malloc(SONY_CF_BYTES+16),*p=malloc(SONY_CF_PIXELS),*saved=malloc(SONY_CF_BYTES);
    CHECK(s&&p&&saved);memset(s,0xaa,SONY_CF_BYTES+16);memset(p,0,SONY_CF_PIXELS);
    CHECK(sony_cf_init(s,SONY_CF_BYTES,17,run)==1);
    CHECK(!sony_cf_read(s,SONY_CF_BYTES,17,run,NULL));
    CHECK(capture(s,p,1,2,1,0,1)==0);
    p[0]=23;p[SONY_CF_PIXELS-1]=47;p[540*3]=81;
    CHECK(capture(s,p,2,2,1,0,1)==1);
    SonyCompletedFrame h;
    const uint8_t *pixels=sony_cf_read(s,SONY_CF_BYTES,17,run,&h);
    CHECK(pixels==s+SONY_CF_PIXEL_OFFSET);
    CHECK(h.frame==2 && h.surface==2 && h.sequence==1 && h.generation==2);
    CHECK(h.selection==SONY_CF_LAST_NONBLACK_VISIBLE && h.pixel_bytes==6220800);
    CHECK(!memcmp(p,pixels,SONY_CF_PIXELS));
    CHECK(s[SONY_CF_BYTES]==0xaa && s[SONY_CF_BYTES+15]==0xaa);
    memcpy(saved,s,SONY_CF_BYTES);
    /* Later blanking, a clear, hidden render or non-submission preserves it. */
    memset(p,0,SONY_CF_PIXELS);
    CHECK(capture(s,p,3,3,2,0,1)==0);
    CHECK(!memcmp(saved,s,SONY_CF_BYTES));
    p[17]=73;
    CHECK(capture(s,p,3,3,2,7,1)==0);
    CHECK(capture(s,p,3,3,2,0,0)==0);
    CHECK(capture(s,p,3,0,2,0,1)==0);
    CHECK(capture(s,p,3,3,0,0,1)==0);
    CHECK(!memcmp(saved,s,SONY_CF_BYTES));
    CHECK(capture(s,p,2,3,2,0,1)==-1);
    CHECK(!memcmp(saved,s,SONY_CF_BYTES));
    CHECK(capture(s,p,4,3,2,0,1)==1);
    CHECK(sony_cf_read(s,SONY_CF_BYTES,17,run,&h)!=NULL && h.frame==4);
    CHECK(!memcmp(p,s+SONY_CF_PIXEL_OFFSET,SONY_CF_PIXELS));
    memcpy(saved,s,SONY_CF_BYTES);
    uint8_t wrong[16];memcpy(wrong,run,16);wrong[15]^=1;
    CHECK(!sony_cf_read(s,SONY_CF_BYTES,18,run,NULL));
    CHECK(!sony_cf_read(s,SONY_CF_BYTES,17,wrong,NULL));
    CHECK(!sony_cf_read(s,SONY_CF_BYTES-1,17,run,NULL));
    CHECK(!sony_cf_read(s+1,SONY_CF_BYTES,17,run,NULL));
    CHECK(!sony_cf_read(s,SIZE_MAX,17,run,NULL));
    CHECK(!sony_cf_read(s,SONY_CF_BYTES,17,((SonyCompletedFrame *)s)->run_id,NULL));
    CHECK(!sony_cf_read(s,SONY_CF_BYTES,17,run,(SonyCompletedFrame *)(s+8)));
    s[SONY_CF_PIXEL_OFFSET+SONY_CF_PIXELS-1]^=1;
    CHECK(!sony_cf_read(s,SONY_CF_BYTES,17,run,NULL));
    memcpy(s,saved,SONY_CF_BYTES);
    ((SonyCompletedFrame *)s)->generation|=1;
    CHECK(!sony_cf_read(s,SONY_CF_BYTES,17,run,NULL));
    CHECK(capture(s,p,5,3,3,0,1)==-1);
    memcpy(s,saved,SONY_CF_BYTES);
    ((SonyCompletedFrame *)s)->sequence^=1;
    CHECK(!sony_cf_read(s,SONY_CF_BYTES,17,run,NULL));
    CHECK(capture(s,p,5,3,3,0,1)==-1);
    memcpy(s,saved,SONY_CF_BYTES);
    ((SonyCompletedFrame *)s)->reserved[6]=1;
    ((SonyCompletedFrame *)s)->header_hash=sony_cf_header_hash((SonyCompletedFrame *)s);
    CHECK(!sony_cf_read(s,SONY_CF_BYTES,17,run,NULL));
    memcpy(s,saved,SONY_CF_BYTES);
    ((SonyCompletedFrame *)s)->generation=0xfffffffeu;
    ((SonyCompletedFrame *)s)->header_hash=sony_cf_header_hash((SonyCompletedFrame *)s);
    CHECK(capture(s,p,5,3,3,0,1)==-1);
    memcpy(s,saved,SONY_CF_BYTES);
    CHECK(capture(s,s+SONY_CF_PIXEL_OFFSET,5,3,3,0,1)==-1);
    CHECK(capture(s,(void *)(UINTPTR_MAX-8),5,3,3,0,1)==-1);
    CHECK(sony_cf_capture(s,SONY_CF_BYTES,p,SONY_CF_PIXELS-1,1080,1920,3240,24,17,run,5,1005,3,3,0,1)==-1);
    CHECK(sony_cf_capture(s,SONY_CF_BYTES,p,SONY_CF_PIXELS,1080,1920,3244,24,17,run,5,1005,3,3,0,1)==-1);
    CHECK(sony_cf_capture(s,SONY_CF_BYTES,p,SONY_CF_PIXELS,1080,1920,3240,32,17,run,5,1005,3,3,0,1)==-1);
    CHECK(sony_cf_capture(s,SONY_CF_BYTES,p,SONY_CF_PIXELS,1081,1920,3240,24,17,run,5,1005,3,3,0,1)==-1);
    CHECK(sony_cf_capture(s,SONY_CF_BYTES,p,SONY_CF_PIXELS,1080,1920,3240,24,17,wrong,5,1005,3,3,0,1)==-1);
    CHECK(!memcmp(s,saved,SONY_CF_BYTES));
    CHECK(!sony_cf_init(s,SONY_CF_BYTES-1,17,run));
    CHECK(!sony_cf_init(s+1,SONY_CF_BYTES,17,run));
    CHECK(!sony_cf_init(s,SIZE_MAX,17,run));
    CHECK(!sony_cf_init(s,SONY_CF_BYTES,0,run));
    CHECK(!sony_cf_init(s,SONY_CF_BYTES,17,NULL));
    uint8_t zero[16]={0};
    CHECK(!sony_cf_init(s,SONY_CF_BYTES,17,zero));
    CHECK(!sony_cf_init(s,SONY_CF_BYTES,17,((SonyCompletedFrame *)s)->run_id));
    CHECK(!memcmp(s,saved,SONY_CF_BYTES));
    free(saved);free(p);free(s);
    printf("{\"passed\":true,\"checks\":%u,\"hardware_tested\":false,\"desktop_verified\":false}\n",checks);
    return 0;
}
