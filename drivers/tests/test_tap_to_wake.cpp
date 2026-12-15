// SPDX-License-Identifier: GPL-2.0-only
// Host C++17 unit tests for SonyTapWake::Machine (blanked-only Tap-to-Wake).
#include "SonyTapWake.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

constexpr uint64_t MS(uint64_t ms) { return ms * 1000000ULL; }

struct EventLog {
    std::vector<uint8_t> wakeReports;
    unsigned forwardedFrames = 0;
    unsigned digitizerForceReleases = 0;
    bool hidAccepts = true;

    SonyTapWake::Action step(SonyTapWake::Machine &m, bool blanked, bool contact, bool held, uint64_t nowNs) {
        const auto a = m.onSample(blanked, contact, held, nowNs);
        if (a.sendWakeReport) {
            if (hidAccepts) {
                wakeReports.push_back(a.wakeReportValue);
            }
            m.commitWakeReport(a.wakeReportValue, hidAccepts, nowNs);
        }
        if (a.releaseDigitizerOnce) {
            ++digitizerForceReleases;
        }
        if (a.forwardDigitizer) {
            ++forwardedFrames;
        }
        return a;
    }

    void fireTimer(SonyTapWake::Machine &m, uint64_t nowNs) {
        const auto a = m.onReleaseTimer();
        assert(!a.forwardDigitizer);
        if (a.sendWakeReport) {
            if (hidAccepts) {
                wakeReports.push_back(a.wakeReportValue);
            }
            m.commitWakeReport(a.wakeReportValue, hidAccepts, nowNs);
        }
    }
};

void testDescriptorContract() {
    static_assert(sizeof(SonyTapWake::ReportDescriptor) == 25, "Expected 25-byte Consumer Menu report descriptor");
    assert(SonyTapWake::ReportDescriptor[0] == 0x05 && SonyTapWake::ReportDescriptor[1] == 0x0c);
    assert(SonyTapWake::ReportDescriptor[2] == 0x09 && SonyTapWake::ReportDescriptor[3] == 0x01);
    assert(SonyTapWake::ReportDescriptor[10] == 0x09 && SonyTapWake::ReportDescriptor[11] == 0x40);
    assert(SonyTapWake::ReportDescriptor[24] == 0xc0);
}

// 1. Awake (DisplayVisible == true): zero button events across taps, drags, multi-touch, holds.
void testAwakeZeroButtonEvents() {
    SonyTapWake::Machine m;
    EventLog log;
    uint64_t t = MS(1000);

    // Idle samples while awake
    for (int i = 0; i < 10; ++i, t += MS(1000)) {
        auto a = log.step(m, /*blanked=*/false, /*contact=*/false, /*held=*/false, t);
        assert(a.forwardDigitizer && !a.sendWakeReport && !a.releaseDigitizerOnce);
    }

    // 50 rapid taps & 120-frame drags while awake
    for (int gesture = 0; gesture < 50; ++gesture) {
        for (int frame = 0; frame < 20; ++frame, t += MS(8)) {
            auto a = log.step(m, /*blanked=*/false, /*contact=*/true, /*held=*/frame > 0, t);
            assert(a.forwardDigitizer && !a.sendWakeReport && !a.releaseDigitizerOnce);
        }
        auto up = log.step(m, /*blanked=*/false, /*contact=*/false, /*held=*/true, t);
        assert(up.forwardDigitizer && !up.sendWakeReport && !up.releaseDigitizerOnce);
        t += MS(25);
    }

    assert(log.wakeReports.empty());
    assert(m.wakePulses() == 0 && m.wakeReleases() == 0 && m.debouncedTaps() == 0);
    assert(!m.wakeButtonDown() && !m.suppressingDigitizer());
    assert(log.forwardedFrames == 10 + 50 * 21);
}

// 2. Blanked single tap -> single Consumer Menu press (1) + timer release (0), raw digitizer suppressed.
void testBlankedSingleTapWake() {
    SonyTapWake::Machine m;
    EventLog log;

    // Touch-down at t = 10,000 ms while blanked
    auto down = log.step(m, /*blanked=*/true, /*contact=*/true, /*held=*/false, MS(10000));
    assert(!down.forwardDigitizer);
    assert(down.sendWakeReport && down.wakeReportValue == 1);
    assert(down.scheduleReleaseMs == SonyTapWake::PulseHoldMs);
    assert(m.wakeButtonDown() && m.wakePulses() == 1);

    // Dragging for 40 ms while still blanked: suppressed, no duplicate press
    for (uint64_t dt = 8; dt <= 40; dt += 8) {
        auto drag = log.step(m, /*blanked=*/true, /*contact=*/true, /*held=*/false, MS(10000 + dt));
        assert(!drag.forwardDigitizer && !drag.sendWakeReport);
    }

    // Release timer fires at +60 ms -> sends 0
    log.fireTimer(m, MS(10060));
    assert(!m.wakeButtonDown() && m.wakeReleases() == 1);
    assert((log.wakeReports == std::vector<uint8_t>{1, 0}));
    assert(log.forwardedFrames == 0);
}

