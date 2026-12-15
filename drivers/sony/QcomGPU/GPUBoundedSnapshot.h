// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>
#include <string.h>
#include "GPUNativeProtocol.h"

namespace GPU {
namespace Native {

inline uint32_t computeBoundedShmemCopyBytes(
    const void *data,
    uint64_t rawLength,
    uint32_t dispatchBytes,
    uint32_t drawBytes)
{
    uint32_t bounded = rawLength < MaxShmemBytes ? uint32_t(rawLength) : MaxShmemBytes;
    if (!data || bounded < sizeof(CommandHeader)) return bounded;
    CommandHeader hdr{};
    memcpy(&hdr, data, sizeof(hdr));
    const bool verOk = hdr.version == CommandVersion ||
                       hdr.version == BatchCommandVersion ||
                       hdr.version == RenderPassCommandVersion;
    if (hdr.magic != CommandMagic || !verOk || !hdr.count || hdr.count > MaxCommands) {
        return bounded;
    }
    const uint32_t commandsOffset = commandOffset(hdr.responsibleTaskCount, hdr.version);
    const uint64_t cmdsEnd = uint64_t(commandsOffset) + uint64_t(hdr.count) * sizeof(Command);
    if (!commandsOffset || cmdsEnd > bounded) return bounded;
    uint64_t needed = cmdsEnd;
    const uint8_t *raw = static_cast<const uint8_t *>(data);
    for (uint32_t i = 0; i < hdr.count; ++i) {
        Command cmd{};
        memcpy(&cmd, raw + commandsOffset + uint64_t(i) * sizeof(Command), sizeof(cmd));
        if (cmd.opcode == ShaderDispatch || cmd.opcode == ShaderDraw) {
            const uint32_t minPayload = (cmd.opcode == ShaderDispatch) ? dispatchBytes : drawBytes;
            const uint64_t ext = cmd.bytes > minPayload ? cmd.bytes : minPayload;
            if (cmd.offset > bounded || ext > bounded - cmd.offset) return bounded;
            const uint64_t end = cmd.offset + ext;
            if (end > needed) needed = end;
        }
    }
    const uint64_t aligned = (needed + 63ULL) & ~63ULL;
    return aligned < bounded ? uint32_t(aligned) : bounded;
}

} // namespace Native
} // namespace GPU
