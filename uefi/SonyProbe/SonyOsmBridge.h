// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <Uefi.h>

#ifdef __cplusplus
extern "C" {
#endif

INT32 bridge_sony_osm_handoff(
    EFI_BOOT_SERVICES *BootServices,
    VOID *DeviceTree,
    UINT32 DeviceTreeLength,
    UINT32 *OutPostMutation
);

VOID bridge_osm_peer_entry(VOID);

#ifdef __cplusplus
}
#endif
