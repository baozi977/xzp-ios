// SPDX-License-Identifier: MIT
#pragma once
#include "SonyUsbShellOverlayLegacy.h"
namespace SonyUsbShellOverlay {
constexpr size_t blockSize=SonyUsbShellOverlayLegacy::blockSize;
constexpr size_t recordSize=SonyUsbShellOverlayLegacy::recordSize;
constexpr size_t headerSize=SonyUsbShellOverlayLegacy::headerSize;
constexpr uint64_t maxBlocks=8192;
inline uint64_t littleEndian64(const uint8_t *p){return SonyUsbShellOverlayLegacy::littleEndian64(p);}
inline uint32_t le32(const uint8_t *p){return uint32_t(p[0])|uint32_t(p[1])<<8|uint32_t(p[2])<<16|uint32_t(p[3])<<24;}
inline uint32_t hash(const uint8_t *p,size_t n,uint32_t h=2166136261u){for(size_t i=0;i<n;++i)h=(h^p[i])*16777619u;return h;}
inline bool length(const uint8_t *src,size_t bytes,size_t &at,size_t &value) {
    uint8_t v=255;
    while(v==255){if(at==bytes)return false;v=src[at++];if(value>blockSize-v)return false;value+=v;}
    return true;
}
// Independent LZ4 blocks, with exactly one 4096-byte output page. No heap,
// speculative overread, shared dictionary or unbounded length arithmetic.
inline bool decodePage(const uint8_t *src,size_t bytes,uint8_t *out) {
    if(!src || !out || !bytes || bytes>4128)return false;
    size_t at=0,used=0,lastMatch=0;bool matched=false;
    while(at<bytes) {
        const uint8_t token=src[at++];size_t literals=token>>4;
        if(literals==15 && !length(src,bytes,at,literals))return false;
        if(literals>bytes-at || literals>blockSize-used)return false;
        for(size_t i=0;i<literals;++i)out[used++]=src[at++];
        if(at==bytes)return used==blockSize && literals>=5 && (!matched || lastMatch<=blockSize-12);
        if(bytes-at<2)return false;
        const size_t offset=size_t(src[at])|size_t(src[at+1])<<8;at+=2;
        if(!offset || offset>used)return false;
        size_t count=token&15;
        if(count==15 && !length(src,bytes,at,count))return false;
        if(count>blockSize-4 || count+4>blockSize-used)return false;
        count+=4;matched=true;lastMatch=used;
        for(size_t i=0;i<count;++i){out[used]=out[used-offset];++used;}
    }
    return false;
}
inline bool overlap(const void *a,size_t an,const void *b,size_t bn) {
    const auto x=reinterpret_cast<uintptr_t>(a),y=reinterpret_cast<uintptr_t>(b);
    if(x>UINTPTR_MAX-an || y>UINTPTR_MAX-bn)return true;
    return x<y+bn && y<x+an;
}
inline uint32_t apply(XZVolatileImage &image,XZVolatileImage::BaseRead readBase,
    uint8_t *scratch,uint64_t imageBytes,const uint8_t *payload,size_t bytes) {
    if(!payload || !scratch || !readBase || bytes<blockSize+24 || !imageBytes || imageBytes%blockSize ||
        image.usedBlocks() || overlap(payload,bytes,scratch,blockSize))return 0;
    const auto *header=payload+blockSize;
    constexpr char magic[]="APFSCWZ1";
    bool packed=true;for(unsigned i=0;i<8;++i)packed&=header[i]==uint8_t(magic[i]);
    if(!packed)return SonyUsbShellOverlayLegacy::apply(image,readBase,scratch,imageBytes,payload,bytes);
    constexpr size_t first=blockSize+32;
    if(bytes<first || littleEndian64(header+8)!=imageBytes || le32(header+28)!=32)return 0;
    const auto count=littleEndian64(header+16);
    if(!count || count>maxBlocks || count>image.capacityBlocks())return 0;
    if(readBase(0,scratch,blockSize))return 0;
    for(size_t i=0;i<blockSize;++i)if(scratch[i]!=payload[i])return 0;
    // Complete decode/checksum/table validation before the first COW write.
    uint32_t legacy=hash(reinterpret_cast<const uint8_t *>("APFSCOW1"),8);
    legacy=hash(header+8,16,legacy);
    size_t at=first;uint64_t previous=0;
    for(uint64_t i=0;i<count;++i) {
        if(bytes-at<16)return 0;
        const auto block=littleEndian64(payload+at);const auto n=le32(payload+at+8),checksum=le32(payload+at+12);
        if(block>=imageBytes/blockSize || (i?block<=previous:block!=0) || !n || n>4128 || n>bytes-at-16)return 0;
        if(!decodePage(payload+at+16,n,scratch) || hash(scratch,blockSize)!=checksum)return 0;
        legacy=hash(payload+at,8,legacy);legacy=hash(scratch,blockSize,legacy);
        previous=block;at+=16+n;
    }
    if(at!=bytes || legacy!=le32(header+24))return 0;
    at=first;
    for(uint64_t i=0;i<count;++i) {
        const auto n=le32(payload+at+8);
        if(!decodePage(payload+at+16,n,scratch) || hash(scratch,blockSize)!=le32(payload+at+12) ||
            image.write(littleEndian64(payload+at),1,scratch)!=XZVolatileImage::ok)return 0;
        at+=16+n;
    }
    return image.usedBlocks();
}
}
