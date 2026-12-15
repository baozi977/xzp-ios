// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "RMI4.h"

namespace SonyTouchMetrics {
enum class Source : unsigned { IRQ, Watchdog, ErrorRelease, PowerRelease, StopRelease, Diagnostic, Count };
inline bool physical(Source source) { return source==Source::IRQ || source==Source::Watchdog; }
struct Distribution {
    uint64_t count=0,total_ns=0,maximum_ns=0,buckets[9]{};
    void add(uint64_t ns) {
        static const uint64_t limits[]={1000000,4000000,8000000,16000000,32000000,64000000,128000000,512000000};
        unsigned bucket=0;
        while(bucket<8 && ns>limits[bucket])++bucket;
        ++count;++buckets[bucket];
        total_ns=~uint64_t(0)-total_ns<ns ? ~uint64_t(0) : total_ns+ns;
        if(ns>maximum_ns)maximum_ns=ns;
    }
};
struct Contact {
    bool active=false,moved=false;
    uint16_t x=0,y=0;
    uint64_t down_ns=0,last_move_ns=0;
};
struct Session {
    Contact contacts[RMI4::MaxContacts]{};
    Distribution first_move,move_gap,move_to_up,tap_duration;
    uint64_t reports[unsigned(Source::Count)]{},downs=0,moves=0,physical_ups=0;
    uint64_t forced_ups[unsigned(Source::Count)]{},invalid=0,diagnostic_reports=0;
    uint64_t last_ns=0;
    bool clock_started=false;
    // Observe only after native HID accepted a report. Diagnostic reports never
    // mutate physical contacts or make a physical gesture count.
    unsigned observe(const RMI4::Frame &frame,Source source,uint64_t ns) {
        const unsigned origin=unsigned(source);
        if(origin>=unsigned(Source::Count)){++invalid;return 0;}
        if(source==Source::Diagnostic){++diagnostic_reports;return 0;}
        if(clock_started && ns<last_ns){++invalid;return 0;}
        if(!physical(source)) {
            for(const auto &contact:frame.contacts)
                if(contact.active){++invalid;return 0;}
        }
        clock_started=true;last_ns=ns;++reports[origin];
        unsigned changes=0;
        for(unsigned i=0;i<RMI4::MaxContacts;++i) {
            auto &state=contacts[i];const auto &input=frame.contacts[i];
            if(!state.active && input.active) {
                state.active=true;state.moved=false;state.x=input.x;state.y=input.y;
                state.down_ns=state.last_move_ns=ns;++downs;++changes;
            } else if(state.active && input.active) {
                if(state.x!=input.x || state.y!=input.y) {
                    if(state.moved)move_gap.add(ns-state.last_move_ns);
                    else {first_move.add(ns-state.down_ns);state.moved=true;}
                    state.last_move_ns=ns;state.x=input.x;state.y=input.y;++moves;++changes;
                }
            } else if(state.active) {
                if(physical(source)) {
                    ++physical_ups;
                    if(state.moved)move_to_up.add(ns-state.last_move_ns);
                    else tap_duration.add(ns-state.down_ns);
                } else ++forced_ups[origin];
                state=Contact{};++changes;
            }
        }
        return changes;
    }
    unsigned active() const {
        unsigned count=0;for(const auto &contact:contacts)count+=contact.active;return count;
    }
};
}
