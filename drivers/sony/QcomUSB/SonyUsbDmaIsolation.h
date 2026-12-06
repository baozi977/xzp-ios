/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#include <stdint.h>

namespace SonyUsbDma {

/* These are read-only ANOC1 values captured on the Sony Maple in ro96.
 * A matching state permits a scoped identity-address trial after DWC3 reset.
 * It supplies no IORT stream ID and does not establish successful DMA.
 */
constexpr uint32_t ApertureBase = 0x01680000;
constexpr uint32_t ApertureSize = 0x10000;
constexpr unsigned StreamSlots = 16;
constexpr uint32_t FaultUnmapped = 0x00200626;
constexpr uint32_t FaultSlot = 0x000200ff;
constexpr uint32_t ID0 = 0x48017a10, ID1 = 0x20008006, ID2 = 0x00007111;

template<class Reader>
bool noTranslation(Reader &io)
{
    if (io.read(0) != FaultUnmapped || io.read(0x20) != ID0 ||
        io.read(0x24) != ID1 || io.read(0x28) != ID2 || io.read(0x48) != 0)
        return false;
    for (unsigned slot = 0; slot < StreamSlots; ++slot) {
        if (io.read(0x800 + 4 * slot) != 0 || io.read(0xc00 + 4 * slot) != FaultSlot)
            return false;
    }
    return io.read(0) == FaultUnmapped && io.read(0x48) == 0;
}

/* Read only while the scoped NoC lease is valid. An initial grant requires
 * DWC3 hardware reset, plus two complete checks of the same translation state.
 * During the trial any later change or fault latches a permanent failure.
 */
template<class Backend>
class Trial {
    Backend &backend;
    bool active = false;
    bool fault = false;
public:
    explicit Trial(Backend &io) : backend(io) {}

    bool begin()
    {
        if (active || fault || !backend.fabricReady() || !backend.dwc3Reset())
            return false;
        if (!noTranslation(backend) || !noTranslation(backend) ||
            !backend.fabricReady() || !backend.dwc3Reset()) {
            fault = true;
            return false;
        }
        active = true;
        return true;
    }

    bool check()
    {
        if (!active || fault)
            return false;
        if (!backend.fabricReady() || !noTranslation(backend)) {
            fault = true;
            return false;
        }
        return true;
    }

    bool stop()
    {
        if (!active)
            return !fault;
        if (!backend.fabricReady() || !backend.dwc3Reset())
            return false;
        active = false;
        return true;
    }

    bool faulted() const { return fault; }
};

} // namespace SonyUsbDma
