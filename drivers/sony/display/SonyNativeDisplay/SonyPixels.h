// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// FNV-1a 32-bit digest of 6,220,800 zero bytes (1080x1920 packed BGR888 black).
static constexpr uint32_t kSonyZeroPanelFnv32 = 0xfca08dc5u;

// Reference scalar converter retained for differential verification in unit tests.
static inline int SonyConvertBgrScalarReference(
    unsigned char *d, unsigned long dn, unsigned long ds,
    const unsigned char *s, unsigned long sn, unsigned long ss,
    unsigned long w, unsigned long h, bool *outNonBlack = nullptr)
{
    if (!d || !s || !w || !h || w > 4096 || h > 4096 || ds < w * 3 || ss < w * 4) return -1;
    if (h > 1 && (ds > (~0UL - w * 3) / (h - 1) || ss > (~0UL - w * 4) / (h - 1))) return -1;
    unsigned long dstSpan = (h - 1) * ds + w * 3, srcSpan = (h - 1) * ss + w * 4;
    if (dn < dstSpan || sn < srcSpan) return -1;
    uintptr_t dp = (uintptr_t)d, sp = (uintptr_t)s;
    if (dp > UINTPTR_MAX - dstSpan || sp > UINTPTR_MAX - srcSpan ||
        (dp < sp + srcSpan && sp < dp + dstSpan)) return -1;

    uint64_t anyNonBlack = 0;
    for (unsigned long y = 0; y < h; ++y) {
        const unsigned char *rowSrc = s + y * ss;
        unsigned char *rowDst = d + y * ds;
        unsigned long x = 0;
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        for (; x + 4 <= w; x += 4) {
            uint64_t first, second;
            __builtin_memcpy(&first, rowSrc + x * 4, sizeof(first));
            __builtin_memcpy(&second, rowSrc + x * 4 + 8, sizeof(second));
            first = (first & 0xffffffULL) | ((first >> 8) & 0xffffff000000ULL);
            second = (second & 0xffffffULL) | ((second >> 8) & 0xffffff000000ULL);
            const uint64_t low = first | (second << 48);
            const uint32_t high = (uint32_t)(second >> 16);
            anyNonBlack |= low | (uint64_t)high;
            __builtin_memcpy(rowDst + x * 3, &low, sizeof(low));
            __builtin_memcpy(rowDst + x * 3 + 8, &high, sizeof(high));
        }
#endif
        for (; x < w; ++x) {
            unsigned char b = rowSrc[x * 4];
            unsigned char g = rowSrc[x * 4 + 1];
            unsigned char r = rowSrc[x * 4 + 2];
            anyNonBlack |= (uint64_t)(b | g | r);
            rowDst[x * 3] = b;
            rowDst[x * 3 + 1] = g;
            rowDst[x * 3 + 2] = r;
        }
    }
    if (outNonBlack) *outNonBlack = (anyNonBlack != 0);
    return 0;
}

