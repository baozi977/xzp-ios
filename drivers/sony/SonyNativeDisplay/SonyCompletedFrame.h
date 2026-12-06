/* SPDX-License-Identifier: MIT
 * Last nonblack, visible, completed Sony panel frame. Caller owns the buffer.
 * Pixels are copied while the native display transaction still owns its input;
 * neither a surface ID nor a late IOSurface lookup is used to recover them.
 */
#pragma once
#ifndef SONY_CF_EXTERNAL_TYPES
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#endif
#ifndef SONY_CF_COPY
#define SONY_CF_COPY memcpy
#define SONY_CF_ZERO memset
#define SONY_CF_COMPARE memcmp
#endif

#define SONY_CF_MAGIC 0x53434631u
#define SONY_CF_VERSION 1u
#define SONY_CF_PIXEL_OFFSET 4096u
#define SONY_CF_WIDTH 1080u
#define SONY_CF_HEIGHT 1920u
#define SONY_CF_STRIDE 3240u
#define SONY_CF_PIXELS (SONY_CF_STRIDE * SONY_CF_HEIGHT)
#define SONY_CF_BYTES (SONY_CF_PIXEL_OFFSET + SONY_CF_PIXELS)
#define SONY_CF_BGR888 24u
#define SONY_CF_LAST_NONBLACK_VISIBLE 1u

typedef struct SonyCompletedFrame {
    uint32_t magic,version,header_bytes,state,generation,epoch;
    uint32_t width,height,stride,pixel_bytes,format,selection;
    uint8_t run_id[16];
    uint64_t frame,time_ns;
    uint32_t surface,sequence,intent,pixel_hash,header_hash,reserved[7];
} SonyCompletedFrame;

#if defined(__cplusplus)
static_assert(sizeof(SonyCompletedFrame)==128,"Completed frame ABI");
#else
_Static_assert(sizeof(SonyCompletedFrame)==128,"Completed frame ABI");
#endif

static inline uint32_t sony_cf_hash(const void *data,size_t size) {
    const uint8_t *p=(const uint8_t *)data;uint32_t h=2166136261u;
    size_t i=0;
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
    for(;i+8<=size;i+=8) {
        uint64_t w;SONY_CF_COPY(&w,p+i,sizeof(w));
        h=(h^(uint32_t)(w&0xffu))*16777619u;
        h=(h^(uint32_t)((w>>8)&0xffu))*16777619u;
        h=(h^(uint32_t)((w>>16)&0xffu))*16777619u;
        h=(h^(uint32_t)((w>>24)&0xffu))*16777619u;
        h=(h^(uint32_t)((w>>32)&0xffu))*16777619u;
        h=(h^(uint32_t)((w>>40)&0xffu))*16777619u;
        h=(h^(uint32_t)((w>>48)&0xffu))*16777619u;
        h=(h^(uint32_t)((w>>56)&0xffu))*16777619u;
    }
#endif
    for(;i<size;++i)h=(h^p[i])*16777619u;
    return h;
}
static inline int sony_cf_pixels_differ(const uint8_t *a,const uint8_t *b,size_t n) {
    size_t i=0;
    for(;i+32<=n;i+=32) {
        uint64_t a0,a1,a2,a3,b0,b1,b2,b3;
        SONY_CF_COPY(&a0,a+i,8);SONY_CF_COPY(&a1,a+i+8,8);
        SONY_CF_COPY(&a2,a+i+16,8);SONY_CF_COPY(&a3,a+i+24,8);
        SONY_CF_COPY(&b0,b+i,8);SONY_CF_COPY(&b1,b+i+8,8);
        SONY_CF_COPY(&b2,b+i+16,8);SONY_CF_COPY(&b3,b+i+24,8);
        if((a0^b0)|(a1^b1)|(a2^b2)|(a3^b3))return 1;
    }
    for(;i<n;++i)if(a[i]!=b[i])return 1;
    return 0;
}
static inline int sony_cf_has_nonblack(const uint8_t *p,size_t n) {
    size_t i=0;
    for(;i+32<=n;i+=32) {
        uint64_t w0,w1,w2,w3;
        SONY_CF_COPY(&w0,p+i,8);SONY_CF_COPY(&w1,p+i+8,8);
        SONY_CF_COPY(&w2,p+i+16,8);SONY_CF_COPY(&w3,p+i+24,8);
        if(w0|w1|w2|w3)return 1;
    }
    for(;i<n;++i)if(p[i])return 1;
    return 0;
}
static inline uint32_t sony_cf_header_hash(const SonyCompletedFrame *h) {
    SonyCompletedFrame copy=*h;copy.header_hash=0;
    return sony_cf_hash(&copy,sizeof(copy));
}
static inline int sony_cf_run_valid(const uint8_t *run) {
    if(!run)return 0;
    uint8_t bits=0;
    for(unsigned i=0;i<16;++i)bits|=run[i];
    return bits!=0;
}
static inline int sony_cf_range(uintptr_t p,size_t n) {
    return p && n && n<=UINTPTR_MAX-p;
}
static inline int sony_cf_alias(const void *a,size_t an,const void *b,size_t bn) {
    uintptr_t x=(uintptr_t)a,y=(uintptr_t)b;
    return !sony_cf_range(x,an)||!sony_cf_range(y,bn)||(x<y+bn && y<x+an);
}
static inline int sony_cf_owner(const SonyCompletedFrame *h,uint32_t epoch,const uint8_t *run) {
    return h && epoch && sony_cf_run_valid(run) && h->magic==SONY_CF_MAGIC &&
        h->version==SONY_CF_VERSION && h->header_bytes==sizeof(*h) &&
        h->epoch==epoch && !SONY_CF_COMPARE(h->run_id,run,16);
}
static inline int sony_cf_init(void *storage,size_t capacity,uint32_t epoch,const uint8_t *run) {
    if(!storage || ((uintptr_t)storage&7u) || capacity<SONY_CF_BYTES ||
        !sony_cf_range((uintptr_t)storage,capacity) || !epoch || !sony_cf_run_valid(run) ||
        sony_cf_alias(storage,capacity,run,16))return 0;
    SonyCompletedFrame h;SONY_CF_ZERO(&h,0,sizeof(h));
    h.magic=SONY_CF_MAGIC;h.version=SONY_CF_VERSION;h.header_bytes=sizeof(h);h.epoch=epoch;
    SONY_CF_COPY(h.run_id,run,16);h.header_hash=sony_cf_header_hash(&h);SONY_CF_COPY(storage,&h,sizeof(h));
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 1;
}
/* 1 committed, 0 deliberately skipped (black/hidden/clear/no native submit),
 * -1 invalid input, stale owner, alias or interrupted prior publication.
 */
