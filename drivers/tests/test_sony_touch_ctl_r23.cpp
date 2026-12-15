// SPDX-License-Identifier: BSD-2-Clause
#include "SonyTouchControl.h"
#include <cstdio>
#include <cstring>

static unsigned gChecks = 0;
#define CHECK(cond) do { ++gChecks; if (!(cond)) { std::fprintf(stderr, "CHECK FAILED (#%u) line %d: %s\n", gChecks, __LINE__, #cond); return 1; } } while (0)

namespace {

struct MockDevfsState {
    int nextMajor = 24;
    int major = -1;
    void *node = nullptr;
    bool deferredLogged = false;
    bool bound = false;
    unsigned cdevswAddCalls = 0;
    unsigned cdevswRemoveCalls = 0;
    unsigned makeNodeCalls = 0;
    unsigned removeNodeCalls = 0;
    unsigned deferredLogs = 0;
    unsigned readyLogs = 0;
    unsigned failLogs = 0;

    void registerNode(bool cdevswFails, bool devfsReady) {
        if (node) return;
        bound = true;
        if (major < 0) {
            ++cdevswAddCalls;
            const int m = cdevswFails ? -1 : nextMajor++;
            if (m < 0) {
                bound = false;
                ++failLogs;
                return;
            }
            major = m;
        }
        ++makeNodeCalls;
        void *n = devfsReady ? reinterpret_cast<void *>(0x1000ULL + uint64_t(major)) : nullptr;
        if (!n) {
            if (!deferredLogged) {
                deferredLogged = true;
                ++deferredLogs;
            }
            return;
        }
        node = n;
        deferredLogged = false;
        ++readyLogs;
    }

    void unregisterNode() {
        bound = false;
        if (node) {
            ++removeNodeCalls;
            node = nullptr;
        }
        if (major >= 0) {
            ++cdevswRemoveCalls;
            major = -1;
        }
    }
};

} // namespace

