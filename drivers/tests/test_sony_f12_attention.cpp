/* Use the captured Sony PDT and register descriptors with modeled touch data. */
#include "RMI4.h"
#include <cassert>
#include <cstring>

struct RMI_FIXTURE { unsigned address, length; uint8_t data[35]; };
#include "RmiCapturedFixture.h"

struct Bus {
    uint8_t control=0, irqs=0x3f, report=255, status=0x81;
    uint16_t attention=0;
    size_t expectedBytes=0, lastObjectBytes=0;
    uint8_t objects[80]{};
    bool failAttention=false, failObjects=false;

    bool read(uint16_t address, uint8_t *out, size_t bytes) {
        if (address==16 && bytes==1) { *out=control; return true; }
        if (address==17 && bytes==1) { *out=irqs; return true; }
        if (address==36 && bytes==1) { *out=report; return true; }
        if (address==4 && (bytes==1 || bytes==2)) {
            out[0]=status;
            if (bytes==2) out[1]=4;
            return true;
        }
        if (address==48 && bytes==21) {
            memset(out,0,bytes);
            *out=1;
            memcpy(out+11,"PLG1163-C1",10);
            return true;
        }
        if (address==11 && bytes==2) {
            if (failAttention) return false;
            out[0]=uint8_t(attention);
            out[1]=uint8_t(attention>>8);
            return true;
        }
        if (address==7 && bytes) {
            lastObjectBytes=bytes;
            if (failObjects || bytes!=expectedBytes) return false;
            memcpy(out,objects,bytes);
            return true;
        }
        if (address>=0x500 && (address&255)==0xe9 && bytes==6) {
            memset(out,0,bytes);
            return true;
        }
        for (const auto &entry:rmi_fixture) {
            if (address!=entry.address || bytes>entry.length) continue;
            memcpy(out,entry.data,bytes);
            return true;
        }
        return false;
    }

    bool write(uint16_t address, const uint8_t *in, size_t bytes) {
        if (bytes!=1) return false;
        if (address==16) { control=*in&0x7f; if (*in&0x80) status=0; }
        else if (address==17) irqs=*in;
        else if (address==36) report=*in;
        else return false;
        return true;
    }
    void delayMS(unsigned) {}
};

int main() {
    Bus bus;
    RMI4::Device<Bus> sensor(bus);
    RMI4::Frame frame;
    using RMI4::Result;
    assert(sensor.initialize()==Result::Success && sensor.reportDataAddress()==7);
    assert(sensor.sample(frame)==Result::Success && !bus.lastObjectBytes && !frame.contacts[0].active);

    bus.attention=1;
    bus.expectedBytes=8;
    bus.objects[0]=1;
    bus.objects[1]=50;
    assert(sensor.sample(frame)==Result::Success && frame.contacts[0].active && bus.lastObjectBytes==8);

    bus.attention=0x200;
    bus.expectedBytes=80;
    bus.objects[0]=0;
    bus.objects[72]=1;
    assert(sensor.sample(frame)==Result::Success && !frame.contacts[0].active && frame.contacts[9].active);
    assert(bus.lastObjectBytes==80 && sensor.lastAttention==0x200);

    bus.attention=0x400;
    assert(sensor.sample(frame)==Result::Invalid && frame.contacts[9].active);
    bus.failAttention=true;
    assert(sensor.sample(frame)==Result::IO && frame.contacts[9].active);
    bus.failAttention=false;
    bus.attention=1;
    bus.expectedBytes=8;
    bus.failObjects=true;
    assert(sensor.sample(frame)==Result::IO && frame.contacts[9].active);
    bus.failObjects=false;
    bus.attention=0;
    bus.lastObjectBytes=0;
    assert(sensor.sample(frame)==Result::Success && !frame.contacts[9].active && !bus.lastObjectBytes);
    assert(sensor.restore() && bus.irqs==0x3f && bus.control==0 && bus.report==255);
}
