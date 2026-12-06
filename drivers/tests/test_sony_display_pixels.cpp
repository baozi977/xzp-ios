/* Verify packed conversion including Sony's physical row size and IOSurface padding. */
#include "SonyPixels.h"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <vector>

static void check(unsigned width, unsigned height, unsigned inStride, unsigned outStride) {
    const size_t inBytes=(height-1)*inStride+width*4;
    const size_t outBytes=(height-1)*outStride+width*3;
    std::vector<uint8_t> in(inBytes+2), out(outBytes+2,0xa5), expected=out;
    for (size_t i=0;i<inBytes;++i) in[1+i]=uint8_t(i^(i>>4)^(i>>12));
    for (unsigned y=0;y<height;++y)
        for (unsigned x=0;x<width;++x)
            std::copy_n(in.begin()+1+y*inStride+4*x,3,expected.begin()+1+y*outStride+3*x);
    assert(SonyConvertBgr(out.data()+1,outBytes,outStride,in.data()+1,inBytes,inStride,width,height)==0);
    assert(out==expected);
    assert(SonyConvertBgr(out.data()+1,outBytes-1,outStride,in.data()+1,inBytes,inStride,width,height)==-1);
    assert(out==expected);
}

int main() {
    for (unsigned width=1;width<=132;++width)
        check(width,5,width*4+1,width*3+7);
    check(1080,1920,4352,3240);
    check(1080,1920,4320,3240);
}
