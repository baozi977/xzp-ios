/* SPDX-License-Identifier: MIT
 * Lossless serialization of the entire retained Sony BGR888 panel raster.
 * Caller owns source, PNG row storage, compressor state and worst-case output.
 * Include after sdefl's declarations/implementation. No allocation or I/O here.
 *
 * ro146 isolated copy: uses SDEFL_LVL_MAX (8) while retaining PNG row filters
 * (0, 1, 2) required by frozen host verifier scripts/m3_return_frame.py:36.
 */
#pragma once
#define SONY_PNG_WIDTH 1080u
#define SONY_PNG_HEIGHT 1920u
#define SONY_PNG_STRIDE 3240u
#define SONY_PNG_PANEL_BYTES (SONY_PNG_HEIGHT*SONY_PNG_STRIDE)
#define SONY_PNG_RAW_BYTES (SONY_PNG_HEIGHT*(SONY_PNG_STRIDE+1u))
#define SONY_PNG_ZLIB_BOUND (SONY_PNG_RAW_BYTES+32u*((SONY_PNG_RAW_BYTES+262143u)/262144u)+64u)
#define SONY_PNG_OUTPUT_BOUND (SONY_PNG_ZLIB_BOUND+57u)

static unsigned SonyPngFnv(const unsigned char *p,unsigned n) {
    unsigned hash=2166136261u;
    for(unsigned i=0;i<n;++i)hash=(hash^p[i])*16777619u;
    return hash;
}
static int SonyPngRangesSeparate(const void *a,unsigned an,const void *b,unsigned bn) {
    unsigned long ap=(unsigned long)a,bp=(unsigned long)b;
    if(!a||!b||sizeof(void*)!=sizeof(unsigned long)||ap>~0UL-an||bp>~0UL-bn)return 0;
    return !(ap<bp+bn&&bp<ap+an);
}
static unsigned SonyPngAbsByte(unsigned v) {
    v&=255u;return v<128u?v:256u-v;
}
static int SonyPngPrepare(const unsigned char *panel,unsigned panelBytes,
                          unsigned char *raw,unsigned rawBytes,unsigned *sourceFnv) {
    if(panelBytes!=SONY_PNG_PANEL_BYTES||rawBytes<SONY_PNG_RAW_BYTES||!sourceFnv||
       !SonyPngRangesSeparate(panel,SONY_PNG_PANEL_BYTES,raw,SONY_PNG_RAW_BYTES))return 0;
    unsigned hash=2166136261u;
    for(unsigned y=0;y<SONY_PNG_HEIGHT;++y) {
        unsigned char *to=raw+y*(SONY_PNG_STRIDE+1u);*to++=0;
        const unsigned char *from=panel+y*SONY_PNG_STRIDE;
        for(unsigned x=0;x<SONY_PNG_WIDTH;++x) {
            unsigned char b=*from++,g=*from++,r=*from++;
            hash=(hash^b)*16777619u;hash=(hash^g)*16777619u;hash=(hash^r)*16777619u;
            *to++=r;*to++=g;*to++=b;
        }
    }
    /* Work from bottom to top so the previous row remains unfiltered. */
    for(unsigned yy=SONY_PNG_HEIGHT;yy>0;--yy) {
        unsigned y=yy-1u,none=0,sub=0,up=0;
        unsigned char *row=raw+y*(SONY_PNG_STRIDE+1u)+1u;
        const unsigned char *previous=y?row-(SONY_PNG_STRIDE+1u):0;
        for(unsigned x=0;x<SONY_PNG_STRIDE;++x) {
            none+=SonyPngAbsByte(row[x]);
            sub+=SonyPngAbsByte((unsigned)row[x]-(x>=3?row[x-3]:0));
            up+=SonyPngAbsByte((unsigned)row[x]-(previous?previous[x]:0));
        }
        unsigned type=0,best=none;
        if(sub<best){type=1;best=sub;}
        if(up<best)type=2;
        if(type)for(unsigned xx=SONY_PNG_STRIDE;xx>0;--xx) {
            unsigned x=xx-1u;
            row[x]=(unsigned char)(row[x]-(type==1?(x>=3?row[x-3]:0):(previous?previous[x]:0)));
        }
        row[-1]=(unsigned char)type;
    }
    *sourceFnv=hash;return 1;
}
static void SonyPngBe32(unsigned char *out,unsigned n) {
    out[0]=(unsigned char)(n>>24);out[1]=(unsigned char)(n>>16);
    out[2]=(unsigned char)(n>>8);out[3]=(unsigned char)n;
}
static unsigned SonyPngCrc(const unsigned char *p,unsigned n) {
    unsigned crc=~0u;
    for(unsigned i=0;i<n;++i) {
        crc^=p[i];
        for(unsigned j=0;j<8;++j)crc=(crc>>1)^((0u-(crc&1u))&0xedb88320u);
    }
    return ~crc;
}
static unsigned SonyPngBuild(const unsigned char *raw,unsigned rawBytes,
                             unsigned char *out,unsigned capacity,struct sdefl *state) {
    if(rawBytes!=SONY_PNG_RAW_BYTES||capacity<SONY_PNG_OUTPUT_BOUND||!state||
       !SonyPngRangesSeparate(raw,rawBytes,out,SONY_PNG_OUTPUT_BOUND))return 0;
    int count=zsdeflate(state,out+41,raw,(int)rawBytes,SDEFL_LVL_MAX);
    if(count<=0||(unsigned)count>SONY_PNG_ZLIB_BOUND)return 0;
    const unsigned char signature[8]={137,80,78,71,13,10,26,10};
    for(unsigned i=0;i<8;++i)out[i]=signature[i];
    SonyPngBe32(out+8,13);out[12]='I';out[13]='H';out[14]='D';out[15]='R';
    SonyPngBe32(out+16,SONY_PNG_WIDTH);SonyPngBe32(out+20,SONY_PNG_HEIGHT);
    out[24]=8;out[25]=2;out[26]=out[27]=out[28]=0;
    SonyPngBe32(out+29,SonyPngCrc(out+12,17));
    SonyPngBe32(out+33,(unsigned)count);out[37]='I';out[38]='D';out[39]='A';out[40]='T';
    SonyPngBe32(out+41+count,SonyPngCrc(out+37,(unsigned)count+4u));
    unsigned end=45u+(unsigned)count;
    SonyPngBe32(out+end,0);out[end+4]='I';out[end+5]='E';out[end+6]='N';out[end+7]='D';
    SonyPngBe32(out+end+8,SonyPngCrc(out+end+4,4));
    return 57u+(unsigned)count;
}

/* Exact base64/newline cost plus framing and subsequent restoration reserve. */
static inline int SonyPngFitsConsole(unsigned imageBytes,unsigned retainedBytes) {
    if(imageBytes>SONY_PNG_OUTPUT_BOUND||retainedBytes>0x40000u-12u)return 0;
    unsigned encoded=4u*((imageBytes+2u)/3u),lines=(encoded+127u)/128u;
    return encoded+lines+32768u+2048u<=0x40000u-12u-retainedBytes;
}
