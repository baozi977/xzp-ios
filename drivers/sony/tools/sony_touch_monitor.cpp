// Read the original iOS HID event system as a monitor client.
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <initializer_list>
#include <string.h>
#include <IOKitUser.h>

extern "C" {
using HidClient = const void *;
using HidEvent = const void *;
HidClient IOHIDEventSystemClientCreateWithType(CFAllocatorRef, int, CFDictionaryRef);
void IOHIDEventSystemClientRegisterEventCallback(HidClient, void (*)(void *, void *, void *, HidEvent), void *, void *);
void IOHIDEventSystemClientScheduleWithRunLoop(HidClient, CFRunLoopRef, CFStringRef);
void IOHIDEventSystemClientUnscheduleWithRunLoop(HidClient, CFRunLoopRef, CFStringRef);
CFArrayRef IOHIDEventSystemClientCopyServices(HidClient);
CFTypeRef IOHIDServiceClientCopyProperty(const void *, CFStringRef);
CFTypeRef IOHIDServiceClientGetRegistryID(const void *);
uint32_t IOHIDEventGetType(HidEvent);
uint64_t IOHIDEventGetSenderID(HidEvent);
uint64_t IOHIDEventGetTimeStamp(HidEvent);
int64_t IOHIDEventGetIntegerValue(HidEvent, uint32_t);
double IOHIDEventGetFloatValue(HidEvent, uint32_t);
CFArrayRef IOHIDEventGetChildren(HidEvent);
}

static unsigned events;

static void printProperty(const char *owner, uint64_t identifier, CFStringRef key, CFTypeRef property)
{
    if (!property) return;
    CFStringRef description = CFCopyDescription(property);
    char keyText[64] = {}, valueText[2048] = {};
    CFStringGetCString(key, keyText, sizeof(keyText), kCFStringEncodingUTF8);
    if (description && CFStringGetCString(description, valueText, sizeof(valueText), kCFStringEncodingUTF8)) {
        for (char *p = valueText; *p; ++p) if (*p == '\n' || *p == '\r') *p = ' ';
        printf("SONY_NATIVE_PROPERTY class=%s registry_id=%llx key=%s value=%s\n",
               owner, (unsigned long long)identifier, keyText, valueText);
    } else {
        printf("SONY_NATIVE_PROPERTY class=%s registry_id=%llx key=%s value=exceeds-2048-byte-bound\n",
               owner, (unsigned long long)identifier, keyText);
    }
    if (description) CFRelease(description);
}

static unsigned readRegistry()
{
    unsigned matched = 0;
    for (const char *name : {"SonyNativeDisplay", "SonyRMIHID"}) {
        CFMutableDictionaryRef matching = IOServiceMatching(name);
        mach_port_t iterator = 0;
        kern_return_t result = matching ? IOServiceGetMatchingServices(0, matching, &iterator) : KERN_FAILURE;
        printf("SONY_NATIVE_REGISTRY class=%s result=%x\n", name, result);
        if (result != KERN_SUCCESS || !iterator) continue;
        mach_port_t service;
        unsigned services = 0;
        while (services++ < 4 && (service = IOIteratorNext(iterator))) {
            ++matched;
            uint64_t identifier = 0;
            IORegistryEntryGetRegistryEntryID(service, &identifier);
            for (CFStringRef key : {CFSTR("DisplayVisible"), CFSTR("DisplayPowerTransitionError"),
                                    CFSTR("SonyPowerPolicy"), CFSTR("SonyCPUShadowCache"),
                                    CFSTR("SonyPresentedFrames"), CFSTR("IOPowerManagement"),
                                    CFSTR("IOMFBUUID"), CFSTR("DisplayIntegrated"),
                                    CFSTR("TouchContacts"), CFSTR("TouchDownTransitions"),
                                    CFSTR("TouchUpTransitions"), CFSTR("HIDInputReports"),
                                    CFSTR("RMILastError"), CFSTR("HIDInputOffline")}) {
                CFTypeRef property = IORegistryEntryCreateCFProperty(service, key, nullptr, 0);
                printProperty(name, identifier, key, property);
                if (property) CFRelease(property);
            }
            IOObjectRelease(service);
        }
        IOObjectRelease(iterator);
    }
    return matched;
}



