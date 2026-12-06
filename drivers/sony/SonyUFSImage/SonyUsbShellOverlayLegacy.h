// SPDX-License-Identifier: MIT
#pragma once

#include "VolatileImage.h"

namespace SonyUsbShellOverlayLegacy {
constexpr size_t blockSize = XZVolatileImage::blockBytes;
constexpr size_t recordSize = sizeof(uint64_t) + blockSize;
constexpr size_t headerSize = blockSize + 24;
constexpr uint64_t maxBlocks = 8192;

inline uint64_t littleEndian64(const uint8_t *bytes) {
    uint64_t value = 0;
    for (unsigned i = 0; i < sizeof(value); ++i)
        value |= static_cast<uint64_t>(bytes[i]) << (i * 8);
    return value;
}

// The payload contains the exact original block zero followed by APFSCOW1.
// Validate the entire record table before exposing any block to the disk stack.
inline uint32_t apply(XZVolatileImage &image, XZVolatileImage::BaseRead readBase,
                      uint8_t *scratch, uint64_t imageBytes, const uint8_t *payload,
                      size_t payloadBytes) {
    if (!readBase || !scratch || !payload || payloadBytes < headerSize ||
        !imageBytes || imageBytes % blockSize || image.usedBlocks())
        return 0;

    constexpr char magic[] = "APFSCOW1";
    const uint8_t *header = payload + blockSize;
    for (unsigned i = 0; i < sizeof(magic) - 1; ++i)
        if (header[i] != magic[i]) return 0;
    const uint64_t count = littleEndian64(header + 16);
    if (littleEndian64(header + 8) != imageBytes || !count || count > maxBlocks ||
        count > image.capacityBlocks() || payloadBytes != headerSize + count * recordSize)
        return 0;

    const uint8_t *records = payload + headerSize;
    uint64_t previous = 0;
    for (uint64_t i = 0; i < count; ++i) {
        const uint64_t block = littleEndian64(records + i * recordSize);
        if (block >= imageBytes / blockSize || (i ? block <= previous : block != 0))
            return 0;
        previous = block;
    }

    if (readBase(0, scratch, blockSize)) return 0;
    for (size_t i = 0; i < blockSize; ++i)
        if (scratch[i] != payload[i]) return 0;

    for (uint64_t i = 0; i < count; ++i) {
        const uint8_t *record = records + i * recordSize;
        if (image.write(littleEndian64(record), 1, record + sizeof(uint64_t)) != XZVolatileImage::ok)
            return 0;
    }
    return image.usedBlocks();
}
} // namespace SonyUsbShellOverlayLegacy
