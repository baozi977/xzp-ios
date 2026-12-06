// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "RPMInterconnect.h"
#include <ClockControllerProtocol.h>
namespace QcomPower {
// Exchange implements Status(TargetedRequest&), using the native synchronous
// ClockControllerRequest route. It must preserve unknown mutation outcomes.
template<class Exchange> class ScmPasClockBackend {
    Exchange &exchange;
    Status request(ClockController::Operation op,uint32_t id,uint64_t &value,bool write) {
        if(!scmPasBusResource(id))return Unsupported;
        auto r=ClockController::targeted(ClockController::RPM,op,id,value,ScmPasBusConsumer,0);
        const auto input=value;const auto status=exchange(r);
        if(!ClockController::valid(r.request) || r.request.version!=2 ||
            r.controller!=ClockController::RPM || r.consumer!=ScmPasBusConsumer || r.flags ||
            r.request.operation!=op || r.request.id!=id || (write && r.request.value!=input))return Stale;
        if(status==OK)value=r.request.value;
        return status;
    }
public:
    explicit ScmPasClockBackend(Exchange &value):exchange(value){}
    Status limit(uint32_t id,bool clock,uint64_t &value) {
        return request(clock?ClockController::GetMaximumRate:ClockController::GetMaximumBandwidth,id,value,false);
    }
    Status get(uint32_t id,bool clock,uint64_t &value) {
        return request(clock?ClockController::GetRate:ClockController::GetBandwidth,id,value,false);
    }
    Status vote(uint32_t id,bool clock,uint64_t value,unsigned consumer) {
        if(consumer!=ScmPasBusConsumer)return Denied;
        return request(clock?ClockController::SetRate:ClockController::SetBandwidth,id,value,true);
    }
};
}
