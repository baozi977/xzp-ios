/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include "SonyBootLogoPixels.h"
static inline int SonyRenderBootLogo(unsigned char *buffer,unsigned long long bytes,
    unsigned width,unsigned height,unsigned rowBytes) {
    if(!buffer || width<SonyLogoWidth || height<SonyLogoHeight || width>16384 || height>16384 ||
       rowBytes<(unsigned long long)width*4 || bytes<(unsigned long long)rowBytes*height)return 0;
    unsigned total=0;
    for(unsigned i=0;i<sizeof(SonyLogoRuns)/sizeof(SonyLogoRuns[0]);++i) {
        if(!SonyLogoRuns[i].count || SonyLogoRuns[i].count>600*600-total)return 0;
        total+=SonyLogoRuns[i].count;
    }
    if(total!=600*600)return 0;
    for(unsigned long long i=0;i<(unsigned long long)rowBytes*height;++i)buffer[i]=0;
    unsigned at=0,x0=(width-SonyLogoWidth)/2,y0=(height-SonyLogoHeight)/2;
    for(unsigned i=0;i<sizeof(SonyLogoRuns)/sizeof(SonyLogoRuns[0]);++i) {
        for(unsigned n=0;n<SonyLogoRuns[i].count;++n,++at) {
            unsigned x=x0+at%SonyLogoWidth,y=y0+at/SonyLogoWidth;
            unsigned char *pixel=buffer+(unsigned long long)y*rowBytes+x*4;
            pixel[0]=pixel[1]=pixel[2]=SonyLogoRuns[i].value;pixel[3]=255;
        }
    }
    return 1;
}
