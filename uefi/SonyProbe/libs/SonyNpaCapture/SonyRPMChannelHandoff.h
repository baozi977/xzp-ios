// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "RPMTransport.h"
namespace QcomPower {
// Version 4 transfers only an established and drained transport. The native
// service retains its voltage-only capabilities until a separate, complete
// resource policy is supplied. It does not claim EFIExited or GPU ownership.
constexpr const char *SonyChannelHandoffProperty="sony,rpm-channel-handoff";
constexpr uint32_t SonyChannelHandoffVersion=4;
inline bool sonyChannelOnlyContract(uint32_t version,bool legacyChannel,bool cold,
    bool domains,bool interconnect,const void *data,unsigned bytes) {
    if(version!=SonyChannelHandoffVersion || legacyChannel || cold || domains || interconnect ||
       !data || bytes!=sizeof(RPMTransportHandoff))return false;
    const auto &h=*static_cast<const RPMTransportHandoff *>(data);
    return h.valid();
}
// Fence is implemented by the boot owner and must verify exclusive producer
// ownership for this epoch. Cache state and empty FIFOs never replace it.
template<class Fence> class SonyBootChannel {
    RPMTransport channel;Fence &fence;uint64_t epoch=0;
    enum Phase {Empty,Connected,Published,Faulted};Phase phase=Empty;
public:
    explicit SonyBootChannel(Fence &f):fence(f){}
    Status begin(IO access,uint64_t bootEpoch,uint32_t nextMessageID) {
        if(phase!=Empty || !bootEpoch || !nextMessageID)return Invalid;
        epoch=bootEpoch;
        if(!fence.stopped(epoch)){phase=Faulted;return Denied;}
        auto status=channel.initialize(access,0x7000,nextMessageID);
        if(status==OK)status=channel.connect();
        if(status!=OK || !fence.stopped(epoch)){phase=Faulted;return status==OK?Stale:status;}
        phase=Connected;return OK;
    }
    template<class Action> Status prepare(Action action) {
        if(phase!=Connected)return NotReady;
        if(!fence.stopped(epoch)){phase=Faulted;return Stale;}
        const auto status=action(channel);
        if(status!=OK || !fence.stopped(epoch)){phase=Faulted;return status==OK?Stale:status;}
        return OK;
    }
    Status publish(RPMTransportHandoff &out) {
        out={};if(phase!=Connected)return NotReady;
        if(!fence.stopped(epoch)){phase=Faulted;return Stale;}
        auto status=channel.handoff(out);
        if(status!=OK || !fence.stopped(epoch)){out={};phase=Faulted;return status==OK?Stale:status;}
        phase=Published;return OK;
    }
};
}
