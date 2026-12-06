// SPDX-License-Identifier: MIT
// ABI aliases below are bound only after auditing the pinned 22H374 provider.
#pragma once
#include "SonyTouchEdge.h"
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSArray.h>
extern "C" {
extern const uintptr_t SonyEdgeNativeDriverTable[] __asm__("__ZTV16IOHIDEventDriver");
extern const uintptr_t SonyEdgeNativeEventTable[] __asm__("__ZTV10IOHIDEvent");
unsigned sony_edge_event_type(void *,IOOptionBits);
int sony_edge_event_integer(void *,unsigned,IOOptionBits);
void sony_edge_event_set_integer(void *,unsigned,int,IOOptionBits);
int sony_edge_event_fixed(void *,unsigned,IOOptionBits);
}
#define sony_edge_driver_vtable (SonyEdgeNativeDriverTable+2)
#define sony_edge_event_vtable (SonyEdgeNativeEventTable+2)
namespace SonyTouchEdgeBridge {
constexpr unsigned DriverSlots=220,DispatchSlot=198;
constexpr unsigned Type=11,X=0xb0000,Y=0xb0001,Index=0xb0005,Mask=0xb0007,Touch=0xb0009;
using Dispatch=void (*)(IOService *,OSObject *,IOOptionBits);
struct Context {
    // Static leases keep a cached indirect call valid across detach. No heap
    // table is freed while another thread could still hold its address.
    uintptr_t table[DriverSlots+2]{};
    IOService *driver=nullptr;
    Dispatch original=nullptr;
    bool active=false;
    unsigned char markLock=0;
    SonyTouchEdge::Session session;
};
static Context contexts[4];
static unsigned consumed=0;
static bool nativeEvent(void *event) {
    return event && *reinterpret_cast<const uintptr_t **>(event)==sony_edge_event_vtable;
}
static bool mark(Context &c,void *event) {
    if(!nativeEvent(event) || sony_edge_event_type(event,0)!=Type)return false;
    const unsigned before=unsigned(sony_edge_event_integer(event,Mask,0));
    const unsigned after=c.session.apply(unsigned(sony_edge_event_integer(event,Index,0)),
        sony_edge_event_integer(event,Touch,0)!=0,
        sony_edge_event_fixed(event,X,0),sony_edge_event_fixed(event,Y,0),before);
    if(after!=before)sony_edge_event_set_integer(event,Mask,int(after),0);
    return (after&SonyTouchEdge::FromEdgeTip)!=0;
}
static void dispatch(IOService *driver,OSObject *event,IOOptionBits options) {
    Context *context=nullptr;
    // Entries are published once and never recycled during this kernel run.
    const auto *table=__atomic_load_n(reinterpret_cast<const uintptr_t **>(driver),__ATOMIC_ACQUIRE);
    for(unsigned i=0;i<4;++i)
        if(table==contexts[i].table+2) { context=&contexts[i];break; }
    if(!context) {
        // An indirect caller may have cached our callback before detach.
        reinterpret_cast<Dispatch>(sony_edge_driver_vtable[DispatchSlot])(driver,event,options);
        return;
    }
    auto &c=*context;
    if(__atomic_load_n(&c.active,__ATOMIC_ACQUIRE) && nativeEvent(event) && sony_edge_event_type(event,0)==Type) {
        while(__atomic_test_and_set(&c.markLock,__ATOMIC_ACQUIRE))__asm__ volatile("yield");
        if(__atomic_load_n(&c.active,__ATOMIC_RELAXED)) {
            // +24 is proved by 22H374 IOHIDEvent appendChild/free, not by a
            // source header from another release. Scan-time vendor children
            // retain their original event type and payload.
            auto *children=*reinterpret_cast<OSArray **>(reinterpret_cast<unsigned char *>(event)+24);
            if(children && OSDynamicCast(OSArray,children)) {
                bool any=false;
                if(children->getCount()<=SonyTouchEdge::Contacts+1) {
                    for(unsigned i=0;i<children->getCount();++i)any|=mark(c,children->getObject(i));
                    if(any) {
                        const auto mask=sony_edge_event_integer(event,Mask,0);
                        sony_edge_event_set_integer(event,Mask,mask|SonyTouchEdge::FromEdgeTip,0);
                    }
                } else ++c.session.invalid;
            } else if(!children)mark(c,event);
        }
        __atomic_clear(&c.markLock,__ATOMIC_RELEASE);
    }
    c.original(driver,event,options);
}
static Context *attach(IOService *device) {
    auto *iterator=IORegistryIterator::iterateOver(device,gIOServicePlane,kIORegistryIterateRecursively);
    if(!iterator)return nullptr;
    IOService *driver=nullptr;
    while(auto *entry=iterator->getNextObject()) {
        auto *service=OSDynamicCast(IOService,entry);
        if(service && *reinterpret_cast<const uintptr_t **>(service)==sony_edge_driver_vtable) {
            driver=service;driver->retain();break;
        }
    }
    iterator->release();
    if(!driver)return nullptr;
    const unsigned index=__atomic_fetch_add(&consumed,1u,__ATOMIC_RELAXED);
    if(index>=4) {driver->release();return nullptr;}
    auto &c=contexts[index];
    const auto *table=sony_edge_driver_vtable;
    memcpy(c.table,table-2,sizeof(c.table));
    c.original=reinterpret_cast<Dispatch>(c.table[DispatchSlot+2]);
    c.table[DispatchSlot+2]=reinterpret_cast<uintptr_t>(&dispatch);
    __atomic_store_n(&c.driver,driver,__ATOMIC_RELEASE);
    __atomic_store_n(&c.active,true,__ATOMIC_RELEASE);
    const uintptr_t *expected=table;
    if(!__atomic_compare_exchange_n(reinterpret_cast<const uintptr_t **>(driver),&expected,c.table+2,
                                   false,__ATOMIC_RELEASE,__ATOMIC_RELAXED)) {
        __atomic_store_n(&c.active,false,__ATOMIC_RELEASE);driver->release();return nullptr;
    }
    IOLog("SONY_TOUCH_EDGE_ATTACHED abi=22H374 slots=%u dispatch=%u pixels=%d physical_width=1080 physical_height=1920\n",
          DriverSlots,DispatchSlot,SonyTouchEdge::Pixels);
    return &c;
}
static void detach(Context *&context) {
    if(!context)return;
    auto &c=*context;
    __atomic_store_n(&c.active,false,__ATOMIC_RELEASE);
    const uintptr_t *expected=c.table+2;
    const bool restored=__atomic_compare_exchange_n(reinterpret_cast<const uintptr_t **>(c.driver),&expected,
        sony_edge_driver_vtable,false,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
    // The table/session storage is static. It cannot become a dangling
    // callback even if a caller cached dispatch before restoration.
    IOLog("SONY_TOUCH_EDGE_DETACHED restored=%u\n",restored);
    c.driver->release();context=nullptr;
}
}
