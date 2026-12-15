// SPDX-License-Identifier: BSD-2-Clause
// Integer-only (-mgeneral-regs-only safe) 2D coplanar disjoint triangle run builder for Inplace FBF batching.
#pragma once
#include <GPUShaderProtocol.h>
#include <stdint.h>

namespace Adreno {

constexpr uint32_t MaxInplaceBatchPrims = 512u;
constexpr uint32_t MaxInplaceBatchVerts = 2048u;
constexpr uint32_t MaxVertexScratchBytes = 32768u;
constexpr uint32_t InplaceChunkShift = 4u;
constexpr uint32_t InplaceChunkPrims = 1u << InplaceChunkShift;
constexpr uint32_t MaxInplaceChunks = MaxInplaceBatchPrims / InplaceChunkPrims;

struct InplaceRunPlan {
    uint32_t primitive = 0;
    uint32_t drawCount = 0;
    uint32_t numRuns = 0;
    uint32_t totalPrims = 0;
    uint16_t runCounts[MaxInplaceBatchPrims] = {};

    void clear() { primitive = 0; drawCount = 0; numRuns = 0; totalPrims = 0; }

    bool validFor(const GPU::Shader::Draw &d) const {
        return numRuns > 0u && d.instances == 1u && d.primitive == primitive && d.count == drawCount;
    }
};

struct InplaceGeomWorkspace {
    uint32_t vXBits[MaxInplaceBatchPrims][3];
    uint32_t vYBits[MaxInplaceBatchPrims][3];
    int32_t vFX[MaxInplaceBatchPrims][3];
    int32_t vFY[MaxInplaceBatchPrims][3];
    uint32_t triMinOrdX[MaxInplaceBatchPrims];
    uint32_t triMaxOrdX[MaxInplaceBatchPrims];
    uint32_t triMinOrdY[MaxInplaceBatchPrims];
    uint32_t triMaxOrdY[MaxInplaceBatchPrims];
    uint32_t chunkMinOrdX[MaxInplaceChunks];
    uint32_t chunkMaxOrdX[MaxInplaceChunks];
    uint32_t chunkMinOrdY[MaxInplaceChunks];
    uint32_t chunkMaxOrdY[MaxInplaceChunks];
    uint8_t chunkHasArea[MaxInplaceChunks];
    uint8_t triZeroArea[MaxInplaceBatchPrims];
};

inline bool isFiniteFloatBits(uint32_t b) {
    return (b & 0x7f800000u) != 0x7f800000u;
}

inline uint32_t normalizeZeroFloatBits(uint32_t b) {
    return (b & 0x7fffffffu) == 0u ? 0u : b;
}

inline uint32_t halfBitsToFloatBits(uint16_t h) {
    const uint32_t sign = uint32_t(h & 0x8000u) << 16;
    const uint32_t exp = (h >> 10) & 0x1fu;
    const uint32_t frac = h & 0x3ffu;
    if (exp == 0u) {
        if (frac == 0u) return 0u;
        const uint32_t shift = uint32_t(__builtin_clz(frac)) - 21u;
        const uint32_t m = (frac << shift) & 0x3ffu;
        const uint32_t e = 127u - 14u - shift;
        return sign | (e << 23) | (m << 13);
    }
    if (exp == 31u) {
        return 0x7fc00000u;
    }
    return sign | ((exp + (127u - 15u)) << 23) | (frac << 13);
}

inline uint32_t floatOrderKey(uint32_t b) {
    b = normalizeZeroFloatBits(b);
    return (b & 0x80000000u) ? ~b : (b | 0x80000000u);
}

inline uint32_t biasedExponent(uint32_t b) {
    b = normalizeZeroFloatBits(b);
    if (b == 0u) return 0u;
    const uint32_t e = (b >> 23) & 0xffu;
    return e ? e : 1u;
}

inline int32_t scaleToFixed28(uint32_t b, uint32_t maxExp) {
    b = normalizeZeroFloatBits(b);
    if (b == 0u || maxExp == 0u) return 0;
    uint32_t e = (b >> 23) & 0xffu;
    uint32_t m = 0u;
    if (e == 0u) {
        e = 1u;
        m = b & 0x7fffffu;
    } else {
        m = (1u << 23) | (b & 0x7fffffu);
    }
    if (e > maxExp) return 0;
    const uint32_t shift = maxExp - e;
    if (shift >= 28u) return 0;
    const uint32_t mag = uint32_t((uint64_t(m) << 4) >> shift);
    return (b & 0x80000000u) ? -int32_t(mag) : int32_t(mag);
}

inline int32_t orient2dSign(int32_t ax, int32_t ay, int32_t bx, int32_t by, int32_t cx, int32_t cy) {
    const int64_t dx = int64_t(bx) - ax;
    const int64_t dy = int64_t(by) - ay;
    const int64_t ux = int64_t(cx) - ax;
    const int64_t uy = int64_t(cy) - ay;
    const int64_t cross = dx * uy - dy * ux;
    const int64_t adx = dx < 0 ? -dx : dx;
    const int64_t ady = dy < 0 ? -dy : dy;
    const int64_t aux = ux < 0 ? -ux : ux;
    const int64_t auy = uy < 0 ? -uy : uy;
    const int64_t err = 2 * (adx + ady + aux + auy) + 8;
    if (cross > err) return 1;
    if (cross < -err) return -1;
    return 0;
}

inline bool edgeSeparatesTriangles(const InplaceGeomWorkspace &ws, uint32_t aTri, unsigned e0, unsigned e1, unsigned eOpp, uint32_t bTri) {
    const int32_t sIn = orient2dSign(
        ws.vFX[aTri][e0], ws.vFY[aTri][e0],
        ws.vFX[aTri][e1], ws.vFY[aTri][e1],
        ws.vFX[aTri][eOpp], ws.vFY[aTri][eOpp]);
    if (sIn == 0) return false;
    const uint32_t x0 = ws.vXBits[aTri][e0], y0 = ws.vYBits[aTri][e0];
    const uint32_t x1 = ws.vXBits[aTri][e1], y1 = ws.vYBits[aTri][e1];
    unsigned strictlyOutside = 0u;
    for (unsigned k = 0u; k < 3u; ++k) {
        const uint32_t xb = ws.vXBits[bTri][k], yb = ws.vYBits[bTri][k];
        if ((xb == x0 && yb == y0) || (xb == x1 && yb == y1)) continue;
        const int32_t s = orient2dSign(
            ws.vFX[aTri][e0], ws.vFY[aTri][e0],
            ws.vFX[aTri][e1], ws.vFY[aTri][e1],
            ws.vFX[bTri][k], ws.vFY[bTri][k]);
        if (s != -sIn) return false;
        ++strictlyOutside;
    }
    return strictlyOutside > 0u;
}

inline bool trianglesStrictlyInteriorDisjoint(uint32_t u, uint32_t t, const InplaceGeomWorkspace &ws) {
    if (ws.triMaxOrdX[t] <= ws.triMinOrdX[u] || ws.triMaxOrdX[u] <= ws.triMinOrdX[t] ||
        ws.triMaxOrdY[t] <= ws.triMinOrdY[u] || ws.triMaxOrdY[u] <= ws.triMinOrdY[t]) {
        return true;
    }
    static constexpr unsigned kOpp[3] = {2u, 0u, 1u};
    for (unsigned e = 0u; e < 3u; ++e) {
        const unsigned eNext = (e + 1u) % 3u;
        if (edgeSeparatesTriangles(ws, u, e, eNext, kOpp[e], t)) return true;
        if (edgeSeparatesTriangles(ws, t, e, eNext, kOpp[e], u)) return true;
    }
    return false;
}

inline bool supportedPlanarAttrFormat(uint32_t fmt, uint32_t &compCount, uint32_t &elemBytes, bool &isHalf) {
    if (fmt >= 25u && fmt <= 27u) {
        compCount = fmt - 23u;
        elemBytes = compCount * 2u;
        isHalf = true;
        return true;
    }
    if (fmt >= 29u && fmt <= 31u) {
        compCount = fmt - 27u;
        elemBytes = compCount * 4u;
        isHalf = false;
        return true;
    }
    compCount = 0u;
    elemBytes = 0u;
    isHalf = false;
    return false;
}

inline bool nameEquals(const char *s, const char *lit) {
    if (!s || !lit) return false;
    while (*lit) {
        if (*s++ != *lit++) return false;
    }
    return *s == '\0';
}

inline bool inplacePlanarVertexShader(const GPU::Shader::Program &vs, const GPU::Shader::Draw &d, bool compositorTask) {
    if (vs.stage != GPU::Shader::Vertex || vs.position >= 252u || vs.vertexID < 252u || (vs.instanceID < 252u && d.instances != 1u) ||
        vs.writeMask || vs.imageWriteMask || vs.textureCount || vs.constantWindowCount ||
        (vs.attributeMask & 1u) == 0u || vs.attributes[0].type != 0u) {
        return false;
    }
    const auto &attr = d.attributes[0];
    uint32_t compCount = 0u, elemBytes = 0u;
    bool isHalf = false;
    if (attr.buffer >= GPU::Shader::MaxBindings || !supportedPlanarAttrFormat(attr.format, compCount, elemBytes, isHalf)) {
        return false;
    }
    const auto &layout = d.layouts[attr.buffer];
    if (layout.step != 1u || layout.rate != 1u || layout.stride < elemBytes || layout.stride > 2048u) {
        return false;
    }
    if (compositorTask) return true;
    return nameEquals(vs.name, "fixed_vert_lph_spc") ||
           nameEquals(vs.name, "fixed_vert_lpf_spc") ||
           nameEquals(vs.name, "fixed_vert_lph_gen") ||
           nameEquals(vs.name, "fixed_vert_lpf_gen") ||
           nameEquals(vs.name, "std_vert0_lph") ||
           nameEquals(vs.name, "std_vert1_lph") ||
           nameEquals(vs.name, "std_vert2_lph") ||
           nameEquals(vs.name, "std_vert0_lpf") ||
           nameEquals(vs.name, "std_vert1_lpf") ||
           nameEquals(vs.name, "std_vert2_lpf") ||
           nameEquals(vs.name, "vs_planar_2d");
}

inline bool inplaceGenericPullerVertexShader(const GPU::Shader::Program &vs, uint32_t instances = 1u) {
    if (vs.stage != GPU::Shader::Vertex || vs.position >= 252u || vs.vertexID >= 252u || (vs.instanceID < 252u && instances != 1u) ||
        vs.writeMask || vs.imageWriteMask || vs.textureCount || vs.constantWindowCount ||
        vs.attributeMask != 0u) {
        return false;
    }
    return nameEquals(vs.name, "fixed_vert_lph_gen") ||
           nameEquals(vs.name, "fixed_vert_lpf_gen");
}

inline bool supportsMvpBufferVertexShader(const GPU::Shader::Program &vs, bool compositorTask = false) {
    return compositorTask || inplaceGenericPullerVertexShader(vs) ||
           nameEquals(vs.name, "fixed_vert_lph_spc") ||
           nameEquals(vs.name, "fixed_vert_lpf_spc") ||
           nameEquals(vs.name, "std_vert0_lph") ||
           nameEquals(vs.name, "std_vert1_lph") ||
           nameEquals(vs.name, "std_vert2_lph") ||
           nameEquals(vs.name, "std_vert0_lpf") ||
           nameEquals(vs.name, "std_vert1_lpf") ||
           nameEquals(vs.name, "std_vert2_lpf") ||
           nameEquals(vs.name, "upsample_vert_lph") ||
           nameEquals(vs.name, "asg_vert_lph") ||
           nameEquals(vs.name, "downsample_blur_vert_lph") ||
           nameEquals(vs.name, "downsample_blur_vert_lpf") ||
           nameEquals(vs.name, "variable_blur_vert_lph") ||
           nameEquals(vs.name, "variable_blur_vert_lpf");
}

inline bool decodeGenericPullerConfig(const uint8_t cfg[4], uint32_t &stride, uint32_t &attrFormat) {
    if (!cfg || cfg[0] > 8u || cfg[1] > 8u || cfg[3] > 1u) return false;
    if (cfg[2] == 0u) {
        stride = 48u;
        attrFormat = 31u; // Float4
        return true;
    }
    if (cfg[2] == 1u) {
        stride = cfg[3] ? 12u : 16u;
        attrFormat = 29u; // Float2
        return true;
    }
    return false;
}

inline uint32_t readU16LE(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8);
}

