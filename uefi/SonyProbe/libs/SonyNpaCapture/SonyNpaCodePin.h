// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>
#include <stddef.h>
namespace SonyFirmware {
struct Range {uint64_t first,bytes;};
inline uint32_t word(const void *p) {const auto *b=static_cast<const uint8_t *>(p);return uint32_t(b[0])|uint32_t(b[1])<<8|uint32_t(b[2])<<16|uint32_t(b[3])<<24;}
inline uint64_t pair(const void *p) {return word(p)|uint64_t(word(static_cast<const uint8_t *>(p)+4))<<32;}
inline bool equal(const void *a,const void *b,unsigned n) {const auto *x=static_cast<const uint8_t *>(a),*y=static_cast<const uint8_t *>(b);for(unsigned i=0;i<n;++i)if(x[i]!=y[i])return false;return true;}
template<class Memory> class CodePin {
    const uint8_t *pin=nullptr,*relocations=nullptr,*code=nullptr,*protocol=nullptr;
    uint32_t imageBytes=0,codeRVA=0,codeBytes=0,protocolRVA=0,protocolBytes=0,count=0;
    bool range(uint32_t rva,uint32_t bytes) const {
        return bytes && rva<=imageBytes && bytes<=imageBytes-rva;
    }
    bool segment(const uint8_t *actual,const uint8_t *reference,uint32_t rva,uint32_t bytes,uint64_t base) const {
        unsigned copied=0;
        for (unsigned i=0;i<count;++i) {
            const auto location=word(relocations+4*i);
            if (location<rva || location-rva>=bytes) continue;
            const auto offset=location-rva;
            if (offset<copied || bytes-offset<8 || !equal(actual+copied,reference+copied,offset-copied)) return false;
            const auto value=pair(reference+offset);
            if (value>imageBytes || base>UINT64_MAX-value || pair(actual+offset)!=base+value) return false;
            copied=offset+8;
        }
        return equal(actual+copied,reference+copied,bytes-copied);
    }
public:
    bool prepare(const void *data,unsigned bytes) {
        pin=nullptr;if (!data || bytes<40 || bytes>0x100000) return false;
        const auto *p=static_cast<const uint8_t *>(data);
        if (word(p)!=0x31495046 || word(p+4)!=1 || word(p+36)) return false;
        imageBytes=word(p+8);codeRVA=word(p+12);codeBytes=word(p+16);
        protocolRVA=word(p+20);protocolBytes=word(p+24);count=word(p+28);
        if (word(p+32) || !imageBytes || imageBytes>0x100000 || !range(codeRVA,codeBytes) ||
            !range(protocolRVA,protocolBytes) || protocolRVA<codeRVA+codeBytes || count>4096 ||
            uint64_t(40)+4*count+codeBytes+protocolBytes!=bytes) return false;
        relocations=p+40;code=relocations+4*count;protocol=code+codeBytes;
        uint32_t previous=0;
        for (unsigned i=0;i<count;++i) {
            const auto rva=word(relocations+4*i);
            if ((rva&7) || (i && rva<previous+8) ||
                !((rva>=codeRVA && rva-codeRVA<=codeBytes && 8<=codeBytes-(rva-codeRVA)) ||
                  (rva>=protocolRVA && rva-protocolRVA<=protocolBytes && 8<=protocolBytes-(rva-protocolRVA)))) return false;
            previous=rva;
        }
        pin=p;return true;
    }
    uint32_t interfaceRVA() const { return protocolRVA; }
    uint32_t interfaceBytes() const { return protocolBytes; }
    uint32_t textRVA() const { return codeRVA; }
    uint32_t textBytes() const { return codeBytes; }
    uint32_t size() const { return imageBytes; }
    bool matches(const void *base,uint64_t bytes,const Memory &memory) const {
        if (!pin || bytes!=imageBytes || !memory.contains(base,bytes)) return false;
        const auto *p=static_cast<const uint8_t *>(base);const auto address=reinterpret_cast<uintptr_t>(base);
        return segment(p+codeRVA,code,codeRVA,codeBytes,address) &&
            segment(p+protocolRVA,protocol,protocolRVA,protocolBytes,address);
    }
};
}