// Validated packed BGR888 destination, BGRA8888 source. No padding writes.
// Uses ARM64 NEON ld4/st3 with in-register non-black detection on cached RAM.
static inline int SonyConvertBgrEx(
    unsigned char *d, unsigned long dn, unsigned long ds,
    const unsigned char *s, unsigned long sn, unsigned long ss,
    unsigned long w, unsigned long h, bool *outNonBlack)
{
    if (!d || !s || !w || !h || w > 4096 || h > 4096 || ds < w * 3 || ss < w * 4) return -1;
    if (h > 1 && (ds > (~0UL - w * 3) / (h - 1) || ss > (~0UL - w * 4) / (h - 1))) return -1;
    unsigned long dstSpan = (h - 1) * ds + w * 3, srcSpan = (h - 1) * ss + w * 4;
    if (dn < dstSpan || sn < srcSpan) return -1;
    uintptr_t dp = (uintptr_t)d, sp = (uintptr_t)s;
    if (dp > UINTPTR_MAX - dstSpan || sp > UINTPTR_MAX - srcSpan ||
        (dp < sp + srcSpan && sp < dp + dstSpan)) return -1;

    uint64_t anyNonBlack = 0;
    for (unsigned long y = 0; y < h; ++y) {
        const unsigned char *rowSrc = s + y * ss;
        unsigned char *rowDst = d + y * ds;
        unsigned long x = 0;
#if defined(__aarch64__) || defined(__arm64__)
        if (w >= 16) {
            const unsigned char *rSrc = rowSrc;
            unsigned char *rDst = rowDst;
            unsigned long chunks32 = w >> 5;
            unsigned long rem16 = (w >> 4) & 1UL;
            uint32_t rowNb = 0;
            __asm__ volatile(
                ".arch_extension fp\n\t"
                ".arch_extension simd\n\t"
                "movi v4.16b, #0\n\t"
                "movi v5.16b, #0\n\t"
                "cbz %[c32], 2f\n\t"
                "1:\n\t"
                "prfm pldl1keep, [%[s], #256]\n\t"
                "ld4 {v0.16b, v1.16b, v2.16b, v3.16b}, [%[s]], #64\n\t"
                "orr v4.16b, v4.16b, v0.16b\n\t"
                "orr v5.16b, v5.16b, v1.16b\n\t"
                "orr v4.16b, v4.16b, v2.16b\n\t"
                "st3 {v0.16b, v1.16b, v2.16b}, [%[d]], #48\n\t"
                "ld4 {v0.16b, v1.16b, v2.16b, v3.16b}, [%[s]], #64\n\t"
                "orr v4.16b, v4.16b, v0.16b\n\t"
                "orr v5.16b, v5.16b, v1.16b\n\t"
                "orr v4.16b, v4.16b, v2.16b\n\t"
                "st3 {v0.16b, v1.16b, v2.16b}, [%[d]], #48\n\t"
                "subs %[c32], %[c32], #1\n\t"
                "b.ne 1b\n\t"
                "2:\n\t"
                "cbz %[r16], 3f\n\t"
                "ld4 {v0.16b, v1.16b, v2.16b, v3.16b}, [%[s]], #64\n\t"
                "orr v4.16b, v4.16b, v0.16b\n\t"
                "orr v5.16b, v5.16b, v1.16b\n\t"
                "orr v4.16b, v4.16b, v2.16b\n\t"
                "st3 {v0.16b, v1.16b, v2.16b}, [%[d]], #48\n\t"
                "3:\n\t"
                "orr v4.16b, v4.16b, v5.16b\n\t"
                "umaxv b4, v4.16b\n\t"
                "fmov %w[nb], s4\n\t"
                : [s] "+r"(rSrc), [d] "+r"(rDst), [c32] "+r"(chunks32), [nb] "=&r"(rowNb)
                : [r16] "r"(rem16)
                : "v0", "v1", "v2", "v3", "v4", "v5", "cc", "memory"
            );
            anyNonBlack |= (uint64_t)rowNb;
            x = w & ~15UL;
        }
#endif
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        for (; x + 4 <= w; x += 4) {
            uint64_t first, second;
            __builtin_memcpy(&first, rowSrc + x * 4, sizeof(first));
            __builtin_memcpy(&second, rowSrc + x * 4 + 8, sizeof(second));
            first = (first & 0xffffffULL) | ((first >> 8) & 0xffffff000000ULL);
            second = (second & 0xffffffULL) | ((second >> 8) & 0xffffff000000ULL);
            const uint64_t low = first | (second << 48);
            const uint32_t high = (uint32_t)(second >> 16);
            anyNonBlack |= low | (uint64_t)high;
            __builtin_memcpy(rowDst + x * 3, &low, sizeof(low));
            __builtin_memcpy(rowDst + x * 3 + 8, &high, sizeof(high));
        }
#endif
        for (; x < w; ++x) {
            unsigned char b = rowSrc[x * 4];
            unsigned char g = rowSrc[x * 4 + 1];
            unsigned char r = rowSrc[x * 4 + 2];
            anyNonBlack |= (uint64_t)(b | g | r);
            rowDst[x * 3] = b;
            rowDst[x * 3 + 1] = g;
            rowDst[x * 3 + 2] = r;
        }
    }
    if (outNonBlack) *outNonBlack = (anyNonBlack != 0);
    return 0;
}

static inline int SonyConvertBgr(
    unsigned char *d, unsigned long dn, unsigned long ds,
    const unsigned char *s, unsigned long sn, unsigned long ss,
    unsigned long w, unsigned long h)
{
    return SonyConvertBgrEx(d, dn, ds, s, sn, ss, w, h, nullptr);
}

