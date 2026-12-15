"""Compile the staged production power function against observed hardware seams.

Run on native Linux with --source <candidate/SonyNativeDisplay.cpp>.
The fixture injects failures/reentrant policy; it does not reimplement power logic.
"""
from pathlib import Path
import argparse, hashlib, json, os, shutil, subprocess, tempfile
from apply_click_black import POWER_SYMBOL, PROVIDER_SHA256, configure_abi


def function_from(text):
    start = text.index('IOReturn SonyNativeDisplay::do_power_state_change_gated()')
    opening = text.index('{', start)
    depth = 0
    for end in range(opening, len(text)):
        if text[end] == '{':
            depth += 1
        elif text[end] == '}':
            depth -= 1
            if not depth:
                return text[start:end + 1]
    raise ValueError('unterminated production function')


PRELUDE = r'''
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
using UInt8=uint8_t;using UInt32=uint32_t;using UInt64=unsigned long long;using IOReturn=int;
constexpr int kIOReturnSuccess=0,kIOReturnNotReady=1,kIOReturnUnsupported=2,kIOReturnIOError=3;
static unsigned logs;
template<class...Args>void IOLog(const char *,Args...){++logs;}
static UInt64 mach_continuous_time(){return 10;}
static void *current_task(){return nullptr;}
struct SonyPanel {
    static void drainInFlight(void *, void *) {}
};
class SonyNativeDisplay {
public:
    bool resourcesReady=true,sonyPanelMap=true,scanoutMap=true,sonyBgrStaging=true;
    bool displayVisible=false,swapPending=false,directAsyncPending=false;
    bool presentOK=true,panelOn=false,reenterOff=false;
    void *sonyIO=nullptr,*sonyAsyncTransfer=nullptr;
    UInt32 sonyPowerTraceLogs=0,sonyFrames=0;
    unsigned presents=0,notifications=0,submissions=0,properties=0,readbacks=0,asyncPolls=0;
    UInt32 notifiedController=9,notifiedDisplay=9;
    alignas(8) std::array<UInt8,0x1a00> state{};
    enum:size_t {RequestedControllerPower=0x17e4,RequestedDisplayPower=0x17e8,
        CurrentControllerPower=0x17ec,CurrentDisplayPower=0x17f0,PendingRequest=0x1670};
    template<class T>T &nativeState(size_t n){return *reinterpret_cast<T *>(state.data()+n);}
    template<class...Args>void setProperty(Args...){++properties;}
    void pollDirectAsyncSwap(bool){++asyncPolls;}
    bool sonyPresent(bool on){++presents;if(presentOK)panelOn=on;return presentOK;}
    void sonyPanelReadback(const char *,UInt32){++readbacks;}
    void nativeNotifyPowerState(UInt32 c,UInt32 d){
        assert(nativeState<UInt32>(CurrentControllerPower)==c);
        assert(nativeState<UInt32>(CurrentDisplayPower)==d);
        ++notifications;notifiedController=c;notifiedDisplay=d;
        if(reenterOff){nativeState<UInt32>(RequestedControllerPower)=0;nativeState<UInt32>(RequestedDisplayPower)=0;}
    }
    void swap_begin_gated(){++submissions;}
    IOReturn do_power_state_change_gated();
    void request(UInt32 c,UInt32 d){nativeState<UInt32>(RequestedControllerPower)=c;nativeState<UInt32>(RequestedDisplayPower)=d;}
    void current(UInt32 c,UInt32 d){nativeState<UInt32>(CurrentControllerPower)=c;nativeState<UInt32>(CurrentDisplayPower)=d;}
    void pending(){nativeState<void *>(PendingRequest)=this;}
    void expectCurrent(UInt32 c,UInt32 d){assert(nativeState<UInt32>(CurrentControllerPower)==c);assert(nativeState<UInt32>(CurrentDisplayPower)==d);}
};
'''
CASES = r'''
int main(){
 unsigned cases=0;
 {SonyNativeDisplay d;d.request(1,1);d.pending();assert(!d.do_power_state_change_gated());d.expectCurrent(1,1);assert(d.panelOn&&d.notifications==1&&d.submissions==1);++cases;}
 {SonyNativeDisplay d;d.request(0,0);d.current(1,1);d.displayVisible=true;d.panelOn=true;assert(!d.do_power_state_change_gated());d.expectCurrent(0,0);assert(!d.panelOn&&d.notifications==1);++cases;}
 {SonyNativeDisplay d;d.request(1,0);d.current(1,1);d.displayVisible=true;assert(!d.do_power_state_change_gated());d.expectCurrent(1,0);assert(d.notifiedController==1&&d.notifiedDisplay==0);++cases;}
 {SonyNativeDisplay d;d.request(0,1);d.current(1,1);d.displayVisible=true;assert(!d.do_power_state_change_gated());d.expectCurrent(0,0);assert(d.notifiedDisplay==0);++cases;}
 {SonyNativeDisplay d;d.request(1,1);d.current(0xffffffff,0xffffffff);assert(!d.do_power_state_change_gated());d.expectCurrent(1,1);assert(d.notifications==1);++cases;}
 {SonyNativeDisplay d;d.request(1,1);d.current(1,1);d.displayVisible=true;assert(!d.do_power_state_change_gated());assert(!d.presents&&!d.notifications);++cases;}
 {SonyNativeDisplay d;d.request(0,0);d.current(1,1);d.displayVisible=true;d.nativeState<UInt8>(0x18a9)=1;assert(!d.do_power_state_change_gated());d.expectCurrent(1,1);assert(d.displayVisible&&!d.presents&&!d.notifications&&!d.properties);++cases;}
 {SonyNativeDisplay d;d.request(1,1);d.presentOK=false;assert(d.do_power_state_change_gated()==kIOReturnIOError);d.expectCurrent(0,0);assert(!d.displayVisible&&!d.notifications&&!d.properties);++cases;}
 {SonyNativeDisplay d;d.request(0,0);d.current(1,1);d.displayVisible=true;d.presentOK=false;assert(d.do_power_state_change_gated()==kIOReturnIOError);d.expectCurrent(1,1);assert(d.displayVisible&&!d.notifications);++cases;}
 {SonyNativeDisplay d;d.request(2,0);d.current(1,1);assert(d.do_power_state_change_gated()==kIOReturnUnsupported);d.expectCurrent(1,1);assert(!d.presents&&!d.notifications);++cases;}
 {SonyNativeDisplay d;d.request(1,1);d.resourcesReady=false;assert(d.do_power_state_change_gated()==kIOReturnNotReady);assert(!d.presents&&!d.notifications);++cases;}
 {SonyNativeDisplay d;d.request(1,1);d.sonyPanelMap=false;assert(d.do_power_state_change_gated()==kIOReturnNotReady);assert(!d.presents&&!d.notifications);++cases;}
 {SonyNativeDisplay d;d.request(1,1);d.scanoutMap=false;assert(d.do_power_state_change_gated()==kIOReturnNotReady);assert(!d.presents&&!d.notifications);++cases;}
 {SonyNativeDisplay d;d.request(1,1);d.sonyBgrStaging=false;assert(d.do_power_state_change_gated()==kIOReturnNotReady);assert(!d.presents&&!d.notifications);++cases;}
 {SonyNativeDisplay d;d.request(1,1);d.pending();d.reenterOff=true;assert(!d.do_power_state_change_gated());assert(d.notifications==1&&!d.submissions);++cases;}
 {SonyNativeDisplay d;d.request(1,1);d.pending();d.swapPending=true;assert(!d.do_power_state_change_gated());assert(!d.submissions);++cases;}
 {SonyNativeDisplay d;d.request(1,1);unsigned before=logs;for(unsigned i=0;i<100;i++)assert(!d.do_power_state_change_gated());assert(logs-before==32&&d.sonyPowerTraceLogs==32&&d.notifications==1);++cases;}
 printf("production_power_cases=%u passed=1\n",cases);
}
'''


