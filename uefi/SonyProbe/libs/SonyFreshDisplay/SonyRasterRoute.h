// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>

// Full-width identity framebuffer with one half-width fetch on each VIG.
// The caller separately establishes exclusive software ownership.
// On MSM8998 MDSS (0x30000001), CTL_FLUSH bits [30:29] (0x60000000) on CTL0/CTL1
// are retained timing/intf status bits observed on hardware after PP_DONE completes
// (observedRaster: ctl=0 top=20020 flush=60000000, ctl=1 top=20030 flush=60000000).
// Pending SSPP/LM flush request bits in [28:0] (VIG0=bit0, VIG1=bit1, LM0=bit6, LM1=bit7,
// CTL=bit17) must be 0 when idle.
template<class IO> bool sonyDualRasterRoute(IO &io) {
    if (io.read(0) != 0x30000001) return false;
    constexpr uint32_t sources[] = {0x5000,0x7000};
    for (unsigned i = 0; i < 2; ++i) {
        const auto pipe = sources[i];
        const uint32_t half = (1920u << 16) | 540u;
        if (io.read(pipe) != half || io.read(pipe + 0xc) != half ||
            io.read(pipe + 8) != i * 540 || io.read(pipe + 0x14) != 0x9d400000 ||
            (io.read(pipe + 0x24) & 0xffffu) != 3240 || io.read(pipe + 0x30) != 0x2243f)
            return false;
    }
    // A selected route must contain only its respective VIG in its mixer.
    constexpr unsigned mixers[] = {0,1,2,5};
    for (unsigned ctl = 0; ctl < 5; ++ctl) {
        const uint32_t base = 0x2000 + ctl * 0x200;
        for (auto lm : mixers) {
            const auto layer = io.read(base + (lm == 5 ? 0x24 : 4 * lm)) & ~(1u << 24);
            const bool selected = ctl < 2 && ctl == lm;
            const unsigned mask = selected ? 7u << (3 * ctl) : 0;
            if ((layer & ~mask) || (selected && !(layer & mask)) ||
                io.read(base + 0x40 + 4 * lm) || io.read(base + 0x70 + 4 * lm))
                return false;
        }
        const uint32_t flush = io.read(base + 0x18);
        if (ctl < 2) {
            if ((flush & ~0x60000000u) != 0) return false;
        } else {
            if (flush != 0) return false;
        }
    }
    constexpr unsigned otherPipes[] = {0x9000,0xb000,0x25000,0x27000,0x29000,0x2b000};
    for (auto pipe : otherPipes) if (io.read(pipe)) return false;
    return true;
}
