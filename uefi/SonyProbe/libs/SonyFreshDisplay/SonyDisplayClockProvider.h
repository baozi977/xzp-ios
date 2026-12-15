// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <Uefi.h>
#include <stdint.h>
#include "clock_protocol.h"

namespace SonyDisplayClock {

// EFI_CLOCK_PROTOCOL GUID verified against display_smmu.cpp and Sony 041-ClockDxe.efi.
inline constexpr EFI_GUID ProtocolGuid = {
    0x241afae6, 0x885f, 0x4f6c, {0xa7, 0xea, 0xc2, 0x8e, 0xab, 0x79, 0xc3, 0xe5}
};

inline constexpr UINT64 ProtocolVersion = 0x10005ULL;
inline constexpr uint64_t MmccBase = 0x0c8c0000ULL;
inline constexpr uint32_t GdscSwOffset = 0xe020u;
inline constexpr uint32_t GdscHwOffset = 0xe024u;
inline constexpr uint32_t GdscPowerOnBit = 1u << 31;
inline constexpr uint32_t RcgOffOrUpdateMask = 0x80000001u;
inline constexpr unsigned PollLimitUs = 200u;

struct ClockDescriptor {
    const char *name;
    UINTN id;
    uint32_t cbcrOffset;
    uint32_t bcrOffset;
    uint32_t rcgOffset;
    bool requiresGdsc;
    uint32_t hwcgMask;
};

inline constexpr unsigned ClockCount = 3u;

inline constexpr ClockDescriptor Clocks[ClockCount] = {
    {"mmss_mnoc_ahb_clk",       0x30001u, 0x5024u, 0x5020u, 0x5000u, false, 0x0u},
    {"mmss_bimc_smmu_ahb_clk",  0x3000cu, 0xe004u, 0xe000u, 0x5000u, true,  0x2u},
    {"mmss_bimc_smmu_axi_clk",  0x3000du, 0xe008u, 0xe000u, 0xd000u, true,  0x2u},
};

// Matches Sony 041-ClockDxe.efi (0xa700-0xa7bc) and QcomClockHardware.h:
// CLK_ENABLE (bit 0) == 1, CLK_OFF (bit 31) == 0, NOC_HANDSHAKE_FSM (bits 30:28) in {0, 2}.
inline bool cbcrIsOn(uint32_t value) {
    return value != UINT32_MAX && (value & 1u) != 0 && (((value >> 28) | 2u) == 2u);
}

// Matches QcomClockHardware.h waitGate(off): CLK_OFF (bit 31) == 1 or HWCG active.
inline bool cbcrIsOff(uint32_t value, uint32_t hwcgMask) {
    return value != UINT32_MAX &&
           (((value & 0x80000000u) != 0) || (hwcgMask != 0 && (value & hwcgMask) != 0));
}

inline bool rcgLive(uint32_t value) {
    return value != UINT32_MAX && (value & RcgOffOrUpdateMask) == 0;
}

inline bool asciiEqual(const CHAR8 *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b && static_cast<char>(*a) == *b) {
        ++a;
        ++b;
    }
    return static_cast<char>(*a) == *b;
}

// Mirrors QcomPower::RPMTransportHandoff::valid() (RPMTransport.h:23-31).
// Confirms real Sony Glink RPM ACKs (Connected | Drained | ProducerStopped == 7)
// completed in this boot; rejects zeroed placeholders or Android software samples.
inline bool rpmTransportHandoffValid(const void *data, uint32_t bytes) {
    if (!data || bytes != 48u) return false;
    const auto *raw = static_cast<const uint8_t *>(data);
    uint32_t w[12];
    for (unsigned i = 0; i < 12u; ++i) {
        w[i] = static_cast<uint32_t>(raw[4u * i + 0u]) |
               (static_cast<uint32_t>(raw[4u * i + 1u]) << 8) |
               (static_cast<uint32_t>(raw[4u * i + 2u]) << 16) |
               (static_cast<uint32_t>(raw[4u * i + 3u]) << 24);
    }
    const uint32_t version   = w[0];
    const uint32_t flags     = w[1];
    const uint32_t txOffset  = w[2];
    const uint32_t txLength  = w[3];
    const uint32_t rxOffset  = w[4];
    const uint32_t rxLength  = w[5];
    const uint32_t txHead    = w[6];
    const uint32_t rxTail    = w[7];
    const uint32_t messageID = w[8];
    const uint32_t remoteID  = w[9];
    const uint32_t res0      = w[10];
    const uint32_t res1      = w[11];
    return version == 1u &&
           flags == 7u &&
           messageID != 0u &&
           remoteID != 0u && remoteID <= 65535u &&
           res0 == 0u && res1 == 0u &&
           txLength >= 512u && rxLength >= 512u &&
           ((txOffset | txLength | rxOffset | rxLength | txHead | rxTail) & 7u) == 0u &&
           txHead < txLength &&
           rxTail < rxLength;
}