// Aligned 64-byte Write-Combining burst copy from cached BGR888 staging to panel RAM.
static inline void SonyBurstCopyPanel(unsigned char *dstWc, const unsigned char *srcCached, unsigned long bytes)
{
    if (!dstWc || !srcCached || !bytes) return;
#if defined(__aarch64__) || defined(__arm64__)
    if (bytes >= 64 && (((uintptr_t)dstWc & 15u) == 0)) {
        unsigned long blocks64 = bytes >> 6;
        __asm__ volatile(
            ".arch_extension fp\n\t"
            ".arch_extension simd\n\t"
            "1:\n\t"
            "prfm pldl1strm, [%[s], #256]\n\t"
            "ldp q0, q1, [%[s], #0]\n\t"
            "ldp q2, q3, [%[s], #32]\n\t"
            "add %[s], %[s], #64\n\t"
            "stp q0, q1, [%[d], #0]\n\t"
            "stp q2, q3, [%[d], #32]\n\t"
            "add %[d], %[d], #64\n\t"
            "subs %[n], %[n], #1\n\t"
            "b.ne 1b\n\t"
            : [d] "+r"(dstWc), [s] "+r"(srcCached), [n] "+r"(blocks64)
            :
            : "v0", "v1", "v2", "v3", "cc", "memory"
        );
        bytes &= 63UL;
    }
    if (bytes) __builtin_memcpy(dstWc, srcCached, bytes);
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __builtin_memcpy(dstWc, srcCached, bytes);
#endif
}

// Aligned 64-byte Write-Combining zero fill for blanked panel transfers.
static inline void SonyBurstZeroPanel(unsigned char *dstWc, unsigned long bytes)
{
    if (!dstWc || !bytes) return;
#if defined(__aarch64__) || defined(__arm64__)
    if (bytes >= 64 && (((uintptr_t)dstWc & 15u) == 0)) {
        unsigned long blocks64 = bytes >> 6;
        __asm__ volatile(
            ".arch_extension fp\n\t"
            ".arch_extension simd\n\t"
            "movi v0.16b, #0\n\t"
            "1:\n\t"
            "stp q0, q0, [%[d], #0]\n\t"
            "stp q0, q0, [%[d], #32]\n\t"
            "add %[d], %[d], #64\n\t"
            "subs %[n], %[n], #1\n\t"
            "b.ne 1b\n\t"
            : [d] "+r"(dstWc), [n] "+r"(blocks64)
            :
            : "v0", "cc", "memory"
        );
        bytes &= 63UL;
    }
    if (bytes) __builtin_memset(dstWc, 0, bytes);
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __builtin_memset(dstWc, 0, bytes);
#endif
}

// Exact FNV-1a over every requested byte in cached memory, unrolled 8x.
static inline uint32_t SonyHashBytes(const unsigned char *pixels, unsigned long bytes)
{
    if ((!pixels && bytes) || (uintptr_t)pixels > UINTPTR_MAX - bytes) return 0;
    uint32_t hash = 2166136261u;
    unsigned long offset = 0;
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    for (; offset + 8 <= bytes; offset += 8) {
        uint64_t w;
        __builtin_memcpy(&w, pixels + offset, sizeof(w));
        hash = (hash ^ (uint32_t)(w & 0xffu)) * 16777619u;
        hash = (hash ^ (uint32_t)((w >> 8) & 0xffu)) * 16777619u;
        hash = (hash ^ (uint32_t)((w >> 16) & 0xffu)) * 16777619u;
        hash = (hash ^ (uint32_t)((w >> 24) & 0xffu)) * 16777619u;
        hash = (hash ^ (uint32_t)((w >> 32) & 0xffu)) * 16777619u;
        hash = (hash ^ (uint32_t)((w >> 40) & 0xffu)) * 16777619u;
        hash = (hash ^ (uint32_t)((w >> 48) & 0xffu)) * 16777619u;
        hash = (hash ^ (uint32_t)((w >> 56) & 0xffu)) * 16777619u;
    }
#endif
    for (; offset < bytes; ++offset) {
        hash = (hash ^ pixels[offset]) * 16777619u;
    }
    return hash;
}
