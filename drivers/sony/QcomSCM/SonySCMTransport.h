// SPDX-License-Identifier: GPL-2.0-only
// Sony LOS20 scm.c, 3c398ab488c7f80082e36c26725eb69814e57872.
#pragma once
#include "SCMPAS.h"

namespace QcomSecure {
// The Sony downstream monitor resumes returned x0..x6, whereas the upstream
// SMCCC A6 convention reconstructs the original arguments. Keep the two ABIs
// separate; selecting Sony never changes the generic Transport implementation.
template<class Backend> class SonyTransport {
    Backend &io;
    bool f64=true, fReady=false;
    Reply invoke(uint32_t service,uint32_t command,uint32_t info,
        uint64_t a=0,uint64_t b=0,uint64_t c=0,bool atomic=false) {
        const Registers initial{{sip(service,command)|(f64?0x40000000u:0u)|
            (atomic?0x80000000u:0u),info,a,b,c,0,0,0}};
        for(unsigned busy=0;busy<=67;++busy) {
            Registers r=initial;
            for(unsigned interrupted=0;;++interrupted) {
                io.smc(r);
                if(!f64)for(auto &v:r.x)v&=UINT32_MAX;
                if(int32_t(r.x[0])!=1)break;
                if(interrupted==31)return {Status::Ambiguous,0,1};
                // __scm_call_armv8_{32,64} declares x7 clobbered, not a
                // continuation argument. All returned x0..x6 stay intact.
                r.x[7]=0;
            }
            const auto monitor=int32_t(r.x[0]);
            switch(monitor) {
            case 0:return {Status::OK,r.x[1],monitor};
            case -2:case -3:return {Status::Invalid,0,monitor};
            case -4:return {Status::Unsupported,0,monitor};
            case -5:return {Status::NoMemory,0,monitor};
            case -12:
                if(busy==67)return {Status::Busy,0,monitor};
                io.sleep(30);break; // Completed BUSY retries original args.
            default:return {Status::Ambiguous,0,monitor};
            }
        }
        return {};
    }
public:
    explicit SonyTransport(Backend &backend):io(backend){}
    Status probe() {
        if(fReady)return Status::OK;
        for(unsigned candidate=0;candidate<2;++candidate) {
            f64=candidate==0;
            // Sony is_scm_armv8 passes the atomic query ID in x2 even
            // for the SMC64 candidate: x0=c2000601, x2=82000601.
            const auto r=invoke(6,1,1,sip(6,1)|0x80000000u,0,0,true);
            if(r.status==Status::OK && r.value==1){fReady=true;return Status::OK;}
            if(r.status!=Status::OK && r.status!=Status::Unsupported &&
                r.status!=Status::Invalid && !(r.status==Status::Ambiguous && r.monitor==-1))
                return r.status;
        }
        return Status::Unsupported;
    }
    bool is64()const{return f64;}
    Reply available(uint32_t service,uint32_t command) {
        return fReady?invoke(6,1,1,sip(service,command)):Reply{};
    }
    Reply supported(){return fReady?invoke(2,7,1,13):Reply{};}
    Reply pas(uint32_t command,uint64_t address=0,uint64_t bytes=0) {
        if(!fReady)return {};
        if(!f64 && (address>UINT32_MAX || bytes>UINT32_MAX))return {Status::Invalid,0};
        if(command==1)return invoke(2,1,0x82,13,address);
        if(command==2)return invoke(2,2,3,13,address,bytes);
        if(command==5 || command==6)return invoke(2,command,1,13);
        return {Status::Invalid,0};
    }
    Reply resume(){return fReady?invoke(1,10,2,0,13):Reply{};}
};
} // namespace QcomSecure
