/* Check the emitted provider leases before the physical branch can run. */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define STATIC static
#define CONST const
#define VOID void
typedef bool BOOLEAN;
typedef char CHAR8;
typedef uint8_t UINT8;
typedef uint32_t UINT32;
typedef uint64_t UINT64;

static const char *nodes[3];
static size_t depth, gcc_count, usb_count, touch_count, tlmm_count, qup_count;
static uint32_t clocks[32];
static uint64_t ranges[32][3];
static size_t clock_bytes, range_bytes;

static void DtBegin(const char *name)
{
    assert(depth < sizeof(nodes) / sizeof(nodes[0]));
    nodes[depth++] = name;
    gcc_count += !strcmp(name, "gcc");
    usb_count += !strcmp(name, "usb@a800000");
    tlmm_count += !strcmp(name, "tlmm");
    qup_count += !strcmp(name, "qup5");
    if (!strcmp(name, "touchscreen")) {
        assert(depth == 2 && !strcmp(nodes[0], "qup5"));
        ++touch_count;
    }
}

static void DtEnd(void)
{
    assert(depth);
    --depth;
}

static void DtProp(const char *name, const void *data, size_t size)
{
    if (!strcmp(name, "ranges")) {
        assert(!depth && !range_bytes && size <= sizeof(ranges));
        memcpy(ranges, data, range_bytes = size);
    }
    if (!strcmp(name, "qcom,owned-clocks")) {
        assert(depth == 1 && !strcmp(nodes[0], "gcc") && !clock_bytes && size <= sizeof(clocks));
        memcpy(clocks, data, clock_bytes = size);
    }
}

static void DtString(const char *name, const char *str) { DtProp(name, str, strlen(str) + 1); }
static void DtU32(const char *name, uint32_t value) { DtProp(name, &value, sizeof(value)); }
static void DtU64(const char *name, uint64_t value) { DtProp(name, &value, sizeof(value)); }

#include "SonyTouchNativeTree.h"
#include "SonyUsbRetainedTree.h"

static void check(bool usb, bool touch)
{
    const uint64_t gic[] = {0, 0x17a00000, 0x100000};
    const uint32_t usb_clocks[] = {75, 0, 77, 0, 176, 0, 185, 0, 186, 0, 116, 0, 117, 0, 118, 0, 121, 0, 170, 0};
    const uint32_t touch_clocks[] = {37, 0, 46, 0};
    const size_t usb_clock_bytes = usb ? sizeof(usb_clocks) : 0;
    gcc_count = usb_count = touch_count = tlmm_count = qup_count = 0;
    clock_bytes = range_bytes = 0;
    if (usb)
        SonyUsbEmitRanges(gic, touch);
    else
        SonyTouchEmitArmIoRanges(gic);
    SonyTouchEmitGicProperties();
    if (touch)
        SonyTouchEmitProviders(!usb);
    if (usb)
        SonyUsbEmitProviders(1, 0x0fce, 0x7f18, touch);
    assert(!depth && gcc_count == 1 && usb_count == usb);
    assert(touch_count == touch && tlmm_count == touch && qup_count == touch);
    assert(clock_bytes == usb_clock_bytes + (touch ? sizeof(touch_clocks) : 0));
    if (usb)
        assert(!memcmp(clocks, usb_clocks, sizeof(usb_clocks)));
    if (touch)
        assert(!memcmp((const char *)clocks + usb_clock_bytes, touch_clocks, sizeof(touch_clocks)));
    assert(range_bytes == ((usb ? 22 : 2) + (touch ? 2 : 0)) * sizeof(ranges[0]));
    assert(!memcmp(ranges[0], gic, sizeof(gic)));
    assert(ranges[usb ? 4 : 1][0] == 0x00200000 && ranges[usb ? 4 : 1][1] == 0x00100000);
    if (touch) {
        size_t i = range_bytes / sizeof(ranges[0]) - 2;
        assert(ranges[i][0] == 0x03400000 && ranges[i][1] == 0x03400000 && ranges[i][2] == 0x00c00000);
        assert(ranges[i + 1][0] == 0x0c179000 && ranges[i + 1][1] == 0x0c179000 && ranges[i + 1][2] == 0x600);
    }
}

int main(void)
{
    (void)SonyGpuEmitProviders;
    check(true, false);
    check(false, true);
    check(true, true);
    return 0;
}
