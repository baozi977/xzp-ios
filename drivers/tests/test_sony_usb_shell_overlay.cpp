#include "SonyUsbShellOverlay.h"
#include <array>
#include <assert.h>
#include <fstream>
#include <iterator>
#include <stdio.h>
#include <vector>
using namespace SonyUsbShellOverlay;
using Bytes=std::vector<uint8_t>;
static std::array<uint8_t,4096> primary{};
static bool failBase=false;
static int readBase(uint64_t offset,uint8_t *out,uint64_t bytes){if(failBase || offset || bytes!=4096)return -1;for(unsigned i=0;i<4096;++i)out[i]=primary[i];return 0;}
Bytes load(const char *p){std::ifstream f(p,std::ios::binary);assert(f);return Bytes(std::istreambuf_iterator<char>(f),{});}
void put64(uint8_t *p,uint64_t v){for(unsigned i=0;i<8;++i)p[i]=v>>(8*i);}
void put32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;++i)p[i]=v>>(8*i);}
int main(int argc,char **argv){
    assert(argc==4);const auto payload=load(argv[1]),raw=load(argv[3]);const auto count=littleEndian64(raw.data()+16),size=littleEndian64(raw.data()+8);
    assert(count==std::stoull(argv[2]) && raw.size()==24+4104*count);
    for(unsigned i=0;i<4096;++i)primary[i]=payload[i];
    std::vector<uint32_t> map(size/4096);Bytes pool((count+1)*4096);std::array<uint8_t,4098> scratch{};
    XZVolatileImage image;assert(image.init(map.size(),map.data(),map.size()*4,pool.data(),pool.size(),readBase));
    auto install=[&](const Bytes &b,size_t n){scratch.front()=0x41;scratch.back()=0x92;auto r=apply(image,readBase,scratch.data()+1,size,b.data(),n);assert(scratch.front()==0x41 && scratch.back()==0x92);return r;};
    unsigned checks=0;
    assert(image.init(map.size(),map.data(),map.size()*4,pool.data(),(count-1)*4096,readBase));
    assert(!install(payload,payload.size()) && !image.usedBlocks());++checks;
    assert(image.init(map.size(),map.data(),map.size()*4,pool.data(),pool.size(),readBase));
    assert(!install(payload,payload.size()-1) && !image.usedBlocks());++checks;
    auto corrupt=payload;corrupt.back()^=1;assert(!install(corrupt,corrupt.size()) && !image.usedBlocks());++checks;
    corrupt=payload;put32(corrupt.data()+4096+24,0);assert(!install(corrupt,corrupt.size()) && !image.usedBlocks());++checks;
    corrupt=payload;put32(corrupt.data()+4096+32+8,0xffffffff);assert(!install(corrupt,corrupt.size()) && !image.usedBlocks());++checks;
    corrupt=payload;put64(corrupt.data()+4096+16,8193);assert(!install(corrupt,corrupt.size()) && !image.usedBlocks());++checks;
    corrupt=payload;corrupt.push_back(0);assert(!install(corrupt,corrupt.size()) && !image.usedBlocks());++checks;
    corrupt=payload;const auto second=4096+32+16+le32(payload.data()+4096+32+8);put64(corrupt.data()+second,0);assert(!install(corrupt,corrupt.size()) && !image.usedBlocks());++checks;
    ++primary[0];assert(!install(payload,payload.size()) && !image.usedBlocks());--primary[0];++checks;
    failBase=true;assert(!install(payload,payload.size()) && !image.usedBlocks());failBase=false;++checks;
    assert(!apply(image,readBase,const_cast<uint8_t *>(payload.data()),size,payload.data(),payload.size()) && !image.usedBlocks());++checks;
    for(const Bytes &b:{Bytes{0,0,0},Bytes{0xff,255,255},Bytes{0,1,0},Bytes{0,0,0},Bytes{0xf0,0}}){assert(!decodePage(b.data(),b.size(),scratch.data()+1));++checks;}
    assert(install(payload,payload.size())==count);
    for(uint64_t i=0;i<count;++i){const auto *record=raw.data()+24+4104*i;assert(image.read(littleEndian64(record),1,scratch.data()+1)==XZVolatileImage::ok);
        for(unsigned j=0;j<4096;++j)assert(scratch[j+1]==record[8+j]);}
    ++checks;assert(!install(payload,payload.size()));++checks;
    // Deterministic malformed-page input exercises checked lengths and offsets.
    uint32_t state=0x835540;Bytes fuzz(4128);
    for(unsigned n=1;n<4128;n+=7){for(unsigned i=0;i<n;++i){state=state*1664525u+1013904223u;fuzz[i]=state>>24;}decodePage(fuzz.data(),n,scratch.data()+1);assert(scratch.front()==0x41 && scratch.back()==0x92);}
    printf("Compressed Sony overlay: %u failure/guard checks; %llu original pages compared byte-for-byte\n",checks,static_cast<unsigned long long>(count));
}
