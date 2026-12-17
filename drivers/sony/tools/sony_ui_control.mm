// Native iOS policy diagnostics and explicit developer UI actions.
// Synthetic actions always identify physical_input=0.
#import <Foundation/Foundation.h>
#include <IOKitUser.h>
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <mach/mach_time.h>
#include <signal.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <initializer_list>

extern "C" {
using EventClient = const void *;
using Event = const void *;
EventClient IOHIDEventSystemClientCreateWithType(CFAllocatorRef, int, CFDictionaryRef);
CFTypeRef IOHIDEventSystemClientCopyProperty(EventClient, CFStringRef);
Event IOHIDEventCreateKeyboardEvent(CFAllocatorRef, uint64_t, uint32_t, uint32_t, boolean_t, uint32_t);
void IOHIDEventSetTimeStamp(Event, uint64_t);
void IOHIDEventSystemClientDispatchEvent(EventClient, Event);
kern_return_t IOPMAssertionDeclareUserActivity(CFStringRef, uint32_t, uint32_t *);
kern_return_t IOPMAssertionCreateWithName(CFStringRef, uint32_t, CFStringRef, uint32_t *);
kern_return_t IOPMAssertionRelease(uint32_t);
}

static void describe(const char *tag, id object)
{
    NSString *value = object ? [object description] : @"<unavailable>";
    if (value.length > 8192) value = [[value substringToIndex:8192] stringByAppendingString:@" <truncated>"];
    value = [[value stringByReplacingOccurrencesOfString:@"\r" withString:@" "]
                   stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
    printf("SONY_UI_%s %s\n", tag, value.UTF8String ?: "<not-utf8>");
}

static bool signature(Class cls, SEL selector, const char *encoding, bool factory = false)
{
    Method method = factory ? class_getClassMethod(cls, selector) : class_getInstanceMethod(cls, selector);
    if (!method || strcmp(method_getTypeEncoding(method), encoding)) {
        printf("SONY_UI_ABI_UNAVAILABLE class=%s selector=%s expected=%s actual=%s\n",
               cls ? class_getName(cls) : "nil", sel_getName(selector), encoding,
               method ? method_getTypeEncoding(method) : "missing");
        return false;
    }
    return true;
}

static id backlight()
{
    if (!dlopen("/System/Library/PrivateFrameworks/BacklightServices.framework/BacklightServices", RTLD_LAZY)) return nil;
    Class cls = NSClassFromString(@"BLSBacklight");
    SEL shared = sel_registerName("sharedBacklight");
    if (!signature(cls, shared, "@16@0:8", true)) return nil;
    return reinterpret_cast<id (*)(id, SEL)>(objc_msgSend)(cls, shared);
}

static void backlightState()
{
    id light = backlight();
    if (!light) return;
    describe("BACKLIGHT", light);
    for (const char *name : {"backlightState", "flipbookState"}) {
        SEL selector = sel_registerName(name);
        if (signature([light class], selector, "q16@0:8"))
            printf("SONY_UI_BACKLIGHT_VALUE key=%s value=%lld\n", name,
                   reinterpret_cast<long long (*)(id, SEL)>(objc_msgSend)(light, selector));
    }
}

static id request(long long activity, long long source)
{
    Class cls = NSClassFromString(@"BLSBacklightChangeRequest");
    SEL initializer = sel_registerName("initWithRequestedActivityState:explanation:timestamp:sourceEvent:sourceEventMetadata:");
    if (!signature(cls, initializer, "@56@0:8q16@24Q32q40@48")) return nil;
    return reinterpret_cast<id (*)(id, SEL, long long, id, uint64_t, long long, id)>(objc_msgSend)(
        [cls alloc], initializer, activity, @"Sony explicit developer UI request", mach_continuous_time(), source, nil);
}

static int state()
{
    EventClient client = IOHIDEventSystemClientCreateWithType(kCFAllocatorDefault, 0, nullptr);
    if (client) {
        for (NSString *key in @[@"ActivityState", @"SessionFilterDebug", @"HIDDebug", @"ClientRecords", @"ServiceRecords"]) {
            CFTypeRef value = IOHIDEventSystemClientCopyProperty(client, (__bridge CFStringRef)key);
            printf("SONY_UI_HID_KEY %s\n", key.UTF8String);
            describe("HID_PROPERTY", (__bridge id)value);
            if (value) CFRelease(value);
        }
        CFRelease(client);
    } else puts("SONY_UI_HID_ADMIN_UNAVAILABLE");
    backlightState();
    return client ? 0 : 1;
}

static int delivery()
{
    if (!dlopen("/System/Library/PrivateFrameworks/BackBoardServices.framework/BackBoardServices", RTLD_LAZY)) return 1;
    Class cls = NSClassFromString(@"BKSHIDEventDeliveryManager");
    SEL shared = sel_registerName("sharedInstance"), graph = sel_registerName("deliveryGraphDescription");
    if (!signature(cls, shared, "@16@0:8", true) || !signature(cls, graph, "@16@0:8")) return 1;
    auto send = reinterpret_cast<id (*)(id, SEL)>(objc_msgSend);
    describe("DELIVERY_GRAPH", send(send(cls, shared), graph));
    return 0;
}

static int wake()
{
    uint32_t assertion = 0;
    kern_return_t result = IOPMAssertionDeclareUserActivity(CFSTR("Sony explicit developer wake"), 0, &assertion);
    printf("SONY_UI_WAKE result=%x assertion=%u source=native-IOPM-user-activity physical_input=0\n", result, assertion);
    backlightState();
    return result ? 1 : 0;
}

static int home()
{
    EventClient client = IOHIDEventSystemClientCreateWithType(kCFAllocatorDefault, 0, nullptr);
    if (!client) return 1;
    Event down = IOHIDEventCreateKeyboardEvent(kCFAllocatorDefault, mach_absolute_time(), 12, 0x40, true, 0);
    Event up = IOHIDEventCreateKeyboardEvent(kCFAllocatorDefault, mach_absolute_time(), 12, 0x40, false, 0);
    if (!down || !up) {
        if (down) CFRelease(down);
        if (up) CFRelease(up);
        CFRelease(client);
        return 1;
    }
    puts("SONY_UI_HOME_BEGIN source=software-consumer-menu physical_input=0");
    IOHIDEventSystemClientDispatchEvent(client, down);
    usleep(100000);
    IOHIDEventSetTimeStamp(up, mach_absolute_time());
    IOHIDEventSystemClientDispatchEvent(client, up);
    CFRelease(down);
    CFRelease(up);
    CFRelease(client);
    puts("SONY_UI_HOME_END submitted=1 delivery_and_UI_response_not_assumed=1 physical_input=0");
    return 0;
}

static bool number(const char *text, unsigned long maximum, unsigned long &value)
{
    if (!*text || *text < '0' || *text > '9') return false;
    char *end = nullptr;
    value = strtoul(text, &end, 10);
    return !*end && value <= maximum;
}

int main(int argc, const char **argv)
{
    @autoreleasepool { @try {
        setvbuf(stdout, nullptr, _IOLBF, 0);
        alarm(20);
        if (argc == 2 && !strcmp(argv[1], "state")) return state();
        if (argc == 2 && !strcmp(argv[1], "delivery")) return delivery();
        if (argc == 2 && !strcmp(argv[1], "describe-bls")) {
            if (!backlight()) return 1;
            for (unsigned i = 0; i < 8; ++i) {
                printf("SONY_UI_BLS_DESCRIPTION activity=%u\n", i);
                describe("BLS_REQUEST", request(i, 0));
            }
            return 0;
        }
        if (geteuid()) return 3;
        if (argc == 2 && !strcmp(argv[1], "wake")) return wake();
        if (argc == 2 && !strcmp(argv[1], "home")) return home();
        if (argc == 2 && !strcmp(argv[1], "return")) {
            int value = 1;
            int result = sysctlbyname("debug.sony_loader_return", nullptr, nullptr, &value, sizeof(value));
            printf("SONY_UI_RETURN requested=%u status=%d\n", !result, result);
            return result ? 1 : 0;
        }
        unsigned long first = 0, second = 0;
        if (argc == 3 && !strcmp(argv[1], "hold") && number(argv[2], 300, first) && first) {
            alarm(unsigned(first) + 10);
            uint32_t assertion = 0;
            kern_return_t result = IOPMAssertionCreateWithName(CFSTR("PreventUserIdleDisplaySleep"), 255,
                CFSTR("Sony bounded native idle-policy diagnostic"), &assertion);
            printf("SONY_UI_HOLD result=%x assertion=%u seconds=%lu source=software-policy-diagnostic physical_input=0\n",
                   result, assertion, first);
            if (result) return 1;
            const CFAbsoluteTime until = CFAbsoluteTimeGetCurrent() + first;
            while (CFAbsoluteTimeGetCurrent() < until) {
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.25, false);
                usleep(10000);
            }
            result = IOPMAssertionRelease(assertion);
            printf("SONY_UI_HOLD_RELEASE result=%x\n", result);
            return result ? 1 : 0;
        }
        if (argc == 4 && !strcmp(argv[1], "bls-request") && number(argv[2], 7, first) && number(argv[3], 255, second)) {
            id light = backlight();
            SEL perform = sel_registerName("performChangeRequest:");
            if (!light || !signature([light class], perform, "@24@0:8@16")) return 1;
            id change = request(first, second);
            if (!change) return 1;
            printf("SONY_UI_BLS_PERFORM activity=%lu source_event=%lu timestamp_clock=mach_continuous_time physical_input=0\n", first, second);
            describe("BLS_REQUEST", change);
            describe("BLS_RESULT", reinterpret_cast<id (*)(id, SEL, id)>(objc_msgSend)(light, perform, change));
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1, false);
            backlightState();
            return 0;
        }
        fputs("usage: sony-ui-control state|delivery|describe-bls|wake|home|return|hold SECONDS|bls-request ACTIVITY SOURCE\n", stderr);
        return 2;
    } @catch (NSException *error) {
        describe("EXCEPTION", error);
        return 1;
    } }
}
