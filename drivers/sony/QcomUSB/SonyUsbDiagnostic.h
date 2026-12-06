/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace SonyUsbDma {

class Diagnostic {
    static constexpr char Request[] = "SONY_USB_PING ";
    static constexpr char Reply[] = "SONY_USB_PONG ";
    static constexpr unsigned PrefixBytes = sizeof(Request) - 1;
    static constexpr unsigned TokenBytes = 32;
    static constexpr unsigned LineBytes = PrefixBytes + TokenBytes;
    uint8_t token[TokenBytes]{};
    unsigned position = 0;
    bool rejected = false;
    bool pending = false;

public:
    void reset()
    {
        position = 0;
        rejected = pending = false;
    }

    void receive(const uint8_t *bytes, unsigned count)
    {
        for (unsigned i = 0; i < count; ++i) {
            const uint8_t ch = bytes[i];
            if (ch == '\n') {
                pending |= !rejected && position == LineBytes;
                position = 0;
                rejected = false;
            } else if (pending || rejected || position >= LineBytes) {
                rejected = true;
            } else if (position < PrefixBytes) {
                rejected = ch != Request[position++];
            } else if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')) {
                token[position++ - PrefixBytes] = ch;
            } else {
                rejected = true;
            }
        }
    }

    unsigned reply(uint8_t *bytes, unsigned capacity)
    {
        if (!pending || capacity < LineBytes + 1) return 0;
        for (unsigned i = 0; i < PrefixBytes; ++i) bytes[i] = Reply[i];
        for (unsigned i = 0; i < TokenBytes; ++i) bytes[PrefixBytes + i] = token[i];
        bytes[LineBytes] = '\n';
        pending = false;
        return LineBytes + 1;
    }
};

} // namespace SonyUsbDma
