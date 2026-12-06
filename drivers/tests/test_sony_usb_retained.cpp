#include "SonyUsbRetained.h"
#include <cassert>

struct Snapshot {
    uint32_t bcr = 0, gdsc = 0xa0222000, local = 1, fabric = 1, power = 0x22, pll = 1;
    unsigned phyReads = 0;
    uint32_t read(unsigned map, uint32_t offset) {
        if (map == 0) return offset == 0 ? bcr : offset == 4 ? gdsc : local;
        if (map < 3) return fabric;
        ++phyReads;
        return offset == 0x210 ? power : pll;
    }
};

int main()
{
    using SonyUsbRetained::ready;
    Snapshot s;
    assert(ready(s, false));
    s.bcr = 1;
    s.local = 0x80000001;
    assert(ready(s, true));
    s.power |= 1;
    s.pll = 0;
    assert(ready(s, true, false) && !ready(s, true));
    s.power &= ~1u;
    s.pll = 1;
    assert(!ready(s, false));
    s.bcr = 0;
    assert(!ready(s, false));
    assert(ready(s, false, true, false));
    s.local = 1;
    const auto prior = s.phyReads;
    s.fabric = 0x80000001;
    assert(!ready(s, false) && s.phyReads == prior);
    assert(!ready(s, false, true, false));
    s.fabric = 1;
    s.gdsc = 0xa0222001;
    assert(!ready(s, false) && s.phyReads == prior);
    s.gdsc = 0xa0222000;
    s.power |= 1;
    assert(!ready(s, false));
    s.power &= ~1u;
    s.pll = UINT32_MAX;
    assert(!ready(s, false));
    s.pll = 0;
    assert(!ready(s, false));
    s.pll = 1;
    assert(ready(s, false));
}
