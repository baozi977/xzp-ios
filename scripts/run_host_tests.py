#!/usr/bin/env python3
"""Compile & run XZPIOS host unit tests with ASan + UBSan (--standalone or --all with --patched-sagit)."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

from env_config import CFG


def fnv1a_32(data: bytes, h: int = 2166136261) -> int:
    for b in data:
        h = ((h ^ b) * 16777619) & 0xffffffff
    return h


def build_synthetic_shell_overlay_fixtures(tmp: Path) -> tuple[Path, int, Path]:
    """Synthesize a valid 2-page APFSCWZ1 overlay payload and raw delta fixture for runtime verification."""
    block_size = 4096
    count = 2
    image_bytes = 4 * block_size
    primary = bytes([0xA5]) * block_size
    pages = [bytes([(0x11 + i) & 0xff]) * block_size for i in range(count)]

    delta_buf = bytearray(struct.pack('<8sQQ', b'APFSPAT1', image_bytes, count))
    legacy = fnv1a_32(b'APFSCOW1')
    legacy = fnv1a_32(struct.pack('<QQ', image_bytes, count), legacy)
    records = bytearray()
    for blk, page in enumerate(pages):
        delta_buf.extend(struct.pack('<Q', blk))
        delta_buf.extend(page)
        legacy = fnv1a_32(struct.pack('<Q', blk), legacy)
        legacy = fnv1a_32(page, legacy)
        # Single literal-only LZ4 block: token 0xf0 + 16*255 + 1 = 4096 literals
        comp = bytes([0xF0]) + b'\xff' * 16 + b'\x01' + page
        records.extend(struct.pack('<QII', blk, len(comp), fnv1a_32(page)))
        records.extend(comp)

    header = struct.pack('<8sQQII', b'APFSCWZ1', image_bytes, count, legacy, 32)
    payload_path = tmp / 'synthetic-overlay.bin'
    delta_path = tmp / 'synthetic-shell.delta'
    payload_path.write_bytes(primary + header + bytes(records))
    delta_path.write_bytes(bytes(delta_buf))
    return payload_path, count, delta_path


def run_one_c_test(src: Path, includes: list[Path], out_bin: Path, defines: list[str] | None = None,
                   run_args: list[str] | None = None) -> None:
    cc = 'gcc' if src.suffix == '.c' else 'g++'
    std = '-std=c11' if src.suffix == '.c' else '-std=c++17'
    cmd = [
        cc, std, '-O2', '-Wall', '-Wextra', '-Werror',
        '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
        *(defines or []),
        *['-I' + str(d) for d in includes],
        str(src), '-lm', '-o', str(out_bin),
    ]
    try:
        subprocess.run(cmd, check=True, timeout=60)
        res = subprocess.run([str(out_bin), *(run_args or [])], capture_output=True, text=True, check=True, timeout=30)
    except subprocess.CalledProcessError as exc:
        if exc.stdout:
            print(exc.stdout, file=sys.stderr)
        if exc.stderr:
            print(exc.stderr, file=sys.stderr)
        raise
    out = res.stdout.strip().splitlines()
    print(f'[PASS] {src.name}: {out[-1] if out else "ok"}', flush=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument('--standalone', action='store_true', default=True, help='Run tests self-contained in this repo (default)')
    mode.add_argument('--all', action='store_true', help='Run --standalone plus tests needing a patched ios_sagit tree')
    ap.add_argument('--patched-sagit', type=Path, default=None, help='Path to patched ios_sagit tree (required by --all)')
    args = ap.parse_args()

    if args.all and not args.patched_sagit:
        ap.error('--all requires --patched-sagit <dir>')

    repo = CFG.repo_root
    drv_tests = repo / 'drivers/tests'
    kern_tests = repo / 'kernel/tests'
    uefi_tools = repo / 'uefi/tools'
    uefi_probe = repo / 'uefi/SonyProbe'

    inc_standalone = [
        drv_tests,
        drv_tests / 'generated',
        repo / 'drivers/sony/include',
        repo / 'drivers/sony/display/SonyNativeDisplay',
        repo / 'drivers/sony/input/SonyRMIHID',
        repo / 'drivers/sony/storage/SonyUFSImage',
        repo / 'drivers/sony/QcomUSB',
        repo / 'drivers/sony/QcomGPU',
        repo / 'drivers/sony/tools/gpuctl',
        repo / 'kernel/sony/osfmk/arm64',
        repo / 'kernel/sony/iokit/Kernel',
        uefi_probe,
    ]

    standalone_tests = [
        (drv_tests / 'test_boot_progress.cpp', None),
        (drv_tests / 'test_completed_frame.c', None),
        (drv_tests / 'test_ro174_gmem_policy.cpp', None),
        (drv_tests / 'test_sony_display_cadence_ro175.cpp', None),
        (drv_tests / 'test_sony_display_pixels.cpp', None),
        (drv_tests / 'test_sony_f12_attention.cpp', None),
        (drv_tests / 'test_sony_gpu_providers.c', ['-DSONY_USB_GIC_HANDLE=1u']),
        (drv_tests / 'test_sony_touch_ctl_r23.cpp', None),
        (drv_tests / 'test_sony_usb_diagnostic.cpp', None),
        (drv_tests / 'test_sony_usb_isolation.cpp', None),
        (drv_tests / 'test_sony_usb_retained.cpp', None),
        (drv_tests / 'test_sony_wled_sample.c', None),
        (drv_tests / 'test_tap_to_wake.cpp', None),
        (kern_tests / 'test_retained_aks_log.c', None),
        (kern_tests / 'test_sony_aks_lab_state.cpp', None),
        (uefi_tools / 'test_sony_usb_touch_tree.c', None),
    ]

    passed = 0
    with tempfile.TemporaryDirectory(prefix='xzpios-host-tests-') as td:
        tmp = Path(td)
        for src, defs in standalone_tests:
            run_one_c_test(src, inc_standalone, tmp / src.stem, defines=defs)
            passed += 1

        ov_payload, ov_count, ov_delta = build_synthetic_shell_overlay_fixtures(tmp)
        run_one_c_test(
            drv_tests / 'test_sony_usb_shell_overlay.cpp',
            inc_standalone,
            tmp / 'test_sony_usb_shell_overlay',
            run_args=[str(ov_payload), str(ov_count), str(ov_delta)],
        )
        passed += 1

        # Python UEFI AUX transport test (compile portable C writer from uefi/tools)
        aux_writer = tmp / 'aux-writer'
        subprocess.run([
            'gcc', '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
            '-I' + str(uefi_probe),
            str(uefi_tools / 'aux_writer_test.c'),
            '-o', str(aux_writer),
        ], check=True, timeout=60)
        res = subprocess.run([
            sys.executable, str(uefi_tools / 'test_m2_aux_transport.py'),
            '--writer', str(aux_writer),
            '--out', str(tmp / 'aux-out'),
        ], capture_output=True, text=True, check=True, timeout=60)
        res_json = json.loads(res.stdout)
        assert res_json.get('passed') is True, res.stdout
        print(f"[PASS] test_m2_aux_transport.py: cases={res_json.get('case_count')}", flush=True)
        passed += 1

        if args.all:
            sagit = args.patched_sagit.resolve()
            inc_all = [
                drv_tests,
                drv_tests / 'generated',
                sagit / 'drivers/include',
                sagit / 'drivers/display/SonyNativeDisplay',
                sagit / 'drivers/input/SonyRMIHID',
                sagit / 'drivers/storage/SonyUFSImage',
                sagit / 'drivers/bus/QcomUSB',
                sagit / 'drivers/gpu/QcomGPU',
                sagit / 'tools/gpuctl',
                *inc_standalone[2:],
            ]
            sagit_tests = [
                drv_tests / 'test_display_te_hw_r27.cpp',
                drv_tests / 'test_ro170_gpu_ro172a.cpp',
                drv_tests / 'test_ro172a_gmem.cpp',
                drv_tests / 'test_ro173_gmem_policy.cpp',
                drv_tests / 'test_ro174_kernel_opt.cpp',
                drv_tests / 'test_ro175_gmem.cpp',
                drv_tests / 'test_ro176_gmem_spill_and_completion.cpp',
            ]
            for src in sagit_tests:
                run_one_c_test(src, inc_all, tmp / src.stem)
                passed += 1

            cb_env = dict(os.environ, PYTHONPATH=str(drv_tests), XZPIOS_PATCHED_SAGIT=str(sagit))
            cc = shutil.which('clang++') or shutil.which('g++') or 'g++'
            subprocess.run([
                sys.executable, str(drv_tests / 'test_click_black.py'),
                '--source', str(sagit / 'drivers/display/SonyNativeDisplay/SonyNativeDisplay.cpp'),
                '--compiler', cc,
                '--output', str(tmp / 'click-black-out'),
            ], env=cb_env, check=True, timeout=60)
            print('[PASS] test_click_black.py', flush=True)
            passed += 1

    print(f'HOST_TESTS_COMPLETE passed={passed} failed=0 mode={"all" if args.all else "standalone"}', flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
