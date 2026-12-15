#!/usr/bin/env python3
"""Link the persistent dual-storage Sony kernel, patched kexts, and 10-module trustcache."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys

from env_config import CFG


def load_toolchain(sagit: Path):
    spec = importlib.util.spec_from_file_location('toolchain', sagit / 'scripts/toolchain.py')
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run_host_test(cmd: list[str], env: dict[str, str] | None = None) -> None:
    subprocess.run(cmd, env=env, check=True, timeout=60)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--sagit', type=Path, default=CFG.patched_sagit)
    ap.add_argument('--kernel', type=Path, default=CFG.work / 'persist-kernel/mach.development.sdm835.unstripped')
    ap.add_argument('--out', type=Path, default=CFG.work / 'ro176-collection')
    ap.add_argument('--native-kc', type=Path, default=None, help='Reference Apple iPad7c kernelcache for KPI extraction')
    args = ap.parse_args()

    sagit = args.sagit.resolve()
    kernel = args.kernel.resolve()
    out_dir = args.out.resolve()
    assert kernel.is_file(), f'Missing built kernel {kernel}'
    out_dir.mkdir(parents=True, exist_ok=True)

    tc = load_toolchain(sagit)
    if args.native_kc:
        tc.NATIVE_KERNELCACHE = args.native_kc.resolve()
    tc.DRIVER_OUTPUT = out_dir / 'Extensions'

    env = dict(os.environ)
    if CFG.compat_lib_dirs:
        env['LD_LIBRARY_PATH'] = ':'.join([*CFG.compat_lib_dirs, env.get('LD_LIBRARY_PATH', '')]).strip(':')
    if CFG.llvm_bin:
        env['PATH'] = CFG.llvm_bin + ':' + env.get('PATH', '')
    os.environ.update(env)

    driver_tests = CFG.repo_root / 'drivers/tests'
    test_build = out_dir / 'host-tests'
    test_build.mkdir(exist_ok=True)
    run_host_test([
        'g++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
        '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
        '-I' + str(sagit / 'drivers/display/SonyNativeDisplay'),
        '-I' + str(sagit / 'drivers/include'),
        str(driver_tests / 'test_display_te_hw_r27.cpp'), '-o', str(test_build / 'test_display_te_hw_r27'),
    ])
    run_host_test([str(test_build / 'test_display_te_hw_r27')])

    orig_flags = tc.driver_compile_flags
    tc.driver_compile_flags = lambda: ['-I' + str(sagit / 'drivers/include'), *orig_flags()]

    orig_kpi = tc.driver_kpi_patterns
    def ro176_kpi_patterns(libraries):
        pats = list(orig_kpi(libraries))
        if 'com.apple.kpi.private' in libraries:
            pats.extend(['_sony_m2_image_write', '_sony_m2_image_sync', '_sony_m2_image_bytes'])
        return pats
    tc.driver_kpi_patterns = ro176_kpi_patterns

    config = tc.driver_configuration()
    sources = tc.driver_sources()
    roots = list(dict.fromkeys([
        *(config['collections']['gpu']['roots']),
        'org.darwin.driver.QcomUSB',
        'org.darwin.driver.QcomBattery',
        'org.darwin.driver.QcomSCM',
        'com.apple.driver.AppleUSBDeviceMux',
        'org.darwin.driver.GenericClockController',
        'org.darwin.driver.QcomPowerController',
        'org.darwin.driver.QcomOSM',
        'org.darwin.driver.QcomButtons',
        'org.darwin.driver.QcomGPU',
        'org.darwin.driver.QcomGPUCC',
        'org.xzpios.driver.SonyNativeDisplay',
    ]))
    config['collections']['sony-usb-console-candidate'] = {'roots': roots, 'tests': ['usb-cdc', 'usb-console']}
    tc.driver_sources = lambda: sources
    tc.driver_configuration = lambda: config

    raw_out = out_dir / 'kernelcache.sony-usb'
    tc.pack_drivers(CFG.jobs, 'sony-usb-console-candidate', output=raw_out, local_kernel=kernel)
    manifest = json.loads(Path(str(raw_out) + '.manifest.json').read_text(encoding='utf-8'))
    verified = json.loads(Path(str(raw_out) + '.verification.json').read_text(encoding='utf-8'))
    assert verified['status'] == 'passed' and manifest['output_sha256'] == sha(raw_out)

    result = {
        'status': 'complete',
        'passed': True,
        'collection_sha256': sha(raw_out),
        'local_kernel_sha256': sha(kernel),
        'bundle_count': len(manifest['bundle_order']),
    }
    (out_dir / 'result.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(result, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