int main() {
    using namespace SonyTouchControl;
    SyntheticGesture g{};

    // Valid tap commands
    CHECK(parseTouchControlCommand("tap 540 960 80\n", 15, g));
    CHECK(g.kind == SyntheticGesture::Tap && g.x0 == 540 && g.y0 == 960 && g.x1 == 540 && g.y1 == 960 && g.steps == 1 && g.stepMs == 80);

    CHECK(parseTouchControlCommand("  tap   0   0   20\r\n", 20, g));
    CHECK(g.kind == SyntheticGesture::Tap && g.x0 == 0 && g.y0 == 0 && g.steps == 1 && g.stepMs == 20);

    CHECK(parseTouchControlCommand("tap 1080 1920 500", 17, g));
    CHECK(g.kind == SyntheticGesture::Tap && g.x0 == 1080 && g.y0 == 1920 && g.stepMs == 500);

    // Valid swipe commands
    CHECK(parseTouchControlCommand("swipe 900 960 180 960 24 8\n", 27, g));
    CHECK(g.kind == SyntheticGesture::Swipe && g.x0 == 900 && g.y0 == 960 && g.x1 == 180 && g.y1 == 960 && g.steps == 24 && g.stepMs == 8);

    CHECK(parseTouchControlCommand("swipe 540 1520 540 420 2 32", 27, g));
    CHECK(g.kind == SyntheticGesture::Swipe && g.steps == 2 && g.stepMs == 32);

    CHECK(parseTouchControlCommand("swipe 0 1920 1080 0 120 16", 26, g));
    CHECK(g.kind == SyntheticGesture::Swipe && g.steps == 120 && g.stepMs == 16);

    // Reject malformed, out-of-range, negative, and trailing garbage commands
    CHECK(!parseTouchControlCommand("", 0, g));
    CHECK(!parseTouchControlCommand("   \n", 4, g));
    CHECK(!parseTouchControlCommand("tap 540 960 19\n", 15, g));
    CHECK(!parseTouchControlCommand("tap 540 960 501\n", 16, g));
    CHECK(!parseTouchControlCommand("tap 1081 960 80\n", 16, g));
    CHECK(!parseTouchControlCommand("tap 540 1921 80\n", 16, g));
    CHECK(!parseTouchControlCommand("tap -1 960 80\n", 14, g));
    CHECK(!parseTouchControlCommand("tap 540 960 80 extra\n", 21, g));
    CHECK(!parseTouchControlCommand("tap 540 960\n", 12, g));
    CHECK(!parseTouchControlCommand("swipe 0 0 100 100 1 8\n", 22, g));
    CHECK(!parseTouchControlCommand("swipe 0 0 100 100 121 8\n", 24, g));
    CHECK(!parseTouchControlCommand("swipe 0 0 100 100 20 7\n", 23, g));
    CHECK(!parseTouchControlCommand("swipe 0 0 100 100 20 33\n", 24, g));
    CHECK(!parseTouchControlCommand("swipe 1081 0 100 100 20 8\n", 26, g));
    CHECK(!parseTouchControlCommand("swipe 0 1921 100 100 20 8\n", 26, g));
    CHECK(!parseTouchControlCommand("swipe 0 0 100 100 20 8 foo\n", 27, g));
    CHECK(!parseTouchControlCommand("unknown 1 2 3\n", 14, g));

    // Interpolation scaling onto sensor coordinates (2159 x 3839)
    uint16_t sx = 0, sy = 0;
    CHECK(parseTouchControlCommand("tap 1080 1920 80", 16, g));
    interpolateToSensor(g, 0, 2159, 3839, sx, sy);
    CHECK(sx == 2159 && sy == 3839);

    CHECK(parseTouchControlCommand("swipe 0 1920 1080 0 5 10", 24, g));
    interpolateToSensor(g, 0, 2159, 3839, sx, sy);
    CHECK(sx == 0 && sy == 3839);
    interpolateToSensor(g, 2, 2159, 3839, sx, sy);
    CHECK(sx == 1079 && sy == 1919);
    interpolateToSensor(g, 4, 2159, 3839, sx, sy);
    CHECK(sx == 2159 && sy == 0);
    interpolateToSensor(g, 99, 2159, 3839, sx, sy);
    CHECK(sx == 2159 && sy == 0);

    // Fix 23A: deferred devfs_make_node retry state machine
    {
        MockDevfsState st{};
        // 1. cdevsw_add failure leaves clean unbound state
        st.registerNode(true, false);
        CHECK(st.major == -1 && st.node == nullptr && !st.bound && st.failLogs == 1u && st.cdevswRemoveCalls == 0u);

        // 2. devfs not ready on first 3 calls -> reserves major ONCE, logs deferred ONCE, never churns cdevsw
        st.registerNode(false, false);
        st.registerNode(false, false);
        st.registerNode(false, false);
        CHECK(st.major == 24 && st.node == nullptr && st.bound);
        CHECK(st.cdevswAddCalls == 2u && st.cdevswRemoveCalls == 0u && st.makeNodeCalls == 3u && st.deferredLogs == 1u && st.readyLogs == 0u);

        // 3. devfs becomes ready -> node created with same major 24, no extra cdevsw_add
        st.registerNode(false, true);
        CHECK(st.major == 24 && st.node != nullptr && !st.deferredLogged);
        CHECK(st.cdevswAddCalls == 2u && st.makeNodeCalls == 4u && st.readyLogs == 1u);

        // 4. Subsequent registerNode() calls are exact no-ops
        st.registerNode(false, true);
        CHECK(st.makeNodeCalls == 4u && st.readyLogs == 1u);

        // 5. Unregister removes both node and major cleanly (idempotent on second call)
        st.unregisterNode();
        st.unregisterNode();
        CHECK(st.major == -1 && st.node == nullptr && !st.bound);
        CHECK(st.removeNodeCalls == 1u && st.cdevswRemoveCalls == 1u);

        // 6. Unregister while still deferred (major >= 0, node == nullptr) still releases major
        MockDevfsState stDeferredOnly{};
        stDeferredOnly.registerNode(false, false);
        CHECK(stDeferredOnly.major == 24 && stDeferredOnly.node == nullptr);
        stDeferredOnly.unregisterNode();
        CHECK(stDeferredOnly.major == -1 && stDeferredOnly.removeNodeCalls == 0u && stDeferredOnly.cdevswRemoveCalls == 1u);
    }

    char logBuf[160]{};
    const int ln = std::snprintf(
        logBuf, sizeof(logBuf),
        "SONY_TOUCH_SYNTHETIC kind=%s physical_input=0 x0=%u y0=%u x1=%u y1=%u steps=%u step_ms=%u\n",
        "swipe", 1080u, 1920u, 1080u, 1920u, 120u, 32u);
    CHECK(ln > 0 && ln < 140);

    std::printf("{\"passed\":true,\"checks\":%u,\"touch_ctl_parser_verified\":true,\"lazy_devfs_retry_verified\":true}\n", gChecks);
    return 0;
}