#include "SonyHIDEventTrace.h"

static void listServices(HidClient client)
{
    CFArrayRef services = IOHIDEventSystemClientCopyServices(client);
    if (!services) return;
    for (CFIndex i = 0; i < CFArrayGetCount(services); ++i) {
        const void *service = CFArrayGetValueAtIndex(services, i);
        CFTypeRef identifier = IOHIDServiceClientGetRegistryID(service);
        CFTypeRef product = IOHIDServiceClientCopyProperty(service, CFSTR("Product"));
        uint64_t number = 0;
        char name[100] = "unknown";
        if (identifier && CFGetTypeID(identifier) == CFNumberGetTypeID())
            CFNumberGetValue(static_cast<CFNumberRef>(identifier), kCFNumberSInt64Type, &number);
        if (product && CFGetTypeID(product) == CFStringGetTypeID())
            CFStringGetCString(static_cast<CFStringRef>(product), name, sizeof(name), kCFStringEncodingUTF8);
        printf("SONY_TOUCH_USER_SERVICE sender=%llx product=%s\n", (unsigned long long)number, name);
        for (CFStringRef key : {CFSTR("DisplayIntegrated"), CFSTR("DisplayUUID"),
                                CFSTR("DigitizerCollectionDispatch"), CFSTR("ServiceFilterDebug")}) {
            CFTypeRef property = IOHIDServiceClientCopyProperty(service, key);
            if (!property) continue;
            CFStringRef description = CFCopyDescription(property);
            char keyText[64] = {}, valueText[2048] = {};
            CFStringGetCString(key, keyText, sizeof(keyText), kCFStringEncodingUTF8);
            if (description && CFStringGetCString(description, valueText, sizeof(valueText), kCFStringEncodingUTF8)) {
                for (char *p = valueText; *p; ++p) if (*p == '\n' || *p == '\r') *p = ' ';
                printf("SONY_TOUCH_USER_PROPERTY sender=%llx key=%s value=%s\n",
                       (unsigned long long)number, keyText, valueText);
            }
            if (description) CFRelease(description);
            CFRelease(property);
        }
        if (product) CFRelease(product);
    }
    CFRelease(services);
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "registry")) {
        setvbuf(stdout, nullptr, _IOLBF, 0);
        return readRegistry() ? 0 : 1;
    }
    if (argc != 2 || argv[1][0] < '1' || argv[1][0] > '9') return 2;
    char *end = nullptr;
    unsigned long seconds = strtoul(argv[1], &end, 10);
    if (*end || seconds > 300) return 2;
    constexpr int monitor = 1;
    HidClient client = IOHIDEventSystemClientCreateWithType(kCFAllocatorDefault, monitor, nullptr);
    if (!client) return 1;
    mach_timebase_info_data_t clock{};
    mach_timebase_info(&clock);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (pthread_create(&SonyHIDTrace::writer, nullptr, SonyHIDTrace::output, nullptr)) { CFRelease(client); return 1; }
    IOHIDEventSystemClientRegisterEventCallback(client, SonyHIDTrace::observe, nullptr, nullptr);
    IOHIDEventSystemClientScheduleWithRunLoop(client, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    printf("SONY_TOUCH_USER_READY seconds=%lu timebase=%u/%u\n", seconds, clock.numer, clock.denom);
    listServices(client);
    const auto until = CFAbsoluteTimeGetCurrent() + seconds;
    while (CFAbsoluteTimeGetCurrent() < until)
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.25, false);
    IOHIDEventSystemClientUnscheduleWithRunLoop(client, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    CFRelease(client);
    __atomic_store_n(&SonyHIDTrace::finished, 1u, __ATOMIC_RELEASE);
    pthread_join(SonyHIDTrace::writer, nullptr);
    printf("SONY_HID_TRACE_END all_events=%u queued=%u dropped=%u\n", SonyHIDTrace::allEvents, SonyHIDTrace::produced, SonyHIDTrace::dropped);
    printf("SONY_TOUCH_USER_END events=%u\n", events);
    return 0;
}
