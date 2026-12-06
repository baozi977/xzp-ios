// SPDX-License-Identifier: MIT
// Operates on native normalized IOFixed coordinates, after report parsing.
#pragma once
namespace SonyTouchEdge {
constexpr unsigned Contacts=10;
constexpr unsigned FromEdgeTip=0x800;
// Three millimetres on the active 1080x1920 canvas at its published 401 ppi.
// A physical threshold stays independent of UIKit's points/scale.
constexpr int Pixels=(401*30+253)/254;
constexpr int EdgeX=(Pixels*65536+1078)/1079;
constexpr int EdgeY=(Pixels*65536+1918)/1919;
struct Contact { bool down=false, edge=false; };
class Session {
    Contact contacts[Contacts]{};
public:
    unsigned starts=0, edgeStarts=0, invalid=0;
    unsigned apply(unsigned id, bool touching, int x, int y, unsigned mask) {
        if (id>=Contacts || x<0 || y<0 || x>65536 || y>65536) {
            ++invalid; return mask;
        }
        auto &c=contacts[id];
        if (touching && !c.down) {
            // If installed during an existing contact, a position-only event
            // cannot establish where that contact originally began.
            c.edge=(mask&2) && (x<=EdgeX || x>=65536-EdgeX || y<=EdgeY || y>=65536-EdgeY);
            ++starts; if(c.edge)++edgeStarts;
        }
        // The up/cancel event keeps the origin. A reused ID starts afresh.
        const bool edge=c.edge;
        c.down=touching;
        if(!touching)c.edge=false;
        return mask | (edge ? FromEdgeTip : 0);
    }
    void reset() { for(auto &c:contacts)c={}; }
};
}
