// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>

// IO offsets are relative to MDSS. The caller supplies the board's live
// routing check and must have exclusive control of both producers throughout.
template<class IO> class SonyDualVigHalt {
    IO &io;
    static constexpr uint32_t Request = 0xb0200, Ack = 0xb0204;
    static constexpr uint32_t Clients = (1u << 0) | (1u << 4);
    static constexpr uint32_t Clock[2] = {0x12ac, 0x12b4};
    uint32_t beforeRequest = 0, beforeClock[2]{};
    unsigned clocksTouched = 0;
    bool requestTouched = false;

    bool wait(uint32_t expected) {
        for (unsigned i = 0; i < 2000; ++i) {
            auto ack = io.read(Ack);
            if (ack == UINT32_MAX) return false;
            if ((ack & Clients) == expected) return true;
            io.delay(10);
        }
        return false;
    }

public:
    explicit SonyDualVigHalt(IO &access) : io(access) {}

    bool halt() {
        if (clocksTouched || requestTouched || !io.dualRouteOwned()) return false;
        beforeRequest = io.read(Request);
        if ((beforeRequest & Clients) || (io.read(Ack) & Clients)) return false;
        for (unsigned i = 0; i < 2; ++i) {
            beforeClock[i] = io.read(Clock[i]);
            if (beforeClock[i] == UINT32_MAX) return false;
            ++clocksTouched;
            io.write(Clock[i], beforeClock[i] | 1);
            auto value = io.read(Clock[i]);
            if (value == UINT32_MAX || !(value & 1)) return false;
        }
        if (!io.dualRouteOwned() || io.read(Request) != beforeRequest) return false;
        requestTouched = true;
        io.write(Request, beforeRequest | Clients);
        return wait(Clients) && isolated();
    }

    bool isolated() {
        if (!requestTouched || !io.dualRouteOwned()) return false;
        for (auto offset : Clock) {
            auto value = io.read(offset);
            if (value == UINT32_MAX || !(value & 1)) return false;
        }
        auto ack = io.read(Ack);
        return io.read(Request) == (beforeRequest | Clients) &&
               ack != UINT32_MAX && (ack & Clients) == Clients;
    }

    bool resume() {
        if (!io.dualRouteOwned()) return false;
        if (requestTouched) {
            auto value = io.read(Request);
            if (value == UINT32_MAX || (value & ~Clients) != beforeRequest) return false;
            io.write(Request, beforeRequest);
            if (io.read(Request) != beforeRequest || !wait(0)) return false;
            requestTouched = false;
        }
        while (clocksTouched) {
            unsigned i = clocksTouched - 1;
            auto value = io.read(Clock[i]);
            if (value == UINT32_MAX) return false;
            io.write(Clock[i], (value & ~1u) | (beforeClock[i] & 1));
            value = io.read(Clock[i]);
            if (value == UINT32_MAX || ((value ^ beforeClock[i]) & 1)) return false;
            --clocksTouched;
        }
        return true;
    }
};
