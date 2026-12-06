#!/usr/bin/env python3
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import struct
import subprocess
import sys
import time
import uuid

ROOT = Path('/opt/xzpios-lab')
R = ROOT / 'ios18/m2-20261031'
SRC_FIRM = R / 'ro159-desktop'
NATIVE = R / 'usb-20261202-dual-ro165'
KERN_DIR = R / 'dualboot-persist-kernel-20261128'
HELPER = R / 'dualboot-24g-20261128/desktop-helper-ro161'
RO162_W = R / 'dualboot-24g-ro162-20261201'
DUAL24_OLD = R / 'dualboot-24g-20261128'
W = R / 'dualboot-24g-ro165-20261202'
FIRM = R / 'ro165-dualboot'
UEFI = FIRM / 'uefi-ro83usb'
S = UEFI / 'source/SonyProbe'
I = FIRM / 'inputs'
PKG = Path('/opt/xzpios/local-package-20261031')
ART = PKG / 'artifacts/m2-b4-ro165'
ART_RO159 = PKG / 'artifacts/m2-b4-ro159'


def sha(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def edit_once(path: Path, old: str, new: str, label: str) -> None:
    txt = path.read_text(encoding='utf-8')
    cnt = txt.count(old)
    assert cnt == 1, f'{path.name} ({label}): expected 1 match, got {cnt}'
    path.write_text(txt.replace(old, new, 1), encoding='utf-8')


PACKAGE_RO163_SCRIPT = '''# Package persistent dual-storage ro163 UEFI/kernel payload (10 trustcache modules, 5 desktop caches w/o .17, non-ephemeral physical DT).
import argparse, hashlib, json, re, struct, subprocess, sys
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--candidate', default='m2-b4-ro165')
args = parser.parse_args()
assert re.fullmatch(r'm2-b[34]-ro[0-9]+(?:[a-z]|-r[0-9]+|-dual[0-9]*)?', args.candidate)

ROOT = Path(__file__).resolve().parents[1]
D = ROOT / 'artifacts' / args.candidate
sha = lambda b: hashlib.sha256(b).hexdigest()
sys.path.insert(0, str(ROOT / 'scripts'))
import analyze_firmware as fw
import repack_boot_v0

build = json.loads((D / 'build-result.json').read_text())
qemu = json.loads((D / 'qemu-result.json').read_text())
layout = json.loads((D / 'layout.json').read_text())
pack = json.loads((D / 'pack-result.json').read_text())
assert build['status'] == 'complete' and qemu['passed'] and pack['status'] == 'complete'

image = (D / 'Image').read_bytes()
kernel = (D / 'kernelcache.m2-ro').read_bytes()
pid = (D / 'pid1.macho').read_bytes()
trust = (D / 'trustcache.bin').read_bytes()
assert sha(image) == build['image_sha256'] and sha(kernel) == pack['sha256'] == layout['kernel_sha256']
assert sha(pid) == '11ad9e1e03ab4516c75843da8f7c8aadf267a403f0412b45441f58bf2a546e7d'

shell = json.loads((D / 'shell-overlay-result.json').read_text())
assert shell['passed'] and shell['trust_sha256'] == sha(trust) == pack['trustcache_sha256']
assert shell['persistent_direct_ufs'] is True and shell['delta_blocks'] == 0
desktop = shell['desktop_policy']
extra_tools = shell['ro163_extra_tools']

sys.path.insert(0, '/opt/xzpios-lab/ios18/m0-20261029/source/scripts')
import bridge_trustcache as monitor_trust
import macho_development_sign as monitor_signer

total_modules, = struct.unpack_from('<I', trust)
assert total_modules == 10, total_modules
module_offsets = struct.unpack_from('<' + str(total_modules) + 'I', trust, 4)
assert module_offsets[0] == 4 + 4 * total_modules and list(module_offsets) == sorted(set(module_offsets))
modules = [trust[start:end] for start, end in zip(module_offsets, (*module_offsets[1:], len(trust)))]

# Verify module 5: 5-entry desktop-trust-cache-ro163 (.09, .15, .25, .40, .54; .17 UNTOUCHED)
extra = modules[5]
version, _, entries = struct.unpack_from('<I16sI', extra)
expected_suffixes = {'09', '15', '25', '40', '54'}
assert version == 1 and entries == len(expected_suffixes) and len(extra) == 24 + len(expected_suffixes) * 22
assert sha(extra) == desktop['trustcache_module_sha256']
assert {cache['path'].rsplit('.', 1)[-1] for cache in desktop['caches']} == expected_suffixes

monitor_signer.NATIVE_TOOL_ENTITLEMENTS['org.darwin.development.sony-touch-monitor'] = frozenset({
    'com.apple.private.hid.client.event-monitor'
})
mon_mod, mon_files = monitor_trust.development_module([D / 'sony-touch-monitor'])
assert mon_mod == modules[6] and mon_files[0]['cdhashes'] == [shell['touch_monitor']['cdhash']]

sys.path.insert(0, str(D))
from sony_ui_control_policy import IDENTIFIER, ENTITLEMENTS
monitor_signer.NATIVE_TOOL_ENTITLEMENTS[IDENTIFIER] = ENTITLEMENTS
ui_mod, ui_files = monitor_trust.development_module([D / 'sony-ui-control'])
assert ui_mod == modules[7] and ui_files[0]['cdhashes'] == [shell['ui_control']['cdhash']]

gpu = shell['gpu_runtime']
assert modules[8] and sha(modules[8]) == gpu['gpu_tc_sha256']

# Verify module 9: SystemAppMigrator + SpringBoard.migrator + wallpaperctl
m9 = modules[9]
v9, _, e9 = struct.unpack_from('<I16sI', m9)
assert v9 == 1 and e9 == 3 and len(m9) == 24 + 3 * 22 and sha(m9) == extra_tools['trustcache_sha256']

qemu_klog = (D / 'qemu-runtime-log.bin').read_bytes()
assert b'loaded external trust cache module: 5' in qemu_klog
assert b'loaded external trust cache module: 9' in qemu_klog
assert b'XZPIOS_LOG_COALESCED source=AppleSEPKeyStore repeated_lines=0' in qemu_klog

assert len(image) > 0x200000 and sha(image[:0x200000]) == build['fd_sha256'] == qemu['fd_sha256']
assert image[0x200000:0x200000 + len(kernel)] == kernel
assert image[0x200000 + len(kernel):0x200000 + len(kernel) + len(pid)] == pid
trust_at = 0x200000 + len(kernel) + len(pid)
assert image[trust_at:trust_at + len(trust)] == trust
assert struct.unpack_from('<QQQ', image, 8) == (0x80000, len(image), 0xa)
assert 0x80080000 + len(image) < 0x83200000

original = (ROOT / 'captures/20261026-001910/artifacts/boot.img').read_bytes()
assert sha(original) == '4cd49393897e42ffdc488b17f85aebadfe2e24282fe23e01bb06efdce0e16ca8'
_, oldkernel = fw.parse_boot(original)
_, dtbs = fw.gzip_member(oldkernel)
offset = 0
dtb_count = 0
while offset < len(dtbs) and any(dtbs[offset:]):
    fdt = fw.Fdt(dtbs[offset:])
    offset += fdt.header['total_size']
    dtb_count += 1
assert dtb_count == 4

_gz = bytearray(subprocess.run(
    ['/usr/bin/7z', 'a', '-tgzip', '-mx=9', '-mfb=258', '-mpass=15', '-si', '-so', 'image.gz'],
    input=image, capture_output=True, check=True,
).stdout)
assert bytes(_gz[:4]) == bytes.fromhex('1f8b0800')
_gz[4:8] = bytes(4)
compressed = bytes(_gz) + dtbs
boot, meta = repack_boot_v0.repack(original, compressed)
_, unpacked = fw.parse_boot(boot)
assert fw.gzip_member(unpacked) == (image, dtbs)
assert len(boot) == 67108864
(D / 'boot.img').write_bytes(boot)
(D / 'Image.gz-dtb').write_bytes(compressed)

meta.update(
    image_sha256=sha(image),
    collection_sha256=sha(kernel),
    qemu_passed=True,
    original_four_dtbs_preserved=True,
    boot_partition_operation='temporary fastboot boot only',
    test='Android + iOS 24 GiB persistent dual-storage ro165 (QcomGPU retainsCommand, QcomUSB 300ms debounce + async retireNub, KBLayouts/chevron symlinks, input-report-trace=1, 10 modules)',
    phone_tested=False,
    persistent_direct_ufs=True,
    physical_ephemeral_storage_omitted=True,
    ram_cow=False,
    trustcache_modules=10,
    trustcache_sha256=sha(trust),
    desktop_policy=desktop,
    ro163_extra_tools=extra_tools,
)
(D / 'verification.json').write_text(json.dumps(meta, indent=2) + '\\n')
print(json.dumps(meta, indent=2))
'''


def main() -> int:
    c4 = json.loads((NATIVE / 'ro165-collection-summary.json').read_text())
    assert c4['passed'] is True and c4['trustcache_modules'] == 10
    assert c4['collection_sha256'] == sha(NATIVE / 'kernelcache.m2-ro') and c4['trustcache_sha256'] == sha(NATIVE / 'trustcache.bin')

    sony_files_h = W / 'SonyFiles.h'
    ext_json = W / 'dual-24g-ro165-extents.json'
    assert sony_files_h.is_file() and ext_json.is_file()
    ext_meta = json.loads(ext_json.read_text())
    assert ext_meta['passed'] is True and 1 <= ext_meta['extent_count'] <= 511

    if FIRM.exists():
        shutil.rmtree(FIRM)
    if ART.exists():
        shutil.rmtree(ART)

    FIRM.mkdir(parents=True)
    UEFI.mkdir(parents=True)
    shutil.copytree(SRC_FIRM / 'inputs', I, symlinks=True)
    for fn in ('sony-ui-control', 'sony-ui-control.json', 'sony_ui_control_policy.py'):
        shutil.copy2(HELPER / fn, I / fn)

    shutil.copytree(SRC_FIRM / 'uefi-ro83usb/source', UEFI / 'source', symlinks=True)
    shutil.copy2(SRC_FIRM / 'uefi-ro83usb/edk-metadata-fork.py', UEFI / 'edk-metadata-fork.py')
    shutil.copy2(SRC_FIRM / 'uefi-ro83usb/build_worker.py', UEFI / 'build_worker.py')

    nonce = uuid.uuid4().hex
    epoch = int(time.time())

    sys.path.insert(0, str(I / 'tools'))
    from m2_native_layout import compute_contract, validate_source_ram, contract_header

    policy = json.loads((NATIVE / 'integrated-policy.json').read_text())
    kernel_path = NATIVE / 'kernelcache.m2-ro'
    trust_path = NATIVE / 'trustcache.bin'
    kernel = kernel_path.read_bytes()
    trust = trust_path.read_bytes()
    pid1_path = R.parent / 'm1-20261029/pid1-signed/pid1.macho'
    pid1 = pid1_path.read_bytes()
    shell_overlay = json.loads((NATIVE / 'shell-overlay-result.json').read_text())
    assert policy['passed'] and policy['native_apfs_policy_instructions_unchanged']
    assert shell_overlay['passed'] and shell_overlay['trust_sha256'] == sha(trust_path) and len(shell_overlay['desktop_policy']['caches']) == 5

    values = compute_contract(kernel, pid1, trust)
    ram_policy = json.loads((R / 'ro56/source-window-RAM-contract.json').read_text())
    validate_source_ram(values['SOURCE_CAPACITY'], ram_policy['banks'], ram_policy['reserved'])
    assert values['XNU_ARGS'] - values['XNU_DT'] == 81920 and values['XNU_TRUSTCACHE'] >= values['XNU_ARGS'] + 1152

    (FIRM / 'KernelContract.h').write_text(contract_header(values), encoding='utf-8')
    shutil.copy2(FIRM / 'KernelContract.h', S / 'KernelContract.h')
    (S / 'KernelSourceAsm.h').write_text(
        '#pragma once\n#define SONY_SOURCE_BOOT_BASE 0xec000000\n'
        f'#define SONY_SOURCE_BOOT_COPY_BYTES {values["SOURCE_COPY_SIZE"]:#x}\n',
        encoding='utf-8',
    )
    layout_doc = {'passed': True, 'layout': values, 'kernel_sha256': policy['candidate_sha256']}
    (NATIVE / 'integrated-layout.json').write_text(json.dumps(layout_doc, indent=2) + '\n', encoding='utf-8')

    (S / 'SonyAuxProbeConfig.h').write_text(
        '#pragma once\nstatic const unsigned char SonyAuxRunId[16]={' +
        ','.join(str(x) for x in bytes.fromhex(nonce)) +
        '};\n#define SONY_AUX_EPOCH ' + str(epoch) + 'u\n',
        encoding='utf-8',
    )
    (S / 'SonyPasWatchdogRun.h').write_text(f'#define SonyPasWatchdogRun "{nonce}"\n', encoding='utf-8')
    (S / 'SonyNpaRun.h').write_text(f'#pragma once\nstatic const char SonyNpaRunId[]="{nonce}";\n', encoding='utf-8')
    (S / 'SonyTouchNativeRun.h').write_text(f'#pragma once\n#define SONY_TOUCH_SESSION_RUNID "{nonce}"\n', encoding='utf-8')
    (S / 'SonyUsbRun.h').write_text(
        f'#define SONY_USB_RUN "{nonce}"\n#define SONY_USB_VID 0xfce\n#define SONY_USB_PID 0x7f18\n#define SONY_USB_RETAINED 1\n',
        encoding='utf-8',
    )

    shutil.copy2(KERN_DIR / 'source-snapshot/bsd/dev/SonyUfsContract.h', S / 'SonyUfsContract.h')
    shutil.copy2(sony_files_h, S / 'SonyFiles.h')
    edit_once(S / 'SonyUfsPrepare.h', 'ZeroMem(SonyContext,4096);', 'ZeroMem(SonyContext,sizeof(*SonyContext));', 'ZeroMem')
    edit_once(
        S / 'SonyUfsPrepare.h',
        'SonyContext->Version=1;SonyContext->Size=4096;',
        'SonyContext->Version=2;SonyContext->Size=sizeof(*SonyContext);',
        'Version/Size',
    )
    edit_once(
        S / 'SonyUfsPrepare.h',
        'SonyFillFiles(SonyContext);',
        'SonyFillFiles(SonyContext);\n SonyCache(SonyContext,sizeof(*SonyContext),FALSE);',
        'Cache flush after SonyFillFiles',
    )
    edit_once(S / 'SonyUfsPrepare.h', 'SonyCache(SonyContext,4096,TRUE);', 'SonyCache(SonyContext,sizeof(*SonyContext),TRUE);', 'Cache inv on return')

    edit_once(
        S / 'XnuBoot.h',
        'DtU32("ephemeral-storage",1);',
        'if(Midr!=0x51af8014)DtU32("ephemeral-storage",1);',
        'omit ephemeral-storage on physical persistent UFS',
    )

    resident = S / 'ResidentApp.c'
    edit_once(resident, 'sony_m2_cow=1', 'sony_m2_persist=1', 'sony_m2_persist')
    edit_once(resident, 'sony_boot_progress=0");', 'sony_boot_progress=0 input-report-trace=1");', 'input-report-trace=1')
    edit_once(resident, ' sony_m2_early_core_snapshots=1', '', 'free 31B for input-report-trace=1')
    res_text = resident.read_text(encoding='utf-8')
    patched_args, = re.findall(r'if\(ProbeMidr==0x51af8014\)AsciiSPrint\(Cmd,1024,"([^"]+)"\);', res_text)
    patched_tail, = re.findall(r'1024-Used<sizeof\("([^"]+)"\)', res_text)
    assert 'sony_m2_persist=1' in patched_args and 'sony_m2_cow=' not in patched_args and 'input-report-trace=1' in patched_args
    assert 'loader_return_after=900' in patched_args and 'sony_m2_initial_setup=2' in patched_args
    cmd_bytes = len(patched_args.encode('ascii'))
    tail_bytes = len(patched_tail.encode('ascii'))
    assert cmd_bytes + tail_bytes + 1 <= 1024, (cmd_bytes, tail_bytes)

    xnu_boot_txt = (S / 'XnuBoot.h').read_text(encoding='utf-8')
    assert 'if(Midr!=0x51af8014)DtU32("ephemeral-storage",1);' in xnu_boot_txt
    assert 'DtU32("non-coherent",1);' in xnu_boot_txt
    assert 'DtU32("home-button-type",2);' in xnu_boot_txt
    assert 'thin-bezel' not in xnu_boot_txt

    tree_hdr = S / 'SonyUsbRetainedTree.h'
    edit_once(tree_hdr, 'CONST UINT32 SpmiIrq[] = {358, SpmiTrigger};',
              'CONST UINT32 SpmiIrq[] = {358, 1};\n    (VOID)SpmiTrigger;', 'spmi irq level')
    edit_once(
        tree_hdr,
        '    DtProp("qcom,owned-irqs", PmicIrqs, sizeof(PmicIrqs));\n'
        '    DtProp("qcom,button-map", ButtonMap, sizeof(ButtonMap));\n'
        '    DtProp("qcom,usb-connector", Connector, sizeof(Connector));\n'
        '    DtEnd();',
        '    DtProp("qcom,owned-irqs", PmicIrqs, sizeof(PmicIrqs));\n'
        '    DtProp("qcom,button-map", ButtonMap, sizeof(ButtonMap));\n'
        '    DtProp("qcom,usb-connector", Connector, sizeof(Connector));\n'
        '    {\n'
        '        CONST UINT32 PmicRtc[] = {0, 0x6000};\n'
        '        CONST UINT64 PmicRtcUtcOffset = 1767456576ULL;\n'
        '        DtProp("qcom,pmic-rtc", PmicRtc, sizeof(PmicRtc));\n'
        '        DtProp("qcom,pmic-rtc-utc-offset", &PmicRtcUtcOffset, sizeof(PmicRtcUtcOffset));\n'
        '    }\n'
        '    DtEnd();',
        'pmic rtc props',
    )
    tree_test = UEFI / 'test_sony_usb_touch_tree'
    subprocess.run(
        ['/usr/bin/gcc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(S),
         str(I / 'test_sony_usb_touch_tree.c'), '-o', str(tree_test)],
        check=True, timeout=30,
    )
    subprocess.run([str(tree_test)], check=True, timeout=15)

    bw = UEFI / 'build_worker.py'
    btxt = bw.read_text(encoding='utf-8')
    old_k = '/opt/xzpios/lab-import-20261031/ios18/m2-20261031/usb-20261120-gpu-ro159/kernelcache.m2-ro'
    old_t = '/opt/xzpios/lab-import-20261031/ios18/m2-20261031/usb-20261120-gpu-ro159/trustcache.bin'
    assert btxt.count(old_k) == 1 and btxt.count(old_t) == 1
    btxt = btxt.replace('ios18/m2-20261031/ro159-desktop/uefi-ro83usb', 'ios18/m2-20261031/ro165-dualboot/uefi-ro83usb')
    btxt = btxt.replace(old_k, str(kernel_path))
    btxt = btxt.replace('fff473bf60db5d87e9671fc8bb361bc5209185e037559e07c3cc719992b7ad18', sha(kernel_path))
    btxt = btxt.replace(old_t, str(trust_path))
    btxt = btxt.replace('ec02bd0c8cfb9fe8b5b07567faf796a10e3eb1195910e822611565ef246b4780', sha(trust_path))
    bw.write_text(btxt, encoding='utf-8')

    with (FIRM / 'build-driver.log').open('w') as lf:
        subprocess.run([sys.executable, '-u', str(bw)], check=True, stdout=lf, stderr=subprocess.STDOUT, timeout=450)

    fw = json.loads((UEFI / 'build-result.json').read_text())
    assert fw['status'] == 'complete' and fw['image_sha256'] == sha(UEFI / 'Image')
    img_len = (UEFI / 'Image').stat().st_size
    assert 0x80080000 + img_len < 0x83200000, f'Image too large: {0x80080000 + img_len:#x}'

    ram = UEFI / 'guest-ram.bin'
    with ram.open('xb') as stream:
        stream.truncate(4 << 30)
    env = dict(os.environ)
    env.pop('LD_LIBRARY_PATH', None)
    args = [
        '/usr/bin/qemu-system-aarch64', '-M', 'virt-5.2,gic-version=3,memory-backend=ram',
        '-cpu', 'cortex-a72', '-smp', '1', '-m', '4G', '-accel', 'tcg,thread=single,tb-size=16',
        '-object', f'memory-backend-file,id=ram,size=4G,mem-path={ram},share=on,prealloc=off',
        '-kernel', fw['image_path'], '-no-user-config', '-nodefaults', '-net', 'none',
        '-display', 'none', '-serial', 'none', '-monitor', 'none', '-no-reboot',
    ]
    with (UEFI / 'qemu-process.log').open('xb') as output, ram.open('rb') as memory:
        child = subprocess.Popen(args, env=env, start_new_session=True, stdout=output, stderr=output)
        try:
            end = time.monotonic() + 240
            while child.poll() is None and time.monotonic() < end:
                memory.seek(0xffcc0000 - 0x40000000)
                if b'XZPIOS_SONY_UEFI_QEMU_STOP_BEFORE_SCM' in memory.read(0x40000):
                    break
                time.sleep(0.25)
        finally:
            if child.poll() is None:
                os.killpg(child.pid, signal.SIGKILL)
            child.wait(timeout=5)
        memory.seek(0xffcc0000 - 0x40000000)
        raw = memory.read(0x40000)
        magic, start, size = struct.unpack_from('<III', raw)
        assert magic == 0x43474244 and start == size and size <= 0x40000 - 12, (hex(magic), start, size)
        console = UEFI / 'qemu-console.txt'
        console.write_bytes(raw[12:12 + size])
        (UEFI / 'qemu-console-retained.txt').write_bytes(raw[12:12 + size])
        memory.seek(0xffc00000 - 0x40000000)
        (UEFI / 'qemu-aux.bin').write_bytes(memory.read(0xc0000))
    ram.unlink()

    log = console.read_bytes()
    markers = [
        b'S2_KERNEL_COPY_BSS_PASS_M2RO83 segments=16',
        b'S2_XNU_BOOT_M2RO83', b'S2_XNU_RETURN_M2RO83 reason=0',
        b'XZPIOS_S2_XNU_RETURN_PASS_M2RO83',
        b'UI_APP_RETURN_M2RO83 status=Success', b'XZPIOS_SONY_UEFI_QEMU_STOP_BEFORE_SCM',
    ]
    missing = [m.decode() for m in markers if m not in log]
    assert not missing, f'Missing QEMU markers: {missing}'
    assert b'SONY_NPA_CAPTURE run=' + nonce.encode() + b' status=2 ' in log
    assert b'SONY_BOOT_LOGO_PANEL status=Success ' in log
    assert b'stage=arena-cleaned' in log
    assert b'SONY_DISPLAY_QEMU_PROTOCOL_SMOKE rc=0' in log
    assert b'XZPIOS_S2_NATIVE_EXCEPTION' not in log

    sys.path.insert(0, str(I / 'tools'))
    from m2_runtime_aux import decode_runtime
    from test_m2_aux_transport import linux_pstore_files
    aux = (UEFI / 'qemu-aux.bin').read_bytes()
    decoded = decode_runtime(linux_pstore_files(aux), bytes.fromhex(nonce), console=log)
    assert decoded['passed'] and decoded['kernel_log_verified'] and decoded['png_verified']
    assert b'loaded external trust cache module: 5' in decoded['kernel_log']
    assert b'loaded external trust cache module: 9' in decoded['kernel_log'], 'Module 9 (migrators+wallpaperctl) not loaded in QEMU!'
    assert b'XZPIOS_LOG_COALESCED source=AppleSEPKeyStore repeated_lines=0' in decoded['kernel_log']
    (UEFI / 'qemu-runtime-log.bin').write_bytes(decoded['kernel_log'])
    (UEFI / 'qemu-runtime-panel.png').write_bytes(decoded['png'])

    project = ROOT / 'ios18/m0-20261029/source'
    decoder = project / 'kernel/tools/lldbmacros/kcdata.py'
    subprocess.run(
        [sys.executable, str(I / 'tools/decode_native_qemu_evidence.py'),
         '--firmware', str(UEFI), '--output', str(FIRM / 'decoded'), '--decoder', str(decoder),
         '--run-id', nonce],
        check=True, timeout=75,
    )

    qemu = {
        'passed': True,
        'fd_sha256': fw['fd_sha256'],
        'run_id': nonce,
        'kernel_log_verified': True,
        'synthetic_png_verified': True,
        'all_10_trustcache_modules_loaded': True,
        'aux_sha256': sha(UEFI / 'qemu-aux.bin'),
        'console_sha256': sha(console),
        'image_bytes': img_len,
        'image_end': hex(0x80080000 + img_len),
    }
    (FIRM / 'qemu-result.json').write_text(json.dumps(qemu, indent=2) + '\n', encoding='utf-8')
    inputs_map = {p.relative_to(S).as_posix(): sha(p) for p in S.rglob('*') if p.is_file()}
    layout = dict(layout_doc, input_sha256=inputs_map, run_id=nonce, epoch=epoch)
    (UEFI / 'layout.json').write_text(json.dumps(layout, indent=2) + '\n', encoding='utf-8')
    gate = {
        'passed': True,
        'status': 'complete',
        'collection_sha256': sha(kernel_path),
        'run_id': nonce,
        'source_inputs_sha256': inputs_map,
        'qemu': qemu,
        'native_apfs_policy_instructions_unchanged': policy['native_apfs_policy_instructions_unchanged'],
    }
    (FIRM / 'native-runtime-gate.json').write_text(json.dumps(gate, indent=2) + '\n', encoding='utf-8')
    (FIRM / 'pack-result.json').write_text(json.dumps(dict(policy, status='complete', sha256=sha(kernel_path)), indent=2) + '\n', encoding='utf-8')

    ART.mkdir(parents=True)
    for name, path in {
        'build-result.json': UEFI / 'build-result.json',
        'Image': UEFI / 'Image',
        'layout.json': UEFI / 'layout.json',
        'kernelcache.m2-ro': kernel_path,
        'pid1.macho': pid1_path,
        'trustcache.bin': trust_path,
        'qemu-result.json': FIRM / 'qemu-result.json',
        'shell-overlay-result.json': NATIVE / 'shell-overlay-result.json',
        'display-touch-source.json': NATIVE / 'result.json',
        'pack-result.json': FIRM / 'pack-result.json',
        'native-runtime-gate.json': FIRM / 'native-runtime-gate.json',
        'native-decoder.json': FIRM / 'decoded/result.json',
        'source-image.json': R / 'ro83/source-image.json',
        'qemu-console.txt': console,
        'qemu-runtime-log.bin': UEFI / 'qemu-runtime-log.bin',
    }.items():
        shutil.copy2(path, ART / name)
    shutil.copy2(I / 'sony-touch-monitor', ART / 'sony-touch-monitor')
    shutil.copy2(I / 'sony-ui-control', ART / 'sony-ui-control')
    shutil.copy2(I / 'sony_ui_control_policy.py', ART / 'sony_ui_control_policy.py')
    shutil.copy2(HELPER / 'SonyDesktopControl.inc', ART / 'SonyDesktopControl.inc')
    shutil.copy2(HELPER / 'sony_ui_control.mm', ART / 'sony_ui_control.mm')
    shutil.copy2(ART_RO159 / 'SonySystemLog.inc', ART / 'SonySystemLog.inc')
    shutil.copy2(ART_RO159 / 'native-ls-contracts.json', ART / 'native-ls-contracts.json')

    pkg_tool = PKG / 'scripts/package_desktop_ro165-dualboot.py'
    pkg_tool.write_text(PACKAGE_RO163_SCRIPT, encoding='utf-8')
    subprocess.run([sys.executable, '-u', str(pkg_tool), '--candidate', 'm2-b4-ro165'], check=True, timeout=360)

    boot_img = ART / 'boot.img'
    assert boot_img.is_file() and boot_img.stat().st_size == 67108864
    readiness = {
        'passed': True,
        'candidate': 'ro165-dualboot',
        'run_id': nonce,
        'epoch': epoch,
        'boot_sha256': sha(boot_img),
        'image_sha256': sha(UEFI / 'Image'),
        'image_bytes': img_len,
        'image_end': hex(0x80080000 + img_len),
        'collection_sha256': sha(kernel_path),
        'trustcache_sha256': sha(trust_path),
        'trustcache_modules': 10,
        'sony_files_h_sha256': sha(sony_files_h),
        'extent_count': ext_meta['extent_count'],
        'container_bytes': ext_meta['bytes'],
        'persistent_direct_ufs': True,
        'physical_ephemeral_storage_omitted': True,
        'ram_cow': False, 'input_report_trace': True,
        'loader_return_after': 900,
        'cmd_used_bytes': cmd_bytes,
        'cmd_max_with_null': cmd_bytes + tail_bytes + 1,
        'qemu_passed': True,
    }
    (ART / 'ro165-dualboot-readiness.json').write_text(json.dumps(readiness, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(readiness, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
