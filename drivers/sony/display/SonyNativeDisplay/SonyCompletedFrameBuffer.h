/* SPDX-License-Identifier: MIT
 * Upper half of the existing Sony 16 MiB reserved display DRAM.
 * Lower half remains the 8 MiB native BGRA shadow. No new hardware addresses.
 */
#pragma once
#define SONY_CF_BASE 0xe8800000ULL
#define SONY_CF_CAPACITY 0x00800000ULL
#if SONY_CF_BASE < 0xe8000000ULL+0x00800000ULL || SONY_CF_BASE+SONY_CF_CAPACITY > 0xe9000000ULL
#error Completed-frame buffer is outside its reserved display half
#endif
#if SONY_CF_BYTES > SONY_CF_CAPACITY
#error Completed frame exceeds the reserved capacity
#endif