// 3. Debounce >= 500 ms: rapid multi-taps while blanked emit 1 wake; tap at +500 ms emits 2nd wake.
void testBlankedDebounce500ms() {
    SonyTapWake::Machine m;
    EventLog log;

    // First tap at t = 2000 ms
    log.step(m, true, true, false, MS(2000));
    log.step(m, true, false, false, MS(2030)); // finger lift releases wake button early & cleanly
    assert(!m.wakeButtonDown());
    assert((log.wakeReports == std::vector<uint8_t>{1, 0}));

    // Rapid bounce taps at +100 ms, +250 ms, +499 ms (< 500 ms cooldown) -> all debounced!
    for (uint64_t tapMs : {2100ULL, 2250ULL, 2499ULL}) {
        auto bounce = log.step(m, true, true, false, MS(tapMs));
        assert(!bounce.sendWakeReport && !bounce.forwardDigitizer);
        log.step(m, true, false, false, MS(tapMs + 15));
    }
    assert(m.wakePulses() == 1 && m.debouncedTaps() == 3);
    assert((log.wakeReports == std::vector<uint8_t>{1, 0}));

    // Tap at exact boundary t = 2500 ms (2500 - 2000 == 500 ms >= 500 ms) while still blanked -> wakes again!
    auto second = log.step(m, true, true, false, MS(2500));
    assert(second.sendWakeReport && second.wakeReportValue == 1 && !second.forwardDigitizer);
    log.fireTimer(m, MS(2560));
    log.step(m, true, false, false, MS(2580));
    assert(m.wakePulses() == 2 && m.wakeReleases() == 2 && m.debouncedTaps() == 3);
    assert((log.wakeReports == std::vector<uint8_t>{1, 0, 1, 0}));
}

// 4. Blanked touch wakes display mid-hold: suppresses raw drag until finger lifts, then normal digitizer resumes.
void testWakeTransitionMidHoldSuppressesStrayDrag() {
    SonyTapWake::Machine m;
    EventLog log;

    // Tap down while blanked at t = 5000 ms
    log.step(m, /*blanked=*/true, /*contact=*/true, /*held=*/false, MS(5000));
    assert(m.suppressingDigitizer() && m.wakeButtonDown());

    // Display wakes at t = 5030 ms while finger is STILL held & moving
    auto midHold1 = log.step(m, /*blanked=*/false, /*contact=*/true, /*held=*/false, MS(5030));
    assert(!midHold1.forwardDigitizer && !midHold1.sendWakeReport);
    assert(m.suppressingDigitizer() && m.wakeButtonDown());

    // Wake pulse timer completes at t = 5060 ms while display is now awake
    log.fireTimer(m, MS(5060));
    assert(!m.wakeButtonDown());
    assert((log.wakeReports == std::vector<uint8_t>{1, 0}));

    // User continues dragging the same waking finger at t = 5080 ms -> STILL suppressed
    auto midHold2 = log.step(m, /*blanked=*/false, /*contact=*/true, /*held=*/false, MS(5080));
    assert(!midHold2.forwardDigitizer && !midHold2.sendWakeReport);
    assert(m.suppressingDigitizer());

    // User lifts the waking finger at t = 5100 ms -> suppression clears cleanly!
    auto lift = log.step(m, /*blanked=*/false, /*contact=*/false, /*held=*/false, MS(5100));
    assert(!lift.forwardDigitizer && !lift.sendWakeReport);
    assert(!m.suppressingDigitizer());
    assert(log.forwardedFrames == 0);

    // Subsequent awake swipe at t = 5150 ms -> 100% forwarded, 0 wake button events!
    auto swipe1 = log.step(m, /*blanked=*/false, /*contact=*/true, /*held=*/false, MS(5150));
    auto swipe2 = log.step(m, /*blanked=*/false, /*contact=*/true, /*held=*/true, MS(5158));
    auto swipeUp = log.step(m, /*blanked=*/false, /*contact=*/false, /*held=*/true, MS(5166));
    assert(swipe1.forwardDigitizer && swipe2.forwardDigitizer && swipeUp.forwardDigitizer);
    assert(log.forwardedFrames == 3);
    assert((log.wakeReports == std::vector<uint8_t>{1, 0}));
}