template <class IO>
class Provider {
public:
    struct Instance {
        BridgeClock protocol{};
        Provider *owner = nullptr;
    };

private:
    IO &io;
    Instance instance{};
    uint32_t refCount[ClockCount] = {0, 0, 0};
    bool wasEnabledBefore[ClockCount] = {false, false, false};

    static int indexByName(const CHAR8 *name) {
        for (unsigned i = 0; i < ClockCount; ++i) {
            if (asciiEqual(name, Clocks[i].name)) return static_cast<int>(i);
        }
        return -1;
    }

    static int indexById(UINTN id) {
        for (unsigned i = 0; i < ClockCount; ++i) {
            if (Clocks[i].id == id) return static_cast<int>(i);
        }
        return -1;
    }

    static Provider *fromProtocol(BridgeClock *proto) {
        if (!proto) return nullptr;
        auto *inst = reinterpret_cast<Instance *>(proto);
        if (!inst->owner || &inst->owner->instance.protocol != proto) return nullptr;
        return inst->owner;
    }

    EFI_STATUS checkGdscLive() const {
        const uint32_t sw = io.read(GdscSwOffset);
        const uint32_t hw = io.read(GdscHwOffset);
        if (sw == UINT32_MAX || hw == UINT32_MAX) return EFI_DEVICE_ERROR;
        if (!(sw & GdscPowerOnBit) || !(hw & GdscPowerOnBit)) return EFI_NOT_READY;
        return EFI_SUCCESS;
    }

    static EFI_STATUS EFIAPI thunkGetId(BridgeClock *self, const CHAR8 *name, UINTN *clockId) {
        auto *p = fromProtocol(self);
        return p ? p->getId(name, clockId) : EFI_INVALID_PARAMETER;
    }

    static EFI_STATUS EFIAPI thunkEnable(BridgeClock *self, UINTN clockId) {
        auto *p = fromProtocol(self);
        return p ? p->enable(clockId) : EFI_INVALID_PARAMETER;
    }

    static EFI_STATUS EFIAPI thunkDisable(BridgeClock *self, UINTN clockId) {
        auto *p = fromProtocol(self);
        return p ? p->disable(clockId) : EFI_INVALID_PARAMETER;
    }

    static EFI_STATUS EFIAPI thunkIsEnabled(BridgeClock *self, UINTN clockId, BOOLEAN *isEnabled) {
        auto *p = fromProtocol(self);
        return p ? p->isEnabled(clockId, isEnabled) : EFI_INVALID_PARAMETER;
    }

    static EFI_STATUS EFIAPI thunkIsOn(BridgeClock *self, UINTN clockId, BOOLEAN *isOn) {
        auto *p = fromProtocol(self);
        return p ? p->isOn(clockId, isOn) : EFI_INVALID_PARAMETER;
    }

public:
    explicit Provider(IO &access) : io(access) {
        instance.owner = this;
        instance.protocol.version = ProtocolVersion;
        instance.protocol.get_id = thunkGetId;
        instance.protocol.enable = thunkEnable;
        instance.protocol.disable = reinterpret_cast<void *>(thunkDisable);
        instance.protocol.is_enabled = reinterpret_cast<void *>(thunkIsEnabled);
        instance.protocol.is_on = thunkIsOn;
        instance.protocol.set_frequency = nullptr;
        instance.protocol.get_frequency = nullptr;
        instance.protocol.calculate_frequency = nullptr;
    }

    BridgeClock *protocol() { return &instance.protocol; }

    uint32_t votesForIndex(unsigned idx) const {
        return idx < ClockCount ? refCount[idx] : 0u;
    }

    uint32_t totalVotes() const {
        return refCount[0] + refCount[1] + refCount[2];
    }

    bool inheritedBefore(unsigned idx) const {
        return idx < ClockCount ? wasEnabledBefore[idx] : false;
    }

    EFI_STATUS getId(const CHAR8 *name, UINTN *clockId) {
        if (!name || !clockId) return EFI_INVALID_PARAMETER;
        const int idx = indexByName(name);
        if (idx < 0) return EFI_NOT_FOUND;
        *clockId = Clocks[idx].id;
        return EFI_SUCCESS;
    }

