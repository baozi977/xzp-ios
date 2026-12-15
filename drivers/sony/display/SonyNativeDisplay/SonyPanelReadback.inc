#include <QcomSPMI.h>
#include "SonyWledSample.h"

static int sonyDisplayPmicRead(void *context, unsigned sid, unsigned address,
                              unsigned char *bytes, unsigned count)
{
    return static_cast<QcomSPMI *>(context)->transfer(sid, address, bytes, count, false);
}

static void sonyPanelReadback(const char *stage, UInt64 frame)
{
    auto *matching = IOService::serviceMatching("QcomSPMI");
    auto *services = matching ? IOService::getMatchingServices(matching) : nullptr;
    if (matching) matching->release();
    auto *service = services ? OSDynamicCast(QcomSPMI, services->getNextObject()) : nullptr;
    if (service) {
        SonyWledSample sample = sony_wled_sample(sonyDisplayPmicRead, service);
        IOLog("SONY_DISPLAY_WLED stage=%s frame=%llu valid=%x enable=%x fault=%x sink=%x brightness=%u,%u,%u writes=0\n",
              stage, frame, sample.valid, sample.enable, sample.fault, sample.sink,
              sample.brightness[0], sample.brightness[1], sample.brightness[2]);
    } else {
        IOLog("SONY_DISPLAY_WLED stage=%s frame=%llu valid=0 reason=provider-unavailable writes=0\n", stage, frame);
    }
    if (services) services->release();

    // Actual Sony controller ranges and offsets from msm8998-mdss.dtsi and
    // mdss_dsi_host.c. Sample after a completed PP transfer, with clocks retained.
    for (unsigned i = 0; i < 2; ++i) {
        auto *memory = IODeviceMemory::withRange(0x0c994000 + i * 0x2000, 0x400);
        auto *map = memory ? memory->map(kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        if (!map) {
            IOLog("SONY_DISPLAY_DSI stage=%s frame=%llu controller=%u valid=0\n", stage, frame, i);
            continue;
        }
        auto *registers = reinterpret_cast<volatile UInt32 *>(map->getVirtualAddress());
        UInt32 control = registers[0x004 / 4];
        UInt32 status = registers[0x008 / 4];
        UInt32 fifo = registers[0x00c / 4];
        UInt32 clocks = registers[0x11c / 4];
        __asm__ volatile("dmb oshld" ::: "memory");
        IOLog("SONY_DISPLAY_DSI stage=%s frame=%llu controller=%u valid=1 control=%x status=%x fifo=%x clocks=%x writes=0\n",
              stage, frame, i, control, status, fifo, clocks);
        map->release();
    }
}