// 5. Screen blanks while an awake finger is held: releases digitizer once and does NOT immediately re-wake!
void testScreenBlanksMidAwakeTouch() {
    SonyTapWake::Machine m;
    EventLog log;

    // Finger touches down while awake
    log.step(m, /*blanked=*/false, /*contact=*/true, /*held=*/false, MS(8000));
    assert(log.forwardedFrames == 1 && log.wakeReports.empty());

    // Screen blanks while finger is still held on glass
    auto blankedMidHold = log.step(m, /*blanked=*/true, /*contact=*/true, /*held=*/true, MS(8050));
    assert(!blankedMidHold.forwardDigitizer);
    assert(blankedMidHold.releaseDigitizerOnce);
    assert(!blankedMidHold.sendWakeReport); // Held pre-blank contact is not a new rising tap!

    // User lifts finger while blanked
    log.step(m, /*blanked=*/true, /*contact=*/false, /*held=*/false, MS(8100));
    assert(log.wakeReports.empty());

    // Now user taps blanked screen -> wakes cleanly!
    auto wakeTap = log.step(m, /*blanked=*/true, /*contact=*/true, /*held=*/false, MS(8200));
    assert(wakeTap.sendWakeReport && wakeTap.wakeReportValue == 1);
    log.fireTimer(m, MS(8260));
    assert((log.wakeReports == std::vector<uint8_t>{1, 0}));
    assert(log.digitizerForceReleases == 1);
}

// 6. Early boot timestamp (< 500 ms), non-monotonic clock guard, HID retry, and stop/power-off release.
void testEdgeCasesAndTeardown() {
    // Early boot tap at t = 50 ms (< 500 ms) must still wake on first blanked tap
    {
        SonyTapWake::Machine m;
        EventLog log;
        auto first = log.step(m, true, true, false, MS(50));
        assert(first.sendWakeReport && first.wakeReportValue == 1);
        // Stop/power-off while wake button is down forces immediate release
        assert(m.onStopOrPowerOff());
        assert(!m.wakeButtonDown() && !m.suppressingDigitizer());
        assert(!m.onStopOrPowerOff());
    }

    // Transient HID report rejection rollback + release retry
    {
        SonyTapWake::Machine m;
        EventLog log;
        log.hidAccepts = false;
        auto failedPress = log.step(m, true, true, false, MS(1000));
        assert(failedPress.sendWakeReport && failedPress.wakeReportValue == 1);
        assert(!m.wakeButtonDown() && m.wakePulses() == 0); // Rolled back cleanly!

        log.step(m, true, false, false, MS(1020));
        log.hidAccepts = true;
        auto retryPress = log.step(m, true, true, false, MS(1040));
        assert(retryPress.sendWakeReport && retryPress.wakeReportValue == 1);
        assert(m.wakeButtonDown() && m.wakePulses() == 1);

        // Transient failure on release keeps wakeButtonDown=true until retry succeeds
        log.hidAccepts = false;
        log.fireTimer(m, MS(1100));
        assert(m.wakeButtonDown() && m.wakeReleases() == 0);

        log.hidAccepts = true;
        log.fireTimer(m, MS(1120));
        assert(!m.wakeButtonDown() && m.wakeReleases() == 1);
        assert((log.wakeReports == std::vector<uint8_t>{1, 0}));

        // Non-monotonic timestamp (< lastWakeNs) fails closed during debounce check
        log.step(m, true, false, false, MS(1130));
        auto backwardClock = log.step(m, true, true, false, MS(500));
        assert(!backwardClock.sendWakeReport && m.debouncedTaps() == 1);
    }
}

} // namespace

int main() {
    testDescriptorContract();
    testAwakeZeroButtonEvents();
    testBlankedSingleTapWake();
    testBlankedDebounce500ms();
    testWakeTransitionMidHoldSuppressesStrayDrag();
    testScreenBlanksMidAwakeTouch();
    testEdgeCasesAndTeardown();
    std::printf("PASS: test_tap_to_wake (all 6 test suites verified, 0 spurious awake button events)\n");
    return 0;
}
