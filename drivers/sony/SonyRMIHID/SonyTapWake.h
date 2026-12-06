// SPDX-License-Identifier: GPL-2.0-only
// Blanked-only Tap-to-Wake state machine for Sony S3500 RMI4 HID.
// Emits Consumer Menu (Usage Page 0x0C, Usage 0x40) ONLY when display is blanked
// (DisplayVisible == false), with >= 500 ms debounce and zero button events while awake.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace SonyTapWake {

constexpr uint64_t DebounceNs = 500000000ULL;
constexpr uint64_t PulseHoldNs = 60000000ULL;
constexpr unsigned PulseHoldMs = 60;

// Consumer Control (0x0C / 0x01) -> Consumer Menu (0x09 / 0x40), 1-byte Input report.
constexpr uint8_t ReportDescriptor[] = {
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x01,
    0x09, 0x40, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
    0x75, 0x07, 0x95, 0x01, 0x81, 0x03, 0xc0
};

struct Action {
    bool forwardDigitizer = true;
    bool releaseDigitizerOnce = false;
    bool sendWakeReport = false;
    uint8_t wakeReportValue = 0;
    unsigned scheduleReleaseMs = 0;
};

class Machine {
    bool fPrevContact = false;
    bool fSuppressUntilLift = false;
    bool fWakeButtonDown = false;
    bool fHasWokenOnce = false;
    uint64_t fLastWakeNs = 0;
    uint64_t fWakeDownNs = 0;
    uint64_t fWakePulses = 0;
    uint64_t fWakeReleases = 0;
    uint64_t fDebouncedTaps = 0;

public:
    bool wakeButtonDown() const { return fWakeButtonDown; }
    bool suppressingDigitizer() const { return fSuppressUntilLift; }
    uint64_t wakePulses() const { return fWakePulses; }
    uint64_t wakeReleases() const { return fWakeReleases; }
    uint64_t debouncedTaps() const { return fDebouncedTaps; }

    Action onSample(bool displayBlanked, bool anyContact, bool digitizerHeld, uint64_t nowNs) {
        Action action{};
        if (!displayBlanked) {
            // Display is awake: NEVER emit a wake button press (wakeReportValue == 1).
            // Only finish releasing an in-flight wake pulse that started while blanked.
            if (fWakeButtonDown && (!anyContact || (nowNs >= fWakeDownNs && (nowNs - fWakeDownNs) >= PulseHoldNs))) {
                action.sendWakeReport = true;
                action.wakeReportValue = 0;
            }
            if (fSuppressUntilLift) {
                if (!anyContact) {
                    fSuppressUntilLift = false;
                    fPrevContact = false;
                } else {
                    fPrevContact = true;
                }
                action.forwardDigitizer = false;
                return action;
            }
            fPrevContact = anyContact;
            action.forwardDigitizer = true;
            return action;
        }

        // Display is blanked (DisplayVisible == false): suppress raw digitizer coordinates.
        action.forwardDigitizer = false;
        if (digitizerHeld) {
            action.releaseDigitizerOnce = true;
        }
        if (anyContact) {
            fSuppressUntilLift = true;
        }

        const bool risingTouch = anyContact && !fPrevContact;
        fPrevContact = anyContact;

        if (fWakeButtonDown) {
            if (!anyContact || (nowNs >= fWakeDownNs && (nowNs - fWakeDownNs) >= PulseHoldNs)) {
                action.sendWakeReport = true;
                action.wakeReportValue = 0;
            }
            return action;
        }

        if (risingTouch) {
            const bool cooldownOk = !fHasWokenOnce || (nowNs >= fLastWakeNs && (nowNs - fLastWakeNs) >= DebounceNs);
            if (cooldownOk) {
                action.sendWakeReport = true;
                action.wakeReportValue = 1;
                action.scheduleReleaseMs = PulseHoldMs;
            } else {
                ++fDebouncedTaps;
            }
        }
        return action;
    }

    Action onReleaseTimer() const {
        Action action{};
        action.forwardDigitizer = false;
        if (fWakeButtonDown) {
            action.sendWakeReport = true;
            action.wakeReportValue = 0;
        }
        return action;
    }

    void commitWakeReport(uint8_t value, bool delivered, uint64_t nowNs) {
        if (value == 1) {
            if (delivered) {
                fWakeButtonDown = true;
                fHasWokenOnce = true;
                fLastWakeNs = nowNs;
                fWakeDownNs = nowNs;
                ++fWakePulses;
            } else {
                fWakeButtonDown = false;
            }
        } else {
            if (delivered) {
                if (fWakeButtonDown) {
                    ++fWakeReleases;
                }
                fWakeButtonDown = false;
            } else {
                fWakeButtonDown = true;
            }
        }
    }

    bool onStopOrPowerOff() {
        fPrevContact = false;
        fSuppressUntilLift = false;
        const bool wasDown = fWakeButtonDown;
        fWakeButtonDown = false;
        if (wasDown) {
            ++fWakeReleases;
        }
        return wasDown;
    }
};

} // namespace SonyTapWake
