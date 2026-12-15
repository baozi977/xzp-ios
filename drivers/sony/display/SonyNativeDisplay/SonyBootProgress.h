/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <stdint.h>

namespace SonyBoot {
// Kernel console owns the reserved BGRA boot surface until the first native
// framebuffer transaction. A later wake must never re-acquire that surface.
class ProgressRelay {
    bool enabled=false, retired=false, sampled=false;
    uint64_t last=0;
public:
    void initialize(bool requested) { enabled=requested;retired=false;sampled=false;last=0; }
    void retire() { retired=true; }
    bool active() const { return enabled && !retired; }
    bool due(uint64_t now, bool ready, bool visible, bool fault, bool nativeOwner) {
        if(fault || nativeOwner) retire();
        // Native startup first powers the framebuffer off, then on before
        // user surfaces arrive. Respect off without losing boot ownership.
        if(!active() || !ready || !visible) return false;
        if(sampled && (now<last || now-last<250000000ULL)) return false;
        sampled=true;last=now;return true;
    }
};
}
