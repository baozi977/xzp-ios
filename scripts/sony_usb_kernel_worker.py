#!/usr/bin/env python3
"""Parameterizable worker compiling Sony CDC console & persistent dual-storage hooks into patched XNU."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

from env_config import CFG


def sha(raw: bytes) -> str:
    return hashlib.sha256(raw).hexdigest()


def edit(source: str, anchor: str, value: str) -> str:
    assert source.count(anchor) == 1, f'Expected unique anchor: {anchor!r}'
    return source.replace(anchor, value)


def run_build_cmd(cmd: list[str | Path], env: dict[str, str], timeout: int, log: Path) -> None:
    with log.open('wb') as out:
        subprocess.run([str(x) for x in cmd], env=env, stdout=out, stderr=subprocess.STDOUT, check=True, timeout=timeout)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--sagit', type=Path, default=CFG.patched_sagit)
    ap.add_argument('--work', type=Path, default=CFG.work / 'persist-kernel')
    ap.add_argument('--mux-stackshots', action='store_true')
    ap.add_argument('--jobs', type=int, default=CFG.jobs)
    options = ap.parse_args()

    sagit = options.sagit.resolve()
    work = options.work.resolve()
    work.mkdir(parents=True, exist_ok=True)
    kernel_tests = CFG.repo_root / 'kernel/tests'

    env = dict(os.environ)
    if CFG.compat_lib_dirs:
        env['LD_LIBRARY_PATH'] = ':'.join([*CFG.compat_lib_dirs, env.get('LD_LIBRARY_PATH', '')]).strip(':')
    os.environ.update(env)

    pe = sagit / 'kernel/pexpert/arm/pe_serial.c'
    usb_ring = sagit / 'kernel/pexpert/pexpert/arm/usb_console.h'
    process_monitor = sagit / 'kernel/bsd/dev/sony_m2_readprobe.c'
    return_source = sagit / 'kernel/osfmk/arm64/sony_m1_return.c'
    user_client = sagit / 'kernel/iokit/Kernel/IOUserClient.cpp'

    original = pe.read_bytes()
    original_ring = usb_ring.read_bytes()
    setup_original = process_monitor.read_bytes() if process_monitor.is_file() else None
    return_original = return_source.read_bytes() if return_source.is_file() else None
    user_client_original = user_client.read_bytes() if user_client.is_file() else None

    replay = sagit / 'kernel/pexpert/arm/SonyUsbBootLogFormat.h'
    if not replay.is_file():
        replay = CFG.repo_root / 'uefi/SonyProbe/SonyUsbBootLogFormat.h'
    replay_header = pe.with_name('SonyUsbBootLogFormat.h')
    retained_filter = sagit / 'kernel/osfmk/arm64/SonyRetainedAksLog.h'
    filter_header = return_source.with_name('SonyRetainedAksLog.h')
    aks_h = sagit / 'kernel/iokit/Kernel/SonyAksLabState.h'
    aks_inc = sagit / 'kernel/iokit/Kernel/SonyAksLabState.inc'

    result: dict = {'status': 'running', 'physical_usb_tested': False}
    replay_installed = False
    filter_installed = False
    installed_aks_headers: list[Path] = []
    monitor_original: bytes | None = None

    try:
        orig_text = original.decode(errors='replace')
        source = original.decode()
        if 'sony_usb_console_select' not in orig_text:
            source = edit(source, 'static struct usb_console_buffer usb_console;\n', '''static struct usb_console_buffer usb_console;
static char sony_usb_run[33];
static bool sony_usb_tx_started;
static bool sony_usb_live_queued;

static void
sony_usb_console_select(void)
{
    const DeviceTreeNode *chosen;
    const char *run;
    unsigned length;
    if (SecureDTFindNodeWithStringProperty("name", "chosen", &chosen) != kSuccess ||
        SecureDTGetProperty(chosen, "sony-usb-cdc-run", (const void **)&run, &length) != kSuccess ||
        length != sizeof(sony_usb_run) || run[32] != '\\0')
        return;
    for (unsigned i = 0; i < 32; ++i) {
        if (!((run[i] >= '0' && run[i] <= '9') || (run[i] >= 'a' && run[i] <= 'f')))
            return;
    }
    memcpy(sony_usb_run, run, sizeof(sony_usb_run));
    usb_console_select(&usb_console, true);
    const char *prefix = "SONY_USB_CDC_EARLY run=";
    for (const char *p = prefix; *p; ++p)
        usb_console_putc(&usb_console, *p);
    for (const char *p = sony_usb_run; *p; ++p)
        usb_console_putc(&usb_console, *p);
    usb_console_putc(&usb_console, '\\n');
}
''')
            source = edit(source, 'return usb_console_read_tx(&usb_console, bytes, count);', '''unsigned copied = usb_console_read_tx(&usb_console, bytes, count);
    if (copied) {
        __atomic_store_n(&sony_usb_tx_started, true, __ATOMIC_RELEASE);
        return copied;
    }
    static const char prefix[] = "SONY_USB_CDC_LIVE run=";
    const unsigned bytes_needed = sizeof(prefix) - 1 + sizeof(sony_usb_run);
    if (!bytes || count < bytes_needed || !usb_console.selected ||
        !__atomic_load_n(&usb_console.online, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&sony_usb_tx_started, __ATOMIC_ACQUIRE) ||
        __atomic_exchange_n(&sony_usb_live_queued, true, __ATOMIC_ACQ_REL))
        return 0;
    memcpy(bytes, prefix, sizeof(prefix) - 1);
    memcpy((char *)bytes + sizeof(prefix) - 1, sony_usb_run, sizeof(sony_usb_run) - 1);
    ((char *)bytes)[bytes_needed - 1] = '\\n';
    return bytes_needed;''')
            source = edit(source, '    uart_initted = true; serial_do_transmit = 1; return 1;',
                          '    if (!uart_initted) sony_usb_console_select();\n'
                          '    uart_initted = true;\n    serial_do_transmit = 1;\n    return 1;')
            source = edit(source, '    (void)poll; xzpios_m1_log_putc(c);',
                          '    (void)poll;\n    xzpios_m1_log_putc(c);\n    usb_console_putc(&usb_console, c);')
            source = edit(source, '    while (*str) xzpios_m1_log_putc(*str++);',
                          '    while (*str) uart_putc_options(*str++, true);')

            if replay.is_file():
                source = edit(source, 'static struct usb_console_buffer usb_console;',
                              '#include "SonyUsbBootLogFormat.h"\nstatic struct usb_console_buffer usb_console;')
                source = edit(source, '    usb_console_select(&usb_console, true);', '''    usb_console_select(&usb_console, true);
    const SonyUsbBootLogPacket *log = NULL;
    unsigned log_size = 0;
    if (SecureDTGetProperty(chosen, SONY_USB_BOOT_LOG_PROPERTY, (const void **)&log, &log_size) == kSuccess &&
        SonyUsbBootLogValid(log, log_size)) {
        for (const char *p = "SONY_USB_UEFI_BEGIN run="; *p; ++p) usb_console_putc(&usb_console, *p);
        for (const char *p = sony_usb_run; *p; ++p) usb_console_putc(&usb_console, *p);
        usb_console_putc(&usb_console, '\\n');
        for (unsigned i = 0; i < log->used; ++i) usb_console_putc(&usb_console, log->bytes[i]);
        for (const char *p = "\\nSONY_USB_UEFI_END\\n"; *p; ++p) usb_console_putc(&usb_console, *p);
    }''')

        if user_client_original is not None and aks_h.is_file() and aks_inc.is_file():
            subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I' + str(aks_h.parent),
                            str(kernel_tests / 'test_sony_aks_lab_state.cpp'), '-o', str(work / 'test_sony_aks_lab_state')],
                           check=True, timeout=45)
            subprocess.run([str(work / 'test_sony_aks_lab_state')], check=True, timeout=20)

        if return_original is not None and retained_filter.is_file() and 'sony_retained_aks_putc' not in return_original.decode(errors='replace'):
            subprocess.run(['gcc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I' + str(retained_filter.parent),
                            str(kernel_tests / 'test_retained_aks_log.c'), '-o', str(work / 'test_retained_aks_log')],
                           check=True, timeout=45)
            subprocess.run([str(work / 'test_retained_aks_log')], check=True, timeout=30)

        if 'sony_usb_console_select' not in orig_text:
            pe.write_text(source, encoding='utf-8')
        if replay.is_file() and not replay_header.exists():
            shutil.copy2(replay, replay_header)
            replay_installed = True
        if '#define USB_CONSOLE_TX_BYTES 65536u' in original_ring.decode(errors='replace'):
            usb_ring.write_text(
                original_ring.decode().replace('#define USB_CONSOLE_TX_BYTES 65536u', '#define USB_CONSOLE_TX_BYTES (1024u * 1024u)'),
                encoding='utf-8',
            )

        spec = importlib.util.spec_from_file_location('sony_xnu_toolchain', sagit / 'scripts/toolchain.py')
        assert spec and spec.loader
        tc = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(tc)
        assert tc.KERNEL_FILE == 'mach.development.sdm835'
        run_build_cmd(['make', '-C', tc.SRC, f'-j{max(1, options.jobs)}', 'build', *tc.make_args(max(1, options.jobs))],
                      env=env, timeout=1500, log=work / 'kernel-build.log')
        config = tc.CONFIG / (tc.KERNEL_FILE + '.unstripped')
        output = work / 'mach.development.sdm835.unstripped'
        shutil.copy2(config, output)
        data = output.read_bytes()
        exports = subprocess.check_output([str(tc.BIN / 'arm-apple-darwin11-nm'), '-j', '-U', str(output)], env=env, text=True)
        for label in ('_ml_usb_console_read_tx', '_ml_usb_console_write_rx', '_ml_usb_console_set_enabled'):
            assert label in exports.splitlines(), f'Missing symbol {label}'
        for tag in (b'SONY_USB_CDC_EARLY run=', b'SONY_USB_CDC_LIVE run=', b'sony-usb-cdc-run'):
            assert tag in data, f'Missing tag {tag!r}'
        result.update(status='complete', passed=True, kernel_sha256=sha(data))
    except BaseException as exc:
        result.update(status='failed', error=repr(exc))
        raise
    finally:
        pe.write_bytes(original)
        usb_ring.write_bytes(original_ring)
        if replay_installed and replay_header.exists():
            replay_header.unlink()
        if filter_installed and filter_header.exists():
            filter_header.unlink()
        for hdr in installed_aks_headers:
            if hdr.exists():
                hdr.unlink()
        if monitor_original is not None:
            process_monitor.write_bytes(monitor_original)
        if setup_original is not None:
            process_monitor.write_bytes(setup_original)
        if return_original is not None:
            return_source.write_bytes(return_original)
        if user_client_original is not None:
            user_client.write_bytes(user_client_original)
        (work / 'result.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