inline uint32_t readU32LE(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline bool mvpOrthographicZSafe(const uint8_t mvpBytes[64], bool &zBounded16Only) {
    zBounded16Only = false;
    if (!mvpBytes) return false;
    for (unsigned k = 0u; k < 16u; ++k) {
        if ((readU32LE(mvpBytes + k * 4u) & 0x7f800000u) == 0x7f800000u) return false;
    }
    const uint32_t c0w = readU32LE(mvpBytes + 12u) & 0x7fffffffu;
    const uint32_t c1w = readU32LE(mvpBytes + 28u) & 0x7fffffffu;
    const uint32_t c2x = readU32LE(mvpBytes + 32u) & 0x7fffffffu;
    const uint32_t c2y = readU32LE(mvpBytes + 36u) & 0x7fffffffu;
    const uint32_t c2w = readU32LE(mvpBytes + 44u) & 0x7fffffffu;
    const uint32_t c3w = readU32LE(mvpBytes + 60u);
    if ((c0w | c1w | c2x | c2y | c2w) != 0u) return false;
    if ((c3w & 0x80000000u) != 0u || (c3w & 0x7fffffffu) == 0u) return false;
    return true;
}

inline bool buildDisjointTriangleRuns(
    const GPU::Shader::Draw &d,
    const void *indexSnapshot,
    uint32_t minVertIndex,
    const uint8_t *vertSlice,
    uint32_t vertSliceBytes,
    uint32_t stride,
    uint32_t attrFormat,
    InplaceRunPlan &plan,
    InplaceGeomWorkspace &ws,
    bool allowVaryingZ = false,
    bool zBounded16Only = false,
    bool packedNonIndexed = false)
{
    plan.clear();
    if (!vertSlice || d.instances != 1u) return false;
    const bool isTriList = (d.primitive == 3u && d.count >= 6u && (d.count % 3u) == 0u && d.count / 3u <= MaxInplaceBatchPrims);
    const bool isTriStrip = (d.primitive == 4u && d.count >= 4u && d.count - 2u <= MaxInplaceBatchPrims);
    const bool isQuadStrip = (isTriStrip && d.count == 4u);
    if (!isTriList && !isTriStrip) return false;

    uint32_t compCount = 0u, elemBytes = 0u;
    bool isHalf = false;
    if (!supportedPlanarAttrFormat(attrFormat, compCount, elemBytes, isHalf)) return false;
    if (stride < elemBytes || stride > 2048u) return false;
    if (!packedNonIndexed && d.indexSize && (!indexSnapshot || (d.indexSize != 2u && d.indexSize != 4u))) return false;

    const uint32_t numPrims = isTriList ? (d.count / 3u) : (d.count - 2u);
    const uint8_t *idxBytes = static_cast<const uint8_t *>(indexSnapshot);
    uint32_t constZBits = 0u, constWBits = 0u;
    bool haveZ = false, haveW = false;
    uint32_t maxExp = 0u;

    for (uint32_t p = 0u; p < numPrims; ++p) {
        uint32_t cornerSrc[3] = {0u, 0u, 0u};
        if (isTriList) {
            cornerSrc[0] = p * 3u + 0u;
            cornerSrc[1] = p * 3u + 1u;
            cornerSrc[2] = p * 3u + 2u;
        } else if ((p & 1u) == 0u) {
            cornerSrc[0] = p; cornerSrc[1] = p + 1u; cornerSrc[2] = p + 2u;
        } else {
            cornerSrc[0] = p + 1u; cornerSrc[1] = p; cornerSrc[2] = p + 2u;
        }
        for (unsigned k = 0u; k < 3u; ++k) {
            uint64_t vertIdx = 0u;
            if (packedNonIndexed) {
                vertIdx = isTriList ? cornerSrc[k] : uint64_t(cornerSrc[k]);
            } else if (!d.indexSize) {
                vertIdx = uint64_t(d.start) + cornerSrc[k];
            } else {
                const uint32_t raw = d.indexSize == 2u
                    ? readU16LE(idxBytes + uint64_t(cornerSrc[k]) * 2u)
                    : readU32LE(idxBytes + uint64_t(cornerSrc[k]) * 4u);
                if (raw == (d.indexSize == 2u ? 0xffffu : 0xffffffffu)) return false;
                const int64_t signedVert = int64_t(raw) + int64_t(d.baseVertex);
                if (signedVert < 0) return false;
                vertIdx = uint64_t(signedVert);
            }
            if (vertIdx < minVertIndex) return false;
            const uint64_t relVert = vertIdx - minVertIndex;
            const uint64_t byteOff = relVert * stride;
            if (byteOff > vertSliceBytes || elemBytes > vertSliceBytes - byteOff) return false;
            const uint8_t *vp = vertSlice + byteOff;
            uint32_t xb = isHalf ? halfBitsToFloatBits(uint16_t(readU16LE(vp))) : normalizeZeroFloatBits(readU32LE(vp));
            uint32_t yb = isHalf ? halfBitsToFloatBits(uint16_t(readU16LE(vp + 2u))) : normalizeZeroFloatBits(readU32LE(vp + 4u));
            if (!isFiniteFloatBits(xb) || !isFiniteFloatBits(yb)) return false;
            if (compCount >= 3u) {
                const uint32_t zb = isHalf ? halfBitsToFloatBits(uint16_t(readU16LE(vp + 4u))) : normalizeZeroFloatBits(readU32LE(vp + 8u));
                if (!isFiniteFloatBits(zb)) return false;
                if (allowVaryingZ) {
                    if (zBounded16Only && (zb & 0x7fffffffu) > 0x41800000u) return false;
                } else {
                    if (!haveZ) { constZBits = zb; haveZ = true; }
                    else if (zb != constZBits) return false;
                }
            }
            if (compCount >= 4u) {
                const uint32_t wb = isHalf ? halfBitsToFloatBits(uint16_t(readU16LE(vp + 6u))) : normalizeZeroFloatBits(readU32LE(vp + 12u));
                if (!isFiniteFloatBits(wb) || (wb & 0x7fffffffu) == 0u) return false;
                if (!haveW) { constWBits = wb; haveW = true; }
                else if (wb != constWBits) return false;
            }
            ws.vXBits[p][k] = xb;
            ws.vYBits[p][k] = yb;
            const uint32_t ex = biasedExponent(xb);
            const uint32_t ey = biasedExponent(yb);
            if (ex > maxExp) maxExp = ex;
            if (ey > maxExp) maxExp = ey;
        }
    }

    for (uint32_t p = 0u; p < numPrims; ++p) {
        uint32_t minX = 0xffffffffu, maxX = 0u, minY = 0xffffffffu, maxY = 0u;
        for (unsigned k = 0u; k < 3u; ++k) {
            const uint32_t xb = ws.vXBits[p][k], yb = ws.vYBits[p][k];
            ws.vFX[p][k] = scaleToFixed28(xb, maxExp);
            ws.vFY[p][k] = scaleToFixed28(yb, maxExp);
            const uint32_t ox = floatOrderKey(xb);
            const uint32_t oy = floatOrderKey(yb);
            if (ox < minX) minX = ox;
            if (ox > maxX) maxX = ox;
            if (oy < minY) minY = oy;
            if (oy > maxY) maxY = oy;
        }
        ws.triMinOrdX[p] = minX;
        ws.triMaxOrdX[p] = maxX;
        ws.triMinOrdY[p] = minY;
        ws.triMaxOrdY[p] = maxY;
        const bool collapsed = ((ws.vXBits[p][0] == ws.vXBits[p][1] && ws.vYBits[p][0] == ws.vYBits[p][1]) ||
                                (ws.vXBits[p][1] == ws.vXBits[p][2] && ws.vYBits[p][1] == ws.vYBits[p][2]) ||
                                (ws.vXBits[p][0] == ws.vXBits[p][2] && ws.vYBits[p][0] == ws.vYBits[p][2]));
        ws.triZeroArea[p] = collapsed ? 1u : 0u;
    }

    auto isNonDegenerate = [&](uint32_t p) -> bool {
        return !ws.triZeroArea[p] &&
               orient2dSign(ws.vFX[p][0], ws.vFY[p][0], ws.vFX[p][1], ws.vFY[p][1], ws.vFX[p][2], ws.vFY[p][2]) != 0;
    };

    if (isQuadStrip) {
        const bool ok0 = isNonDegenerate(0u) || ws.triZeroArea[0u];
        const bool ok1 = isNonDegenerate(1u) || ws.triZeroArea[1u];
        if (ok0 && ok1 && (ws.triZeroArea[0u] || ws.triZeroArea[1u] || trianglesStrictlyInteriorDisjoint(0u, 1u, ws))) {
            plan.primitive = d.primitive;
            plan.drawCount = d.count;
            plan.numRuns = 1u;
            plan.totalPrims = 2u;
            plan.runCounts[0] = 2u;
            return true;
        }
        return false;
    }

    uint32_t runStart = 0u;
    uint32_t runLen = 0u;
    uint32_t numRuns = 0u;
    bool runHealthy = false;
    uint32_t numChunks = 0u;

    auto initChunkFromTri = [&](uint32_t cIdx, uint32_t t) {
        if (ws.triZeroArea[t]) {
            ws.chunkHasArea[cIdx] = 0u;
            ws.chunkMinOrdX[cIdx] = ws.chunkMaxOrdX[cIdx] = 0u;
            ws.chunkMinOrdY[cIdx] = ws.chunkMaxOrdY[cIdx] = 0u;
            return;
        }
        ws.chunkHasArea[cIdx] = 1u;
        ws.chunkMinOrdX[cIdx] = ws.triMinOrdX[t];
        ws.chunkMaxOrdX[cIdx] = ws.triMaxOrdX[t];
        ws.chunkMinOrdY[cIdx] = ws.triMinOrdY[t];
        ws.chunkMaxOrdY[cIdx] = ws.triMaxOrdY[t];
    };
    auto extendChunkWithTri = [&](uint32_t cIdx, uint32_t t) {
        if (ws.triZeroArea[t]) return;
        if (!ws.chunkHasArea[cIdx]) {
            initChunkFromTri(cIdx, t);
            return;
        }
        if (ws.triMinOrdX[t] < ws.chunkMinOrdX[cIdx]) ws.chunkMinOrdX[cIdx] = ws.triMinOrdX[t];
        if (ws.triMaxOrdX[t] > ws.chunkMaxOrdX[cIdx]) ws.chunkMaxOrdX[cIdx] = ws.triMaxOrdX[t];
        if (ws.triMinOrdY[t] < ws.chunkMinOrdY[cIdx]) ws.chunkMinOrdY[cIdx] = ws.triMinOrdY[t];
        if (ws.triMaxOrdY[t] > ws.chunkMaxOrdY[cIdx]) ws.chunkMaxOrdY[cIdx] = ws.triMaxOrdY[t];
    };

    for (uint32_t t = 0u; t < numPrims; ++t) {
        const bool tZero = (ws.triZeroArea[t] != 0u);
        const bool tOk = tZero || isNonDegenerate(t);
        if (runLen == 0u) {
            runStart = t;
            runLen = 1u;
            runHealthy = tOk;
            numChunks = 1u;
            initChunkFromTri(0u, t);
            continue;
        }
        bool disjoint = runHealthy && tOk;
        if (disjoint && !tZero) {
            for (uint32_t c = 0u; c < numChunks && disjoint; ++c) {
                if (!ws.chunkHasArea[c]) continue;
                if (ws.triMaxOrdX[t] <= ws.chunkMinOrdX[c] || ws.chunkMaxOrdX[c] <= ws.triMinOrdX[t] ||
                    ws.triMaxOrdY[t] <= ws.chunkMinOrdY[c] || ws.chunkMaxOrdY[c] <= ws.triMinOrdY[t]) {
                    continue;
                }
                const uint32_t cStart = runStart + (c << InplaceChunkShift);
                const uint32_t rem = (runStart + runLen) - cStart;
                const uint32_t cCount = rem < InplaceChunkPrims ? rem : InplaceChunkPrims;
                for (uint32_t u = cStart; u < cStart + cCount; ++u) {
                    if (ws.triZeroArea[u]) continue;
                    if (!trianglesStrictlyInteriorDisjoint(u, t, ws)) {
                        disjoint = false;
                        break;
                    }
                }
            }
        }
        if (disjoint) {
            const uint32_t chunkIdx = runLen >> InplaceChunkShift;
            if ((runLen & (InplaceChunkPrims - 1u)) == 0u) {
                numChunks = chunkIdx + 1u;
                initChunkFromTri(chunkIdx, t);
            } else {
                extendChunkWithTri(chunkIdx, t);
            }
            ++runLen;
        } else {
            plan.runCounts[numRuns++] = uint16_t(runLen);
            runStart = t;
            runLen = 1u;
            runHealthy = tOk;
            numChunks = 1u;
            initChunkFromTri(0u, t);
        }
    }
    if (runLen > 0u) {
        plan.runCounts[numRuns++] = uint16_t(runLen);
    }
    plan.primitive = d.primitive;
    plan.drawCount = d.count;
    plan.numRuns = numRuns;
    plan.totalPrims = numPrims;
    return true;
}

} // namespace Adreno
