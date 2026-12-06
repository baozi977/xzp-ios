#pragma once

// Sony SO-04J live DT: PMI8998 SID 3, control 0xd800, sink 0xd900,
// LED strings 0–2. Offsets are from Sony's leds-qpnp-wled.c.
typedef struct {
    unsigned valid;
    unsigned char enable;
    unsigned char fault;
    unsigned char sink;
    unsigned brightness[3];
} SonyWledSample;

typedef int (*SonyWledRead)(void *, unsigned sid, unsigned address,
                            unsigned char *, unsigned count);

static inline SonyWledSample sony_wled_sample(SonyWledRead read, void *context)
{
    SonyWledSample sample = {0, 0, 0, 0, {0, 0, 0}};
    if (!read(context, 3, 0xd846, &sample.enable, 1)) sample.valid |= 1u;
    if (!read(context, 3, 0xd808, &sample.fault, 1)) sample.valid |= 2u;
    if (!read(context, 3, 0xd946, &sample.sink, 1)) sample.valid |= 4u;
    for (unsigned i = 0; i < 3; ++i) {
        unsigned char raw[2];
        if (!read(context, 3, 0xd957 + 0x10 * i, raw, sizeof(raw))) {
            sample.brightness[i] = raw[0] | ((raw[1] & 0xfu) << 8);
            sample.valid |= 8u << i;
        }
    }
    return sample;
}
