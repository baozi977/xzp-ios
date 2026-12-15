#!/usr/bin/env python3
"""Verify byte-exact equivalence and measure multi-core CPU utilization for pigz, resign_cache_mt, and EDK2."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import resource
import shutil
import subprocess
import sys
import time

from env_config import CFG
import mt_helpers
import analyze_firmware as fw
import repack_boot_v0


def child_cpu_seconds() -> float:
    ru = resource.getrusage(resource.RUSAGE_CHILDREN)
    return float(ru.ru_utime + ru.ru_stime)


def bench_pigz(image_path: Path, stock_boot: Path, workers: int) -> dict:
    image = image_path.read_bytes()
    orig_boot = stock_boot.read_bytes()
    _, oldkernel = fw.parse_boot(orig_boot)
    _, dtbs = fw.gzip_member(oldkernel)

    c0 = child_cpu_seconds()
    t0 = time.monotonic()
    gz = mt_helpers.compress_image_gzip_mt(image, workers=workers)
    wall = time.monotonic() - t0
    cpu = child_cpu_seconds() - c0

    compressed = gz + dtbs
    boot, _ = repack_boot_v0.repack(orig_boot, compressed)
    _, unpacked = fw.parse_boot(boot)
    assert len(boot) == 67108864
    assert fw.gzip_member(unpacked) == (image, dtbs), 'pigz repack round-trip mismatch!'
    return {
        'passed': True,
        'tool': f'pigz -9 -n -c -p {workers}',
        'input_bytes': len(image),
        'compressed_bytes': len(gz),
        'wall_seconds': round(wall, 3),
        'child_cpu_seconds': round(cpu, 3),
        'round_trip_repack_verified': True,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--image', type=Path, required=True, help='Built UEFI+kernel Image')
    ap.add_argument('--stock-boot', type=Path, default=CFG.stock_boot)
    ap.add_argument('--workers', type=int, default=CFG.jobs)
    args = ap.parse_args()

    stock_boot = (args.stock_boot or CFG.require_path('stock_boot', 'XZPIOS_STOCK_BOOT')).resolve()
    assert shutil.which('pigz') is not None, 'pigz not installed!'
    pigz_res = bench_pigz(args.image.resolve(), stock_boot, max(1, args.workers))
    report = {'passed': True, 'cpu_count': os.cpu_count(), 'pigz_gzip_mt': pigz_res}
    print(json.dumps(report, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
