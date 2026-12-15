#!/usr/bin/env python3
"""Build persistent UFS-backed SDM835 XNU kernel from patched ios_sagit + kernel/patches."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys

from env_config import CFG


REQUIRED_SYMBOLS = (
    '_sony_m2_image_open',
    '_sony_m2_image_read',
    '_sony_m2_image_write',
    '_sony_m2_image_sync',
    '_sony_m2_image_bytes',
    '_sony_m2_persist_flush_for_return',
    '_ufshc_write',
    '_ufshc_sync',
    '_ufshc_set_write_extents',
)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--sagit', type=Path, default=CFG.patched_sagit)
    ap.add_argument('--work', type=Path, default=CFG.work / 'persist-kernel')
    ap.add_argument('--jobs', type=int, default=CFG.jobs)
    args = ap.parse_args()

    sagit = args.sagit.resolve()
    work = args.work.resolve()
    work.mkdir(parents=True, exist_ok=True)

    worker = CFG.repo_root / 'scripts/sony_usb_kernel_worker.py'
    subprocess.run([
        CFG.python, '-Bu', str(worker),
        '--sagit', str(sagit),
        '--work', str(work),
        '--jobs', str(args.jobs),
    ], check=True, timeout=1800)

    mach_out = work / 'mach.development.sdm835.unstripped'
    assert mach_out.is_file()
    spec = importlib.util.spec_from_file_location('sony_xnu_toolchain', sagit / 'scripts/toolchain.py')
    assert spec and spec.loader
    tc = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tc)

    env = dict(os.environ)
    if CFG.compat_lib_dirs:
        env['LD_LIBRARY_PATH'] = ':'.join([*CFG.compat_lib_dirs, env.get('LD_LIBRARY_PATH', '')]).strip(':')
    nm_out = subprocess.check_output([str(tc.BIN / 'arm-apple-darwin11-nm'), '-j', '-U', str(mach_out)], env=env, text=True).splitlines()
    for sym in REQUIRED_SYMBOLS:
        assert sym in nm_out, f'Missing kernel symbol {sym}'

    rcpt = {
        'passed': True,
        'kernel_dir': str(work),
        'kernel_path': str(mach_out),
        'kernel_sha256': hashlib.sha256(mach_out.read_bytes()).hexdigest(),
        'verified_symbols': list(REQUIRED_SYMBOLS),
    }
    (work / 'persist-kernel-receipt.json').write_text(json.dumps(rcpt, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(rcpt, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
