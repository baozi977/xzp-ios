// SPDX-License-Identifier: GPL-2.0-only
#include <map>
#include <vector>
#include <cassert>
#include <cstring>
using namespace QcomPower;
struct Memory {
    std::map<uint64_t,uint32_t> words;
    unsigned writes=0, time=0;
    uint32_t &at(unsigned bank,uint32_t offset) { assert(!(offset&3)); return words[(uint64_t(bank)<<32)|offset]; }
    static uint32_t read(void *c,unsigned b,uint32_t o) { return static_cast<Memory *>(c)->at(b,o); }
    static void write(void *c,unsigned b,uint32_t o,uint32_t v) { auto &m=*static_cast<Memory *>(c); ++m.writes; m.at(b,o)=v; }
    static void wait(void *c,unsigned us) { static_cast<Memory *>(c)->time+=us; }
    static void kick(void *) {}
    IO io() { return {this,read,write,wait,kick}; }
};
struct Peer : Memory {
    static constexpr uint32_t tx=0, rx=0x808, length=2048, size=0x2000;
    bool respond=true, stale=false, denied=false, fragment=false, staleOnly=false, otherServices=false;
    unsigned requests=0,denyAt=0,dropAt=0,closeAt=0;
    unsigned openAckChannel=1,openAckWord=0;
    // External RPM retains omitted MAX fields and clamps the NPA request.
    // Start below USB's required NoC floor to exercise the real transfer.
    uint32_t clockRequested[2]{},clockMaximum[2]{9600,4800},clockEffective[2]{};
    // Independent RPM/PMIC side: omitted fields are retained, and hardware
    // SW_EN is written before PIN even when both arrive in one KVP message.
    struct ClockBuffer {
        unsigned sw=0,pin=0,hardwareSW=0,hardwarePin=0;
        bool pinLevel=true;
        std::vector<bool> samples;
        bool enabled() const {return hardwareSW || (hardwarePin && pinLevel);}
        void reset(unsigned controls,bool level) {
            sw=hardwareSW=controls&1;pin=hardwarePin=(controls>>1)&1;pinLevel=level;
            samples={enabled()};
        }
        void apply(unsigned software,unsigned pins) {
            if(hardwareSW!=software) {hardwareSW=software;samples.push_back(enabled());}
            if(hardwarePin!=pins) {hardwarePin=pins;samples.push_back(enabled());}
            sw=software;pin=pins;
        }
        void stable() const {for(bool sample:samples)assert(sample==samples.front());}
        void finish(unsigned controls) const {
            assert(sw==(controls&1) && pin==((controls>>1)&1));
            assert(hardwareSW==sw && hardwarePin==pin);
            unsigned transitions=0;for(unsigned n=1;n<samples.size();++n)transitions+=samples[n]!=samples[n-1];
            assert(transitions<=1); // No off gap, pulse, or needless temporary enable.
        }
    } buffers[6][2];
    std::vector<uint8_t> request;
    std::vector<std::vector<uint8_t>> history;
    Peer() { at(0,size-256)=0x67727430; at(0,size-252)=2;
        at(0,size-248)=0x61703272; at(0,size-244)=tx; at(0,size-240)=length;
        at(0,size-236)=0x72326170; at(0,size-232)=rx; at(0,size-228)=length;
        for(auto &buffer:buffers) {buffer[0].reset(1,true);buffer[1].reset(2,true);} }
    void stableClocks() const {for(const auto &buffer:buffers)for(const auto &set:buffer)set.stable();}
    void frame(unsigned command,unsigned channel,unsigned param,const std::vector<uint8_t> &data={}) {
        unsigned n=align8(8+data.size()), h=at(0,rx+4), t=at(0,rx);
        assert(length-((h+length-t)%length)>n+8);
        std::vector<uint8_t> bytes(n); put32(bytes.data(),command|(channel<<16)); put32(bytes.data()+4,param);
        for (unsigned i=0;i<data.size();++i) bytes[8+i]=data[i];
        for (unsigned i=0;i<n;i+=4) at(0,rx+8+(h+i)%length)=le32(bytes.data()+i);
        at(0,rx+4)=(h+n)%length;
    }
    void ack(uint32_t id) {
        std::vector<uint8_t> p(denied?32:20); put32(p.data(),0x00716572); put32(p.data()+4,p.size()-8);
        put32(p.data()+8,0x2367736d); put32(p.data()+12,4); put32(p.data()+16,id);
        if (denied) { put32(p.data()+20,0x00727265); put32(p.data()+24,4); put32(p.data()+28,1); }
        if (fragment) {
            std::vector<uint8_t> a(20),b(8+p.size()-12); put32(a.data(),12); put32(a.data()+4,p.size()-12);
            memcpy(a.data()+8,p.data(),12); put32(b.data(),p.size()-12); memcpy(b.data()+8,p.data()+12,p.size()-12);
            frame(9,7,0,a); frame(12,7,0,b);
        } else { std::vector<uint8_t> a(8+p.size()); put32(a.data(),p.size()); memcpy(a.data()+8,p.data(),p.size()); frame(9,7,0,a); }
    }
    static void notify(void *c) {
        auto &m=*static_cast<Peer *>(c);
        while (m.at(0,tx)!=m.at(0,tx+4)) {
            uint32_t t=m.at(0,tx); auto word=[&](unsigned n){return m.at(0,tx+8+(t+n)%length);};
            unsigned cmd=word(0)&65535, n=8;
            if(cmd==2) n=align8(8+word(4));
            if(cmd==9) n=align8(16+word(8));
            if (m.respond) {
                if(cmd==0) { m.frame(0,1,0); m.frame(1,1,0); }
                if(cmd==2) {
                    if (m.otherServices) {
                        const char other[]="rpm_rbcpr";
                        m.frame(2,4,sizeof(other),{other,other+sizeof(other)});
                        m.frame(3,4,0);
                    }
                    m.frame(4,m.openAckChannel,m.openAckWord); const char name[]="rpm_requests"; m.frame(2,7,13,{name,name+13});
                }
                if(cmd==9) {
                    ++m.requests; unsigned bytes=word(8); m.request.resize(bytes);
                    for(unsigned i=0;i<bytes;++i) m.request[i]=word(16+(i&~3U))>>(8*(i&3));
                    assert(le32(m.request.data())==0x00716572);
                    m.history.push_back(m.request);
                    const bool previousDenied=m.denied;
                    m.denied|=m.requests==m.denyAt;
                    if(!m.denied && le32(m.request.data()+16)==0x72676761 && le32(m.request.data()+20)==1) {
                        const auto set=le32(m.request.data()+12),kvps=le32(m.request.data()+24);assert(set<2);
                        for(unsigned at=28;at<28+kvps;at+=12) {
                            assert(at+12<=m.request.size() && le32(m.request.data()+at+4)==4);
                            const auto key=le32(m.request.data()+at),value=le32(m.request.data()+at+8);
                            if(key==0x007a484b)m.clockRequested[set]=value;
                            else if(key==0x0078616d)m.clockMaximum[set]=value;
                        }
                        m.clockEffective[set]=m.clockMaximum[set] && m.clockRequested[set]>m.clockMaximum[set] ? m.clockMaximum[set]:m.clockRequested[set];
                    }
                    if(!m.denied && le32(m.request.data()+16)==0x616b6c63) {
                        const auto id=le32(m.request.data()+20),set=le32(m.request.data()+12),kvps=le32(m.request.data()+24);
                        if(id>=1 && id<=6) {
                            assert(set<2);auto &buffer=m.buffers[id-1][set];auto sw=buffer.sw,pin=buffer.pin;
                            for(unsigned at=28;at<28+kvps;at+=12) {
                                assert(at+12<=m.request.size() && le32(m.request.data()+at+4)==4);
                                const auto key=le32(m.request.data()+at),value=le32(m.request.data()+at+8);
                                if(key==0x6e657773)sw=value;else {assert(key==0x62636370);pin=value;}
                            }
                            buffer.apply(sw,pin);
                        }
                    }
                    uint32_t id=le32(m.request.data()+8);
                    if(m.requests!=m.dropAt) {if(m.stale)m.ack(id-1);if(!m.staleOnly)m.ack(id);}
                    m.denied=previousDenied;
                    if(m.requests==m.closeAt)m.frame(3,7,0);
                }
            }
            m.at(0,tx)=(t+n)%length;
        }
    }
    IO io() { auto a=Memory::io(); a.kick=notify; return a; }
};
