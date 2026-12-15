#include "SonyDisplayCadence.h"
#include <cassert>
#include <cstdio>

static void feed(SonyDisplay::CadenceTracker &c, uint64_t &ns, uint64_t dtUs, uint32_t src = 1, uint32_t seq = 1) {
    ns += dtUs * 1000ULL;
    c.recordFrame(ns, src, seq);
}
int main() {
    using SonyDisplay::CadenceTracker;
    // 1. Steady 60 Hz
    {
        CadenceTracker c; uint64_t t = 1000000000ULL;
        for (uint32_t i = 1; i <= 60; ++i) feed(c, t, 16667, 10, i);
        auto s = c.flushWindow(true);
        assert(s.n == 60 && s.act == 59 && s.distinctFrames == 60);
        assert(s.fps10 >= 599 && s.fps10 <= 601 && s.realFps10 == s.fps10 && s.stalls == 0 && s.stallMaxUs == 0);
    }
    // 2. Steady 30 Hz
    {
        CadenceTracker c; uint64_t t = 1000000000ULL;
        for (uint32_t i = 1; i <= 30; ++i) feed(c, t, 33333, 20, i);
        auto s = c.flushWindow(true);
        assert(s.n == 30 && s.act == 29 && s.fps10 >= 299 && s.fps10 <= 301 && s.realFps10 == s.fps10 && s.stalls == 0);
    }
    // 3. Active + 350ms and 1200ms stalls
    {
        CadenceTracker c; uint64_t t = 1000000000ULL;
        uint32_t seq = 1;
        for (int i = 0; i < 10; ++i) feed(c, t, 16667, 30, seq++);
        feed(c, t, 350000, 30, seq++);
        for (int i = 0; i < 10; ++i) feed(c, t, 16667, 30, seq++);
        feed(c, t, 1200000, 30, seq++);
        auto s = c.flushWindow(true);
        assert(s.n == 22 && s.act == 19 && s.fps10 >= 599 && s.fps10 <= 601);
        assert(s.stalls == 2 && s.stallMaxUs == 1200000u && s.realFps10 > 0 && s.realFps10 < 150);
    }
    // 4. Idle >= 5000ms NOT counted as stall
    {
        CadenceTracker c; uint64_t t = 1000000000ULL;
        feed(c, t, 16667, 40, 1);
        feed(c, t, 5500000, 40, 2);
        feed(c, t, 16667, 40, 3);
        auto s = c.flushWindow(true);
        assert(s.n == 3 && s.act == 1 && s.stalls == 0 && s.stallMaxUs == 0);
    }
    // 5. Duplicate (sourceID, sequence) and hardReset
    {
        CadenceTracker c; uint64_t t = 1000000000ULL;
        feed(c, t, 16667, 50, 7);
        feed(c, t, 16667, 50, 7);
        feed(c, t, 16667, 50, 7);
        feed(c, t, 16667, 50, 8);
        auto s = c.flushWindow(false);
        assert(s.n == 4 && s.distinctFrames == 2);
        feed(c, t, 16667, 50, 8); // same id across soft reset -> not new distinct
        auto s2 = c.flushWindow(true);
        assert(s2.n == 1 && s2.distinctFrames == 0);
        feed(c, t, 16667, 50, 8); // after hardReset -> distinct again
        auto s3 = c.flushWindow(true);
        assert(s3.n == 1 && s3.distinctFrames == 1);
    }
    puts("ALL_RO175_CADENCE_HOST_TESTS_PASSED");
    return 0;
}
