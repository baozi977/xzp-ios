/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#include <stdint.h>

namespace SonyUsbDma {

constexpr const char *PolicyProperty = "sony,maple-usb-physical32";
constexpr const char *FirmwareProofProperty = "sony,maple-usb-firmware-proof";
constexpr const char *CdcIdentityProperty = "sony,maple-usb-cdc-identity";

// The resident Sony UEFI image publishes this proof only after it has
// observed a halted device, asserted USB30_BCR and verified the readback.
// Only a firmware build with no resident USB drivers may publish it.
struct FirmwareProof {
    uint32_t version;
    uint32_t coreId;
    uint32_t gctl;
    uint32_t dctl;
    uint32_t dsts;
    uint32_t initialBcr;
    uint32_t heldBcr;

    bool valid() const
    {
        constexpr uint32_t portRoleMask = 3u << 12;
        constexpr uint32_t deviceRole = 2u << 12;
        constexpr uint32_t run = 1u << 31;
        constexpr uint32_t halted = 1u << 22;
        return version == 1 && coreId == 0x5533300a &&
            gctl != UINT32_MAX && (gctl & portRoleMask) == deviceRole &&
            dctl != UINT32_MAX && !(dctl & run) &&
            dsts != UINT32_MAX && (dsts & halted) &&
            initialBcr == 0 && heldBcr == 1;
    }
};
static_assert(sizeof(FirmwareProof) == 28, "Sony USB firmware handoff ABI");

} // namespace SonyUsbDma
