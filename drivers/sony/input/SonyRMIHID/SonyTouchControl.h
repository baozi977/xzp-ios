// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace SonyTouchControl {

struct SyntheticGesture {
    enum Kind : uint8_t { None = 0, Tap = 1, Swipe = 2 };
    Kind kind = None;
    uint16_t x0 = 0, y0 = 0;
    uint16_t x1 = 0, y1 = 0;
    uint16_t steps = 0;
    uint16_t stepMs = 0;
    uint16_t curStep = 0;
    uint8_t pressure = 64;
    uint8_t width = 8;
    uint8_t height = 8;
};

namespace Detail {

inline bool isSpace(char c) { return c == ' ' || c == '\t'; }

inline bool parseU32Token(const char *buf, size_t len, size_t &pos, uint32_t maxVal, uint32_t &out) {
    while (pos < len && isSpace(buf[pos])) ++pos;
    if (pos >= len || buf[pos] < '0' || buf[pos] > '9') return false;
    uint64_t val = 0;
    while (pos < len && buf[pos] >= '0' && buf[pos] <= '9') {
        val = val * 10ULL + uint64_t(buf[pos] - '0');
        if (val > maxVal) return false;
        ++pos;
    }
    if (pos < len && !isSpace(buf[pos])) return false;
    out = uint32_t(val);
    return true;
}

inline bool matchWord(const char *buf, size_t len, size_t &pos, const char *word) {
    while (pos < len && isSpace(buf[pos])) ++pos;
    size_t i = 0;
    while (word[i]) {
        if (pos + i >= len || buf[pos + i] != word[i]) return false;
        ++i;
    }
    if (pos + i < len && !isSpace(buf[pos + i])) return false;
    pos += i;
    return true;
}

} // namespace Detail

inline bool parseTouchControlCommand(const char *buf, size_t len, SyntheticGesture &out) {
    out = SyntheticGesture{};
    if (!buf || !len) return false;
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' ||
                       Detail::isSpace(buf[len - 1]) || buf[len - 1] == '\0')) {
        --len;
    }
    size_t pos = 0;
    if (Detail::matchWord(buf, len, pos, "tap")) {
        uint32_t x = 0, y = 0, hold = 0;
        if (!Detail::parseU32Token(buf, len, pos, 1080u, x) ||
            !Detail::parseU32Token(buf, len, pos, 1920u, y) ||
            !Detail::parseU32Token(buf, len, pos, 500u, hold) ||
            hold < 20u || pos != len) {
            return false;
        }
        out.kind = SyntheticGesture::Tap;
        out.x0 = out.x1 = uint16_t(x);
        out.y0 = out.y1 = uint16_t(y);
        out.steps = 1u;
        out.stepMs = uint16_t(hold);
        return true;
    }
    pos = 0;
    if (Detail::matchWord(buf, len, pos, "swipe")) {
        uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0, steps = 0, stepMs = 0;
        if (!Detail::parseU32Token(buf, len, pos, 1080u, x0) ||
            !Detail::parseU32Token(buf, len, pos, 1920u, y0) ||
            !Detail::parseU32Token(buf, len, pos, 1080u, x1) ||
            !Detail::parseU32Token(buf, len, pos, 1920u, y1) ||
            !Detail::parseU32Token(buf, len, pos, 120u, steps) ||
            !Detail::parseU32Token(buf, len, pos, 32u, stepMs) ||
            steps < 2u || stepMs < 8u || pos != len) {
            return false;
        }
        out.kind = SyntheticGesture::Swipe;
        out.x0 = uint16_t(x0);
        out.y0 = uint16_t(y0);
        out.x1 = uint16_t(x1);
        out.y1 = uint16_t(y1);
        out.steps = uint16_t(steps);
        out.stepMs = uint16_t(stepMs);
        return true;
    }
    return false;
}

inline void interpolateToSensor(
    const SyntheticGesture &g,
    uint16_t step,
    uint16_t maxX,
    uint16_t maxY,
    uint16_t &sx,
    uint16_t &sy)
{
    const uint32_t denom = g.steps > 1u ? (g.steps - 1u) : 1u;
    const uint32_t clamped = g.steps == 0u ? 0u : (step >= g.steps ? g.steps - 1u : step);
    const int64_t xPx = (g.steps <= 1u) ? int64_t(g.x0) :
        (int64_t(g.x0) + ((int64_t(g.x1) - int64_t(g.x0)) * int64_t(clamped)) / int64_t(denom));
    const int64_t yPx = (g.steps <= 1u) ? int64_t(g.y0) :
        (int64_t(g.y0) + ((int64_t(g.y1) - int64_t(g.y0)) * int64_t(clamped)) / int64_t(denom));
    const int64_t cx = xPx < 0 ? 0 : (xPx > 1080 ? 1080 : xPx);
    const int64_t cy = yPx < 0 ? 0 : (yPx > 1920 ? 1920 : yPx);
    sx = uint16_t((cx * int64_t(maxX)) / 1080);
    sy = uint16_t((cy * int64_t(maxY)) / 1920);
}

} // namespace SonyTouchControl
