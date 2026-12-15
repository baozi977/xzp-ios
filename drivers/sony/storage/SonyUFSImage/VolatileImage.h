// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

// Serialized by the caller; the immutable base exposes only reads.
class XZVolatileImage {
public:
    enum Result { ok=0, invalid=1, full=2, baseReadFailed=3 };
    using BaseRead = int (*)(uint64_t,uint8_t *,uint64_t);
    using BlockAddress = uint8_t *(*)(void *,uint32_t);
    static constexpr uint64_t blockBytes=4096,maxBlocks=16;
private:
    uint32_t *map_=nullptr;
    uint8_t *pool_=nullptr;
    void *context_=nullptr;
    BlockAddress address_=nullptr;
    uint64_t blocks_=0;
    uint32_t slots_=0,used_=0;
    BaseRead read_=nullptr;
    bool valid(uint64_t block,uint64_t count)const {
        return map_&&count&&count<=maxBlocks&&block<blocks_&&count<=blocks_-block;
    }
    uint8_t *slot(uint32_t index)const {
        return address_?address_(context_,index):pool_+(uint64_t)index*blockBytes;
    }
    bool configure(uint64_t blocks,uint32_t *map,uint64_t mapBytes,uint8_t *pool,
                   uint64_t poolBytes,BaseRead read,BlockAddress address,void *context){
        map_=nullptr;pool_=nullptr;context_=nullptr;address_=nullptr;blocks_=0;slots_=used_=0;read_=nullptr;
        if(!blocks||blocks>UINT32_MAX||!map||!read||mapBytes!=blocks*sizeof(uint32_t)
           ||(!pool&&!address)||(address&&!context)||!poolBytes||poolBytes%blockBytes||poolBytes/blockBytes>UINT32_MAX)return false;
        if(address)for(uint32_t i=0;i<poolBytes/blockBytes;i++)if(!address(context,i))return false;
        for(uint64_t i=0;i<blocks;i++)map[i]=0;
        map_=map;pool_=pool;address_=address;context_=context;blocks_=blocks;slots_=(uint32_t)(poolBytes/blockBytes);read_=read;
        return true;
    }
public:
    bool init(uint64_t blocks,uint32_t *map,uint64_t mapBytes,uint8_t *pool,uint64_t poolBytes,BaseRead read){
        return configure(blocks,map,mapBytes,pool,poolBytes,read,nullptr,nullptr);
    }
    // The provider must keep every validated slot address stable for this instance.
    bool initWithBlocks(uint64_t blocks,uint32_t *map,uint64_t mapBytes,uint64_t poolBytes,BaseRead read,BlockAddress address,void *context){
        return configure(blocks,map,mapBytes,nullptr,poolBytes,read,address,context);
    }
    Result read(uint64_t block,uint64_t count,uint8_t *out)const {
        if(!valid(block,count)||!out)return invalid;
        uint64_t i=0;
        while(i<count){
            uint32_t index=map_[block+i];
            if(index){
                if(index>slots_)return invalid;
                const uint8_t *p=slot(index-1);
                for(uint64_t j=0;j<blockBytes;j++)out[i*blockBytes+j]=p[j];
                i++;
            }else{
                uint64_t end=i+1;while(end<count&&!map_[block+end])end++;
                if(read_((block+i)*blockBytes,out+i*blockBytes,(end-i)*blockBytes))return baseReadFailed;
                i=end;
            }
        }
        return ok;
    }
    Result write(uint64_t block,uint64_t count,const uint8_t *in){
        if(!valid(block,count)||!in)return invalid;
        uint32_t needed=0;
        for(uint64_t i=0;i<count;i++){if(map_[block+i]>slots_)return invalid;if(!map_[block+i])needed++;}
        if(needed>slots_-used_)return full;
        for(uint64_t i=0;i<count;i++){
            uint32_t index=map_[block+i];if(!index)index=++used_;
            uint8_t *p=slot(index-1);
            for(uint64_t j=0;j<blockBytes;j++)p[j]=in[i*blockBytes+j];
            map_[block+i]=index;
        }
        return ok;
    }
    uint32_t usedBlocks()const{return used_;}
    uint32_t capacityBlocks()const{return slots_;}
};
