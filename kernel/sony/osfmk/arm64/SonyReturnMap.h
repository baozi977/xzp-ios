/* SPDX-License-Identifier: MIT
 * Sony loader return-slot word2: zero is legacy; ctxPA|1 is context ABI v1.
 * V1 reserves <=512 context bytes and <=4096 trampoline bytes in the private
 * firmware arena. Compute every leaf before changing any page-table entry.
 */
#pragma once
typedef struct {unsigned count;unsigned long long blocks[4];} SONY_RETURN_PLAN;
static inline int sony_return_add(SONY_RETURN_PLAN *p,unsigned long long a){
    a&=~0x1fffffULL;
    for(unsigned i=0;i<p->count;++i)if(p->blocks[i]==a)return 1;
    if(p->count==4)return 0;
    p->blocks[p->count++]=a;return 1;
}
static inline int sony_return_range(unsigned long long p,unsigned long long n){
    return p>=0xa0200000ULL&&p<0xa4000000ULL&&n<=0xa4000000ULL-p;
}
static inline int sony_return_plan(unsigned long long stub,unsigned long long context_word,SONY_RETURN_PLAN *out){
    if(!out||!stub||(stub&3)||stub>>39)return 0;
    SONY_RETURN_PLAN p={0};
    if(!context_word){sony_return_add(&p,stub);*out=p;return 1;}
    if((context_word&7)!=1)return 0;
    unsigned long long context=context_word&~7ULL;
    if(!sony_return_range(stub,4096)||!sony_return_range(context,512)||
       (stub>>30)!=(context>>30))return 0;
    if(!sony_return_add(&p,stub)||!sony_return_add(&p,stub+4095)||
       !sony_return_add(&p,context)||!sony_return_add(&p,context+511))return 0;
    *out=p;return 1;
}
