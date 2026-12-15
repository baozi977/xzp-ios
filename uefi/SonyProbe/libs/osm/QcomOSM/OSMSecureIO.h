// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "SCMPAS.h"
#include "SonySCMTransport.h"
#include "OSMTZContract.h"
namespace QcomOSMInit {
// Sony SCM atomic IO ABI: LOS20 scm.c 3c398ab4 (x0..x6 preserved on x0==1, x7=0).
// Rejects unpermitted addresses and poisons on non-zero return or unfinished continuation.
template <class Backend> class SecureIO {
    Backend &backend;
    QcomSecure::SonyTransport<Backend> probeTransport;
    bool ready = false, poisoned = false;
    bool invoke(unsigned command, uint32_t address, uint32_t &value) {
        if (!ready || poisoned || !QcomOSMTZ::permitted(address)) return false;
        QcomSecure::Registers r{{
            QcomSecure::sip(5, command) | 0x80000000U |
                (probeTransport.is64() ? 0x40000000U : 0U),
            command == 1 ? 1U : 2U, address, command == 2 ? value : 0U,
            0, 0, 0, 0}};
        for (unsigned attempt = 0; attempt < 1024; ++attempt) {
            backend.smc(r);
            if (!probeTransport.is64()) for (auto &v : r.x) v &= UINT32_MAX;
            if (int32_t(r.x[0]) == 1) {
                r.x[7] = 0;
                continue;
            }
            if (int32_t(r.x[0]) != 0) { poisoned = true; return false; }
            if (command == 1) value = uint32_t(r.x[1]);
            return true;
        }
        poisoned = true; return false;
    }
public:
    explicit SecureIO(Backend &io) : backend(io), probeTransport(io) {}
    bool probe() {
        if (poisoned) return false;
        if (ready) return true;
        if (probeTransport.probe() != QcomSecure::Status::OK) return false;
        const auto read = probeTransport.available(5, 1);
        if (read.status != QcomSecure::Status::OK || read.value != 1) return false;
        const auto write = probeTransport.available(5, 2);
        ready = write.status == QcomSecure::Status::OK && write.value == 1;
        return ready;
    }
    bool read(uint32_t address, uint32_t &value) { return invoke(1, address, value); }
    bool write(uint32_t address, uint32_t value) { return invoke(2, address, value); }
};
}
