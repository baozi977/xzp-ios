// Single-producer native callback / single-consumer output queue.
// No console I/O or allocation occurs in the event callback.
#include <pthread.h>
#include <unistd.h>

namespace SonyHIDTrace {
struct Finger { uint64_t identity, mask; int touch, range; double x, y; };
struct Record {
    uint64_t sender, ticks, observed, mask;
    unsigned type, number, digitizer, childCount;
    int touch, range, integrated, page, usage, down;
    double x, y;
    Finger children[10];
};
constexpr unsigned Capacity = 4096;
static Record records[Capacity];
static unsigned produced, consumed, dropped, finished, allEvents;
static pthread_t writer;

static void print(const Record &r)
{
    printf("SONY_HID_EVENT number=%u type=%u sender=%llx ticks=%llu observed_ticks=%llu page=%x usage=%x down=%d\n",
        r.number, r.type, (unsigned long long)r.sender, (unsigned long long)r.ticks,
        (unsigned long long)r.observed, r.page, r.usage, r.down);
    if (r.type != 11) return;
    printf("SONY_TOUCH_USER_EVENT number=%u sender=%llx ticks=%llu observed_ticks=%llu mask=%llx touch=%d\n",
        r.digitizer, (unsigned long long)r.sender, (unsigned long long)r.ticks,
        (unsigned long long)r.observed, (unsigned long long)r.mask, r.touch);
    printf("SONY_TOUCH_USER_POSITION number=%u sender=%llx integrated=%d range=%d x=%.6f y=%.6f\n",
        r.digitizer, (unsigned long long)r.sender, r.integrated, r.range, r.x, r.y);
    for (unsigned i=0; i<r.childCount; ++i) {
        const auto &f = r.children[i];
        printf("SONY_TOUCH_USER_FINGER number=%u child=%u identity=%llu mask=%llx touch=%d range=%d x=%.6f y=%.6f\n",
            r.digitizer, i, (unsigned long long)f.identity, (unsigned long long)f.mask,
            f.touch, f.range, f.x, f.y);
    }
}

static void *output(void *)
{
    for (;;) {
        unsigned tail = __atomic_load_n(&consumed, __ATOMIC_RELAXED);
        unsigned head = __atomic_load_n(&produced, __ATOMIC_ACQUIRE);
        if (tail != head) {
            Record record = records[tail % Capacity];
            __atomic_store_n(&consumed, tail+1, __ATOMIC_RELEASE);
            print(record);
        } else if (__atomic_load_n(&finished, __ATOMIC_ACQUIRE)) break;
        else usleep(1000);
    }
    return nullptr;
}

static void observe(void *, void *, void *, HidEvent event)
{
    Record r{};
    r.observed = mach_absolute_time();
    r.type = IOHIDEventGetType(event);
    r.number = ++allEvents;
    r.sender = IOHIDEventGetSenderID(event);
    r.ticks = IOHIDEventGetTimeStamp(event);
    r.down = -1;
    if (r.type == 3) { // Native Keyboard includes consumer/system usages.
        r.page = IOHIDEventGetIntegerValue(event, 0x30000);
        r.usage = IOHIDEventGetIntegerValue(event, 0x30001);
        r.down = IOHIDEventGetIntegerValue(event, 0x30002);
    }
    if (r.type == 11) {
        r.digitizer = ++events;
        r.mask = IOHIDEventGetIntegerValue(event, 720903);
        r.touch = IOHIDEventGetIntegerValue(event, 720905);
        r.range = IOHIDEventGetIntegerValue(event, 720904);
        r.integrated = IOHIDEventGetIntegerValue(event, 720921);
        r.x = IOHIDEventGetFloatValue(event, 720896);
        r.y = IOHIDEventGetFloatValue(event, 720897);
        CFArrayRef children = IOHIDEventGetChildren(event);
        for (CFIndex i=0; children && i<CFArrayGetCount(children) && r.childCount<10; ++i) {
            HidEvent child = CFArrayGetValueAtIndex(children, i);
            if (IOHIDEventGetType(child) != 11) continue;
            auto &f = r.children[r.childCount++];
            f.identity = IOHIDEventGetIntegerValue(child, 720901);
            f.mask = IOHIDEventGetIntegerValue(child, 720903);
            f.touch = IOHIDEventGetIntegerValue(child, 720905);
            f.range = IOHIDEventGetIntegerValue(child, 720904);
            f.x = IOHIDEventGetFloatValue(child, 720896);
            f.y = IOHIDEventGetFloatValue(child, 720897);
        }
    }
    unsigned head = __atomic_load_n(&produced, __ATOMIC_RELAXED);
    if (head-__atomic_load_n(&consumed, __ATOMIC_ACQUIRE) == Capacity) { ++dropped; return; }
    records[head % Capacity] = r;
    __atomic_store_n(&produced, head+1, __ATOMIC_RELEASE);
}
}
