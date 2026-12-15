/* SPDX-License-Identifier: BSD-2-Clause */
#pragma once

#define SONY_GPU_EFI_ARENA_START 0xa0000000ULL
#define SONY_GPU_EFI_ARENA_END 0xa4000000ULL
#define SONY_GPU_PAS_SPANS 2

typedef struct {
    UINT64 First;
    UINT64 End;
} SONY_GPU_CACHE_SPAN;

/* PAS-only reservations are page aligned, so no cache line can straddle
 * their edges. The holes must be inside the allocator's GPU-owned range. */
static inline BOOLEAN SonyGpuValidateCacheExclusions(SONY_GPU_CACHE_SPAN Spans[SONY_GPU_PAS_SPANS]) {
    for (unsigned Index = 0; Index < SONY_GPU_PAS_SPANS; ++Index) {
        const SONY_GPU_CACHE_SPAN *Span = &Spans[Index];
        if (Span->First < 0xa0200000ULL || Span->End > SONY_GPU_EFI_ARENA_END ||
            Span->First >= Span->End || ((Span->First | Span->End) & 0xfff) ||
            (Span->First < 0xa1000000ULL && Span->End > 0xa0800000ULL))
            return FALSE;
    }
    if (Spans[1].First < Spans[0].First) {
        const SONY_GPU_CACHE_SPAN First = Spans[0];
        Spans[0] = Spans[1];
        Spans[1] = First;
    }
    return Spans[0].End <= Spans[1].First;
}

static inline unsigned SonyGpuWritableCacheSpans(const SONY_GPU_CACHE_SPAN *Excluded, unsigned Count,
                                                SONY_GPU_CACHE_SPAN Writable[SONY_GPU_PAS_SPANS + 1]) {
    UINT64 Next = SONY_GPU_EFI_ARENA_START;
    unsigned Written = 0;
    for (unsigned Index = 0; Index < Count; ++Index) {
        if (Next < Excluded[Index].First)
            Writable[Written++] = (SONY_GPU_CACHE_SPAN){Next, Excluded[Index].First};
        Next = Excluded[Index].End;
    }
    if (Next < SONY_GPU_EFI_ARENA_END)
        Writable[Written++] = (SONY_GPU_CACHE_SPAN){Next, SONY_GPU_EFI_ARENA_END};
    return Written;
}