def main():
    default_cc = shutil.which('clang++') or shutil.which('g++') or 'g++'
    p = argparse.ArgumentParser()
    p.add_argument('--source', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--compiler', default=default_cc)
    a = p.parse_args()
    if os.name == 'nt':
        raise SystemExit('Run compilation on the native Linux build host')
    text = a.source.read_text()
    function = function_from(text)
    assert 'SONY_DISPLAY_POWER_REQUEST' in function
    a.output.mkdir(parents=True, exist_ok=True)
    fixture = a.output / 'production-power-fixture.cpp'
    fixture.write_text(PRELUDE + '\n' + function + '\n' + CASES)
    binary = a.output / 'production-power-fixture'
    subprocess.run([a.compiler, '-std=c++17', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', str(fixture), '-o', str(binary)], check=True, timeout=60)
    result = subprocess.run([str(binary)], check=True, capture_output=True, text=True, timeout=10)
    assert result.stdout.strip() == 'production_power_cases=17 passed=1', result.stdout
    value = {'image_sha256': PROVIDER_SHA256, 'bundle_identifier': 'com.apple.iokit.IOMobileGraphicsFamily'}
    configure_abi(value)
    configure_abi(value)
    assert value['required_symbols'].count(POWER_SYMBOL) == 1
    bad = {'image_sha256': '0' * 64, 'bundle_identifier': 'com.apple.iokit.IOMobileGraphicsFamily'}
    try:
        configure_abi(bad)
    except ValueError:
        pass
    else:
        raise AssertionError('Wrong provider accepted')
    bad = {'image_sha256': PROVIDER_SHA256, 'bundle_identifier': 'com.apple.iokit.IOMobileGraphicsFamily', 'function_bindings': {POWER_SYMBOL: {'address': '0', 'bytes': '00'}}}
    try:
        configure_abi(bad)
    except ValueError:
        pass
    else:
        raise AssertionError('Conflicting binding accepted')
    receipt = {
        'passed': True,
        'actual_production_source_sha256': hashlib.sha256(a.source.read_bytes()).hexdigest(),
        'extracted_function_sha256': hashlib.sha256(function.encode()).hexdigest(),
        'cases': 17,
        'abi_cases': 3,
        'sanitizers': ['address', 'undefined'],
        'output': result.stdout.strip(),
        'phone_tested': False,
    }
    (a.output / 'power-test-result.json').write_text(json.dumps(receipt, indent=2) + '\n')
    print(json.dumps(receipt, indent=2))


if __name__ == '__main__':
    main()
