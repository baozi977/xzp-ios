#include <assert.h>
#include "SonyWledSample.h"

struct bus {
    unsigned calls;
    unsigned failed;
};

static int read_sample(void *context, unsigned sid, unsigned address,
                       unsigned char *data, unsigned count)
{
    static const unsigned expected[] = {0xd846, 0xd808, 0xd946, 0xd957, 0xd967, 0xd977};
    struct bus *bus = context;
    unsigned i = bus->calls++;
    assert(i < 6 && sid == 3 && address == expected[i]);
    assert(count == (i < 3 ? 1u : 2u));
    if (bus->failed & (1u << i)) return -1;
    data[0] = i < 3 ? 0x80 : 0xff;
    if (count == 2) data[1] = 0xff;
    return 0;
}

int main(void)
{
    for (unsigned failed = 0; failed < 64; ++failed) {
        struct bus bus = {0, failed};
        SonyWledSample sample = sony_wled_sample(read_sample, &bus);
        assert(bus.calls == 6 && sample.valid == (63u ^ failed));
        for (unsigned i = 0; i < 3; ++i) {
            assert(sample.brightness[i] == ((failed & (8u << i)) ? 0u : 4095u));
        }
    }
    return 0;
}
