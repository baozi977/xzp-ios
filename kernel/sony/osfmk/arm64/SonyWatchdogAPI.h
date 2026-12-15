/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
bool sony_watchdog_claim(void);
bool sony_watchdog_arm(uint32_t seconds);
bool sony_watchdog_feed(void);
bool sony_watchdog_disable(void);
bool sony_watchdog_restore_for_return(void);
bool sony_watchdog_snapshot(uint32_t values[4]);
#ifdef __cplusplus
}
#endif
