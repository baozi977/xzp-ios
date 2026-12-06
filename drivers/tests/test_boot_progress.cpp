#include "SonyBootProgress.h"
#include <assert.h>
int main() {
    SonyBoot::ProgressRelay r;
    r.initialize(false);assert(!r.due(0,true,true,false,false));
    r.initialize(true);assert(!r.due(0,false,true,false,false));
    assert(r.due(0,true,true,false,false));
    assert(!r.due(249999999,true,true,false,false));
    assert(r.due(250000000,true,true,false,false));
    assert(!r.due(249999999,true,true,false,false));
    assert(r.due(500000000,true,true,false,false));
    // A queue head already owns the display before its producer fence signals.
    assert(!r.due(750000000,true,true,false,true));
    assert(!r.active());assert(!r.due(1000000000,true,true,false,false));
    r.initialize(true);assert(!r.due(0,true,false,false,false));
    assert(r.due(1000000000,true,true,false,false));
    assert(!r.due(1250000000,true,false,false,false));
    assert(r.due(1500000000,true,true,false,false));
    r.initialize(true);assert(!r.due(0,true,true,true,false));
    assert(!r.due(1000000000,true,true,false,false));
    r.initialize(true);r.retire();assert(!r.due(0,true,true,false,false));
}