static inline int sony_cf_capture(void *storage,size_t capacity,const void *pixels,size_t bytes,
    uint32_t width,uint32_t height,uint32_t stride,uint32_t format,uint32_t epoch,
    const uint8_t *run,uint64_t frame,uint64_t time_ns,uint32_t surface,
    uint32_t sequence,uint32_t intent,int visible) {
    if(!storage || ((uintptr_t)storage&7u) || capacity<SONY_CF_BYTES ||
       !pixels || bytes!=SONY_CF_PIXELS || width!=SONY_CF_WIDTH ||
       height!=SONY_CF_HEIGHT || stride!=SONY_CF_STRIDE || format!=SONY_CF_BGR888 ||
       sony_cf_alias(storage,capacity,pixels,bytes) ||
       sony_cf_alias(storage,capacity,run,16))return -1;
    SonyCompletedFrame old;SONY_CF_COPY(&old,storage,sizeof(old));
    if(!sony_cf_owner(&old,epoch,run) || (old.generation&1) || old.generation>=0xfffffffeu ||
       old.state>1 || old.header_hash!=sony_cf_header_hash(&old) ||
       (!old.state && old.generation))return -1;
    for(unsigned i=0;i<7;++i)if(old.reserved[i])return -1;
    if(!visible || !surface || !sequence || intent==7)return 0;
    if(!frame || !time_ns || (old.state && (frame<=old.frame || time_ns<old.time_ns)))return -1;
    const uint8_t *p=(const uint8_t *)pixels;
    if(!sony_cf_has_nonblack(p,bytes))return 0;
    uint32_t pixelHash=sony_cf_hash(p,bytes);
    SonyCompletedFrame h=old;
    h.generation=old.generation+2;h.state=1;
    h.width=width;h.height=height;h.stride=stride;h.pixel_bytes=(uint32_t)bytes;
    h.format=format;h.selection=SONY_CF_LAST_NONBLACK_VISIBLE;
    h.frame=frame;h.time_ns=time_ns;h.surface=surface;h.sequence=sequence;h.intent=intent;
    h.pixel_hash=pixelHash;h.header_hash=sony_cf_header_hash(&h);
    volatile SonyCompletedFrame *publication=(volatile SonyCompletedFrame *)storage;
    publication->generation=old.generation+1;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    SONY_CF_COPY((uint8_t *)storage+SONY_CF_PIXEL_OFFSET,pixels,bytes);
    /* Reject a producer violation rather than publish torn pixels. */
    if(sony_cf_pixels_differ((const uint8_t *)storage+SONY_CF_PIXEL_OFFSET,p,bytes))return -1;
    uint32_t committed=h.generation;
    h.generation=old.generation+1;
    SONY_CF_COPY(storage,&h,sizeof(h));
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    publication->generation=committed;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 1;
}
/* Consumer is called after XNU stops. It still rejects an interrupted publish
 * and checks the independent run, geometry, header and every pixel. */
static inline const uint8_t *sony_cf_read(const void *storage,size_t capacity,uint32_t epoch,
    const uint8_t *run,SonyCompletedFrame *metadata) {
    if(!storage || ((uintptr_t)storage&7u) || capacity<SONY_CF_BYTES ||
       !sony_cf_range((uintptr_t)storage,capacity) || sony_cf_alias(storage,capacity,run,16) ||
       (metadata && sony_cf_alias(storage,capacity,metadata,sizeof(*metadata))))return NULL;
    const volatile SonyCompletedFrame *publication=(const volatile SonyCompletedFrame *)storage;
    uint32_t generation=publication->generation;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    SonyCompletedFrame h;SONY_CF_COPY(&h,storage,sizeof(h));
    if(!sony_cf_owner(&h,epoch,run) || !generation || (generation&1) ||
       h.generation!=generation || h.state!=1 || h.width!=SONY_CF_WIDTH ||
       h.height!=SONY_CF_HEIGHT || h.stride!=SONY_CF_STRIDE ||
       h.pixel_bytes!=SONY_CF_PIXELS || h.format!=SONY_CF_BGR888 ||
       h.selection!=SONY_CF_LAST_NONBLACK_VISIBLE || !h.frame || !h.time_ns ||
       !h.surface || !h.sequence || h.intent==7 || h.header_hash!=sony_cf_header_hash(&h))return NULL;
    for(unsigned i=0;i<7;++i)if(h.reserved[i])return NULL;
    const uint8_t *pixels=(const uint8_t *)storage+SONY_CF_PIXEL_OFFSET;
    if(sony_cf_hash(pixels,SONY_CF_PIXELS)!=h.pixel_hash)return NULL;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if(publication->generation!=generation)return NULL;
    if(metadata)*metadata=h;
    return pixels;
}
