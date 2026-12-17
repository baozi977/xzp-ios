"""Restore native iOS 18 display power notification and retain request policy."""
from pathlib import Path
import os
import hashlib
import json

POWER_SYMBOL = '__ZN25IOMobileFramebufferLegacy22nativeNotifyPowerStateEjj'
POWER_BINDING = {
    'address': '0xfffffff005c23dac',
    'bytes': '08504bf9a80400b4ff0301d1f65701a9f44f02a9fd7b03a9fdc30091f40302aa',
    'note': 'Audited 22H374 original slot216 power-state notification after applied/stored current states; unchanged native implementation.',
}
PROVIDER_SHA256 = 'aa65c36c486a8b5cb1d7a2d565d1d6b3cc228b3c172f8c69c5da664ee19832cf'

POWER_FUNCTION = r'''IOReturn SonyNativeDisplay::do_power_state_change_gated() {
    if(!resourcesReady||!sonyPanelMap||!scanoutMap)return kIOReturnNotReady;
    UInt32 controller=nativeState<UInt32>(RequestedControllerPower),display=nativeState<UInt32>(RequestedDisplayPower);
    const UInt8 ignored=nativeState<UInt8>(0x18a9);
    // The framework gate serializes this counter with power application.
    // Log request provenance without changing the requested native policy.
    if(sonyPowerTraceLogs<32) {
        ++sonyPowerTraceLogs;
        IOLog("SONY_DISPLAY_POWER_REQUEST ticks=%llu caller=%p task=%p requested=%u,%u current=%u,%u visible=%u ignore=%u\n",
            mach_continuous_time(),__builtin_return_address(0),current_task(),controller,display,
            nativeState<UInt32>(CurrentControllerPower),nativeState<UInt32>(CurrentDisplayPower),displayVisible,ignored);
    }
    if(ignored==1)return kIOReturnSuccess;
    if(controller>1||display>1)return kIOReturnUnsupported;
    const bool on=controller&&display;
    if(on!=displayVisible){
      bool ok=sonyPresent(on);
      if(!ok)return kIOReturnIOError;
      displayVisible=on;setProperty("DisplayVisible",on);
      sonyPanelReadback(on ? "power-on-applied" : "power-off-applied", sonyFrames);
    }
    // Controller usability and visible display state are distinct native
    // fields. A requested display cannot be usable with its controller off.
    // Current fields may initially be sentinels; validate requests only.
    const UInt32 effectiveDisplay=on ? 1u : 0u;
    if(nativeState<UInt32>(CurrentControllerPower)!=controller ||
       nativeState<UInt32>(CurrentDisplayPower)!=effectiveDisplay) {
      nativeState<UInt32>(CurrentControllerPower)=controller;
      nativeState<UInt32>(CurrentDisplayPower)=effectiveDisplay;
      nativeNotifyPowerState(controller,effectiveDisplay);
    }
    setProperty("DisplayPowerTransitionError",0ULL,32);
    setProperty("SonyPowerPolicy","software-blank-retained-backlight");
    // The original notifier can reenter policy. Resume pending work only if
    // the latest request still asks for the controller and display on.
    if(nativeState<UInt32>(RequestedControllerPower)==1 &&
       nativeState<UInt32>(RequestedDisplayPower)==1 &&
       !swapPending && nativeState<void *>(PendingRequest))swap_begin_gated();
    return kIOReturnSuccess;
}'''

def _replace_function(text, signature, replacement):
    start=text.index(signature)
    opening=text.index('{',start)
    depth=0
    for end in range(opening,len(text)):
        if text[end]=='{':depth+=1
        elif text[end]=='}':
            depth-=1
            if not depth:return text[:start]+replacement+text[end+1:]
    raise ValueError('Unterminated production power function')

def configure_abi(value, drivers_dir=None, out_dir=None):
    if 'abi_contracts' in value:
        matches=[Path(p) for p in value['abi_contracts'] if Path(p).name=='apple-mobile-graphics-abi.json']
        if len(matches)!=1:raise ValueError('Expected one native display ABI contract')
        contract_path=matches[0]
        if not contract_path.is_absolute():
            base=Path(drivers_dir) if drivers_dir is not None else Path(os.environ.get('XZPIOS_PATCHED_SAGIT', '.')) / 'drivers'
            contract_path=base / contract_path
        contract=json.loads(contract_path.read_text())
        configure_abi(contract)
        dest_dir=Path(out_dir) if out_dir is not None else Path(__file__).resolve().parent
        dest_dir.mkdir(parents=True, exist_ok=True)
        output=dest_dir / 'click-black-mobile-graphics-abi.json'
        output.write_text(json.dumps(contract,indent=2)+'\n')
        value['abi_contracts']=[str(output) if Path(p)==matches[0] else p for p in value['abi_contracts']]
        return
    if value.get('image_sha256') != PROVIDER_SHA256:
        raise ValueError('Display power alias requires the audited 22H374 provider')
    if value.get('bundle_identifier') != 'com.apple.iokit.IOMobileGraphicsFamily':
        raise ValueError('Wrong display provider')
    existing=value.setdefault('function_bindings',{}).get(POWER_SYMBOL)
    if existing and any(existing.get(k)!=POWER_BINDING[k] for k in ('address','bytes')):
        raise ValueError('Conflicting native power notification binding')
    value['function_bindings'][POWER_SYMBOL]=dict(POWER_BINDING)
    required=value.setdefault('required_symbols',[])
    if POWER_SYMBOL not in required:required.append(POWER_SYMBOL)

def apply(display_dir, inputs_dir):
    display_dir,inputs_dir=Path(display_dir),Path(inputs_dir)
    cpp=display_dir/'SonyNativeDisplay.cpp'
    header=display_dir/'SonyNativeDisplay.h'
    text=cpp.read_text()
    if 'SONY_DISPLAY_POWER_REQUEST' in text:raise ValueError('Power correction already applied')
    original=cpp.read_bytes()
    text=_replace_function(text,'IOReturn SonyNativeDisplay::do_power_state_change_gated()',POWER_FUNCTION)
    h=header.read_text()
    needle='    UInt32 sonyReadbackLogs=0;'
    if h.count(needle)!=1:raise ValueError('Unrecognized Sony display private state')
    cpp.write_text(text)
    header.write_text(h.replace(needle,needle+'\n    UInt32 sonyPowerTraceLogs=0;'))
    inputs_dir.mkdir(parents=True,exist_ok=True)
    receipt={
        'native_power_alias':POWER_SYMBOL,'native_power_binding':POWER_BINDING,
        'provider_sha256':PROVIDER_SHA256,'ignore_power_offset':'0x18a9',
        'source_before_sha256':hashlib.sha256(original).hexdigest(),
        'source_after_sha256':hashlib.sha256(cpp.read_bytes()).hexdigest(),
        'bounded_power_request_records':32,
        'native_off_requests_preserved':True,'phone_tested':False,
        'sdk_requirement':'IOMobileFramebufferLegacy::nativeNotifyPowerState(UInt32,UInt32) declaration; ABI configure_abi applied before binding',
    }
    (inputs_dir/'display-power-correction.json').write_text(json.dumps(receipt,indent=2)+'\n')
    return receipt
