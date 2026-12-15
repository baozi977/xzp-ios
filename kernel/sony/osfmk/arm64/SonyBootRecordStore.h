/* SPDX-License-Identifier: MIT
 * Actual RAM record store, shared by the kernel backend and its model tests.
 * The caller holds the platform serialization guard across each operation.
 */
#pragma once
#include "SonyBootRecordAPI.h"
#include <string.h>
#include <stdbool.h>
struct SonyBootRecordStore { struct SonyBootRecordSnapshot value; bool ready; };
static inline void SonyBootRecordStoreInit(struct SonyBootRecordStore *s)
{
    memset(s,0,sizeof(*s));s->value.version=SonyBootRecordVersion;s->value.size=sizeof(s->value);s->ready=true;
}
static inline int SonyBootRecordStoreCopy(const struct SonyBootRecordStore *s,struct SonyBootRecordSnapshot *out)
{
    if(!out)return SonyBootRecordBadArgument;
    if(!s || !s->ready)return SonyBootRecordNotReady;
    memcpy(out,&s->value,sizeof(*out));return SonyBootRecordOK;
}
static inline int SonyBootRecordStoreCommit(struct SonyBootRecordStore *s,const struct SonyBootRecordInput *in,uint64_t time_ns,struct SonyBootRecordSnapshot *out)
{
    if(!in || !out || in->version!=SonyBootRecordVersion || in->size!=sizeof(*in) || in->reserved)return SonyBootRecordBadArgument;
    if(!s || !s->ready)return SonyBootRecordNotReady;
    if(s->value.sequence==UINT64_MAX)return SonyBootRecordIOError;
    if(in->kind==SonyBootRecordStage) {
        if(in->app_name || in->app_bytes)return SonyBootRecordBadArgument;
    } else if(in->kind==SonyBootRecordAppName) {
        if(in->stage || !in->app_name || !in->app_bytes || in->app_bytes>SonyBootRecordAppCapacity ||
           in->app_name[in->app_bytes-1]!=0)return SonyBootRecordBadArgument;
        for(uint32_t i=0;i+1<in->app_bytes;i++)if(in->app_name[i]==0)return SonyBootRecordBadArgument;
    } else return SonyBootRecordBadArgument;
    if(in->kind==SonyBootRecordStage) {
        s->value.stage=in->stage;s->value.valid_flags|=SonyBootRecordHasStage;
    } else {
        memset(s->value.app_name,0,sizeof(s->value.app_name));
        memcpy(s->value.app_name,in->app_name,in->app_bytes);s->value.app_bytes=in->app_bytes;
        s->value.valid_flags|=SonyBootRecordHasAppName;
    }
    s->value.last_kind=in->kind;s->value.time_ns=time_ns;++s->value.sequence;
    return SonyBootRecordStoreCopy(s,out);
}
