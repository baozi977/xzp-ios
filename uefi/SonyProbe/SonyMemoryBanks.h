// SPDX-License-Identifier: MIT
// Sony maple: RAM ownership for the temporary XNU run, end-exclusive.
#pragma once
typedef struct { unsigned long long base, bytes; } SonyMemoryBank;
static const SonyMemoryBank SonyMemoryBanks[] = {
    {0xa4000000ULL, 0x44000000ULL}, // Existing kernel/bootstrap arena.
    {0x100000000ULL, 0x78000000ULL}, // Live Android RAM, below its upper reservations.
};
#define SONY_MEMORY_BANK_COUNT 2u
#define SONY_MEMORY_TOTAL 0xbc000000ULL
#define SONY_MEMORY_BOOTSTRAP_END 0xe8000000ULL
#define SONY_MEMORY_SPAN_END 0x178000000ULL
static inline int SonyMemoryOwned(unsigned long long pa, unsigned long long bytes) {
    if (!bytes || pa + bytes < pa) return 0;
    for (unsigned i=0; i<SONY_MEMORY_BANK_COUNT; ++i) {
        const SonyMemoryBank *b=&SonyMemoryBanks[i];
        if (pa>=b->base && pa+bytes<=b->base+b->bytes) return 1;
    }
    return 0;
}
