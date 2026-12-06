/* SPDX-License-Identifier: BSD-2-Clause */
#include "SonyUsbDmaIsolation.h"

#include <array>
#include <cassert>
#include <cstdio>

struct Bus {
    std::array<uint32_t, 1024> registers{};
    bool fabric = true, reset = true;
    unsigned reads = 0;
    unsigned changeAfter = 0;

    Bus()
    {
        registers[0] = SonyUsbDma::FaultUnmapped;
        registers[0x20 / 4] = SonyUsbDma::ID0;
        registers[0x24 / 4] = SonyUsbDma::ID1;
        registers[0x28 / 4] = SonyUsbDma::ID2;
        for (unsigned n = 0; n < SonyUsbDma::StreamSlots; ++n)
            registers[0xc00 / 4 + n] = SonyUsbDma::FaultSlot;
    }

    bool fabricReady() const { return fabric; }
    bool dwc3Reset() const { return reset; }
    uint32_t read(unsigned offset)
    {
        assert(fabric && offset < 4096 && !(offset & 3));
        if (++reads == changeAfter)
            registers[0x800 / 4] = 0x80001400;
        return registers[offset / 4];
    }
};

int main()
{
    {
        Bus bus;
        SonyUsbDma::Trial trial(bus);
        assert(!trial.check());
        assert(trial.begin());
        bus.reset = false;
        assert(trial.check() && !trial.stop());
        bus.reset = true;
        assert(trial.stop() && !trial.check() && trial.begin());
    }
    {
        Bus bus;
        SonyUsbDma::Trial trial(bus);
        bus.reset = false;
        assert(!trial.begin() && !bus.reads);
        bus.reset = true;
        bus.fabric = false;
        assert(!trial.begin() && !bus.reads);
    }
    const unsigned altered[] = {0, 0x20, 0x24, 0x28, 0x48, 0x800, 0x83c, 0xc00, 0xc3c};
    for (unsigned offset : altered) {
        Bus bus;
        bus.registers[offset / 4] ^= 1;
        SonyUsbDma::Trial trial(bus);
        assert(!trial.begin() && trial.faulted() && !trial.begin());
    }
    {
        Bus bus;
        bus.changeAfter = 40;
        SonyUsbDma::Trial trial(bus);
        assert(!trial.begin() && trial.faulted());
    }
    {
        Bus bus;
        SonyUsbDma::Trial trial(bus);
        assert(trial.begin());
        bus.reset = false;
        bus.registers[0x48 / 4] = 1;
        assert(!trial.check() && trial.faulted() && !trial.stop());
        bus.reset = true;
        assert(trial.stop() && !trial.begin());
    }
    std::puts("Sony USB DMA gate: 13 cases passed");
}
