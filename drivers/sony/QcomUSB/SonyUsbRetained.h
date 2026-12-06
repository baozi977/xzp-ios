/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <stdint.h>

namespace SonyUsbRetained {
struct Region { uint64_t address, length; };
constexpr Region Regions[] = {
    {0x0010f000, 0x1000}, {0x00105000, 0x1000},
    {0x00182000, 0x1000}, {0x0c012000, 0x2a8},
};
constexpr unsigned FirstRegion = 3;
constexpr unsigned RegionCount = sizeof(Regions) / sizeof(Regions[0]);
constexpr unsigned MemoryCount = FirstRegion + RegionCount;

struct LocalClock { uint32_t id, offset; };
// Reference and sleep clocks precede the master clock handshake.
constexpr LocalClock LocalClocks[] = {{117, 0x10}, {118, 0x0c}, {116, 8}};
constexpr unsigned LocalClockCount = sizeof(LocalClocks) / sizeof(LocalClocks[0]);

inline bool gateOn(uint32_t value) { return (value & 0x80000001u) == 1; }

// BCR can mask controller-local branches. The fabric and external PHY must
// remain accessible while BCR is asserted and throughout the device lease.
template<class Reader>
bool ready(Reader &io, bool resetExpected, bool phyRequired = true, bool localRequired = true)
{
    const uint32_t bcr = io.read(0, 0);
    if (bcr != (resetExpected ? 1u : 0u)) return false;
    if ((io.read(0, 4) & 0x80000001u) != 0x80000000u ||
        !gateOn(io.read(1, 0x18)) || !gateOn(io.read(2, 0x24)))
        return false;
    if (!resetExpected && localRequired)
        for (const auto &clock : LocalClocks)
            if (!gateOn(io.read(0, clock.offset))) return false;
    if (!phyRequired) return io.read(0, 0) == bcr;
    const uint32_t power = io.read(3, 0x210);
    const uint32_t pll = io.read(3, 0x1a0);
    return power != UINT32_MAX && !(power & 1) && pll != UINT32_MAX &&
        (pll & 1) && io.read(0, 0) == bcr;
}
}
