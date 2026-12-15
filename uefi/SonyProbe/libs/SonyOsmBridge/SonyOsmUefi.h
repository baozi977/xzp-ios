// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "SonyOsmBridge.h"
#include "SonyOsmProviders.h"

STATIC EFI_STATUS
SonyCpuOsmHandoff(
    IN VOID *Tree,
    IN UINT32 TreeBytes
)
{
    UINT32 PostMutation = 0;
    INT32 Status = bridge_sony_osm_handoff(gBS, Tree, TreeBytes, &PostMutation);
    if (!Status) {
        return EFI_SUCCESS;
    }
    DEBUG((DEBUG_ERROR,
        "SONY_CPU_OSM_HANDOFF_ABORT status=%d post_mutation=%u\n",
        Status, PostMutation));
    if (PostMutation) {
        return EFI_DEVICE_ERROR;
    }
    return EFI_SUCCESS;
}
