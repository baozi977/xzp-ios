#!/usr/bin/env python3
"""Build ro176 kernelcache collection, apply integrated boot policies, and check stack-frame budgets."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

from env_config import CFG


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def scan_frames(otool: Path, bin_path: Path, env: dict[str, str]) -> dict[str, int]:
    dis = subprocess.check_output(
        [str(otool), '-s', '__TEXT_EXEC', '__text', '-vV', str(bin_path)],
        env=env, text=True, errors='replace', timeout=60,
    )
    cur = '<start>'
    by_fn: dict[str, int] = {}
    for line in dis.splitlines():
        if line and not line[0].isspace() and line.endswith(':'):
            cur = line[:-1]
            by_fn.setdefault(cur, 0)
        elif 'sp, sp, #' in line and 'sub' in line:
            m = re.search(r'sub\s+sp,\s+sp,\s+#(0x[0-9a-fA-F]+|\d+)', line)
            if m and int(m.group(1), 0) > by_fn.get(cur, 0):
                by_fn[cur] = int(m.group(1), 0)
    return by_fn


def find_frame(frames: dict[str, int], sub: str) -> tuple[str, int]:
    hits = sorted([(fn, sz) for fn, sz in frames.items() if sub in fn], key=lambda x: x[1], reverse=True)
    return hits[0] if hits else ('<not-found>', 0)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--sagit', type=Path, default=CFG.patched_sagit)
    ap.add_argument('--kernel', type=Path, default=CFG.work / 'persist-kernel/mach.development.sdm835.unstripped')
    ap.add_argument('--out', type=Path, default=CFG.work / 'ro176-collection')
    ap.add_argument('--trustcache', type=Path, required=True, help='Assembled 10-module trustcache.bin')
    args = ap.parse_args()

    sagit = args.sagit.resolve()
    out_dir = args.out.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(args.trustcache.resolve(), out_dir / 'trustcache.bin')

    worker = CFG.repo_root / 'scripts/retained_collection_worker.py'
    verifier = CFG.repo_root / 'scripts/verify_integrated_policy.py'
    subprocess.run([
        CFG.python, '-u', str(worker),
        '--sagit', str(sagit),
        '--kernel', str(args.kernel.resolve()),
        '--out', str(out_dir),
    ], check=True, timeout=900)
    subprocess.run([
        CFG.python, '-u', str(verifier),
        '--collection-dir', str(out_dir),
        '--sagit', str(sagit),
    ], check=True, timeout=600)

    kc = (out_dir / 'kernelcache.m2-ro').read_bytes()
    gpu_bin = out_dir / 'Extensions/QcomGPU.kext/Contents/MacOS/QcomGPU'
    usb_bin = out_dir / 'Extensions/QcomUSB.kext/Contents/MacOS/QcomUSB'
    assert len(kc) < 42 * 1024 * 1024
    for marker in (b'M2P_PERSIST_READY', b'M2P_RETURN_FLUSH', b'SONY_BOOT_PROGRESS_FRAME', b'utc_offset=%llu'):
        assert marker in kc, f'missing kernelcache marker {marker!r}'

    env = dict(os.environ)
    if CFG.compat_lib_dirs:
        env['LD_LIBRARY_PATH'] = ':'.join([*CFG.compat_lib_dirs, env.get('LD_LIBRARY_PATH', '')]).strip(':')
    otool = sagit / 'tools/prefix/bin/arm-apple-darwin11-otool'
    gf = scan_frames(otool, gpu_bin, env)
    uf = scan_frames(otool, usb_bin, env)
    _, sn_s = find_frame(gf, '__ZN7QcomGPU12submitNative')
    _, rj_s = find_frame(gf, 'retireJobs')
    _, fj_s = find_frame(gf, 'finishJob')
    _, rn_s = find_frame(uf, 'retireNub')
    assert 0 < sn_s <= 1024 and 0 < rj_s <= 384 and 0 < fj_s <= 512 and (sn_s + rj_s + fj_s) <= 1600, (sn_s, rj_s, fj_s)
    assert rn_s <= 512, rn_s

    res = {
        'passed': True,
        'collection_sha256': sha(out_dir / 'kernelcache.m2-ro'),
        'collection_bytes': len(kc),
        'trustcache_sha256': sha(out_dir / 'trustcache.bin'),
        'gpu_kext_sha256': sha(gpu_bin),
        'usb_kext_sha256': sha(usb_bin),
        'gpu_frames': {'submitNative': sn_s, 'retireJobs': rj_s, 'finishJob': fj_s, 'panic_chain_sum': sn_s + rj_s + fj_s},
        'usb_retireNub_frame': rn_s,
    }
    (out_dir / 'ro176-collection-summary.json').write_text(json.dumps(res, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(res, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