    EFI_STATUS enable(UINTN clockId) {
        const int idx = indexById(clockId);
        if (idx < 0) return EFI_NOT_FOUND;
        if (!io.rpmReady()) return EFI_NOT_READY;

        const auto &desc = Clocks[idx];
        if (desc.requiresGdsc) {
            const EFI_STATUS gdsc = checkGdscLive();
            if (EFI_ERROR(gdsc)) return gdsc;
        }

        const uint32_t rcg = io.read(desc.rcgOffset);
        if (rcg == UINT32_MAX) return EFI_DEVICE_ERROR;
        if (!rcgLive(rcg)) return EFI_NOT_READY;

        const uint32_t before = io.read(desc.cbcrOffset);
        if (before == UINT32_MAX) return EFI_DEVICE_ERROR;

        const bool firstVote = (refCount[idx] == 0u);
        const bool inherited = (before & 1u) != 0u;
        io.write(desc.cbcrOffset, before | 1u);

        for (unsigned attempt = 0; attempt <= PollLimitUs; ++attempt) {
            const uint32_t cur = io.read(desc.cbcrOffset);
            if (cur == UINT32_MAX) return EFI_DEVICE_ERROR;
            if (cbcrIsOn(cur)) {
                if (firstVote) wasEnabledBefore[idx] = inherited;
                ++refCount[idx];
                return EFI_SUCCESS;
            }
            if (attempt != PollLimitUs) io.delay(1u);
        }

        if (firstVote && !inherited) {
            io.write(desc.cbcrOffset, before & ~1u);
        }
        return EFI_TIMEOUT;
    }

    EFI_STATUS isOn(UINTN clockId, BOOLEAN *outOn) {
        if (!outOn) return EFI_INVALID_PARAMETER;
        *outOn = FALSE;
        const int idx = indexById(clockId);
        if (idx < 0) return EFI_NOT_FOUND;
        if (!io.rpmReady()) return EFI_SUCCESS;

        const auto &desc = Clocks[idx];
        if (desc.requiresGdsc) {
            const EFI_STATUS gdsc = checkGdscLive();
            if (gdsc == EFI_DEVICE_ERROR) return EFI_DEVICE_ERROR;
            if (EFI_ERROR(gdsc)) return EFI_SUCCESS;
        }

        const uint32_t cur = io.read(desc.cbcrOffset);
        if (cur == UINT32_MAX) return EFI_DEVICE_ERROR;
        *outOn = cbcrIsOn(cur) ? TRUE : FALSE;
        return EFI_SUCCESS;
    }

    EFI_STATUS isEnabled(UINTN clockId, BOOLEAN *outEnabled) {
        if (!outEnabled) return EFI_INVALID_PARAMETER;
        *outEnabled = FALSE;
        const int idx = indexById(clockId);
        if (idx < 0) return EFI_NOT_FOUND;
        const uint32_t cur = io.read(Clocks[idx].cbcrOffset);
        if (cur == UINT32_MAX) return EFI_DEVICE_ERROR;
        *outEnabled = (cur & 1u) != 0u ? TRUE : FALSE;
        return EFI_SUCCESS;
    }

    EFI_STATUS disable(UINTN clockId) {
        const int idx = indexById(clockId);
        if (idx < 0) return EFI_NOT_FOUND;
        if (refCount[idx] == 0u) return EFI_NOT_STARTED;

        const auto &desc = Clocks[idx];
        const uint32_t cur = io.read(desc.cbcrOffset);
        if (cur == UINT32_MAX) return EFI_DEVICE_ERROR;

        --refCount[idx];
        if (refCount[idx] > 0u) return EFI_SUCCESS;

        if (!wasEnabledBefore[idx]) {
            io.write(desc.cbcrOffset, cur & ~1u);
            for (unsigned attempt = 0; attempt <= PollLimitUs; ++attempt) {
                const uint32_t after = io.read(desc.cbcrOffset);
                if (after == UINT32_MAX) return EFI_DEVICE_ERROR;
                if (cbcrIsOff(after, desc.hwcgMask)) return EFI_SUCCESS;
                if (attempt != PollLimitUs) io.delay(1u);
            }
            return EFI_TIMEOUT;
        }

        // Preserve Sony XBL's inherited boot enable bit so active scanout /
        // return-frame export never stalls MMSS/SMMU; still verify bus readback.
        if (io.read(desc.cbcrOffset) == UINT32_MAX) return EFI_DEVICE_ERROR;
        return EFI_SUCCESS;
    }
};

} // namespace SonyDisplayClock
