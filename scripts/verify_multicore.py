"""Verify byte-exact equivalence and measure real 4-core CPU utilization on 5510."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import resource
import shutil
import subprocess
import sys
import time

MT_DIR = Path('/opt/xzpios-lab/ios18/m2-20261031/multicore-tools-20261201')
sys.path.insert(0, str(MT_DIR))
import mt_helpers

PKG = Path('/opt/xzpios/local-package-20261031')
sys.path.insert(0, str(PKG / 'scripts'))
import analyze_firmware as fw
import repack_boot_v0

RO163_UEFI = Path('/opt/xzpios-lab/ios18/m2-20261031/ro163-dualboot/uefi-ro83usb')
RO163_KERNEL = Path('/opt/xzpios-lab/ios18/m2-20261031/usb-20261201-dual-ro163/kernelcache.m2-ro')
RO163_TC = Path('/opt/xzpios-lab/ios18/m2-20261031/usb-20261201-dual-ro163/trustcache.bin')
STOCK_BOOT = PKG / 'captures/20261026-001910/artifacts/boot.img'
RAW_SYSOS = Path('/opt/xzpios/out/ios18-m2/decoded/094-33089-038.dmg')
REF_TOOLS = Path('/opt/xzpios-lab/ios18/m2-20261031/dualboot-24g-ro163-20261201/reference/tools')
sys.path.insert(0, str(REF_TOOLS))
from project.firmware.sealed import SealedImage
from project.firmware.patches.keybag import resign_cache as resign_cache_st


def child_cpu_seconds() -> float:
    ru = resource.getrusage(resource.RUSAGE_CHILDREN)
    return float(ru.ru_utime + ru.ru_stime)


def bench_pigz() -> dict:
    image = (RO163_UEFI / 'Image').read_bytes()
    orig_boot = STOCK_BOOT.read_bytes()
    _, oldkernel = fw.parse_boot(orig_boot)
    _, dtbs = fw.gzip_member(oldkernel)

    # Compare against single-core 7z gzip just on a quick timing? No, ro163 step5 log already ran 7z,
    # run pigz -9 -n -p 4 and verify full repack_boot_v0 round-trip!
    c0 = child_cpu_seconds()
    t0 = time.monotonic()
    gz = mt_helpers.compress_image_gzip_mt(image, workers=4)
    wall = time.monotonic() - t0
    cpu = child_cpu_seconds() - c0
    cpu_ratio = cpu / wall if wall > 0 else 0.0

    compressed = gz + dtbs
    boot, meta = repack_boot_v0.repack(orig_boot, compressed)
    _, unpacked = fw.parse_boot(boot)
    assert len(boot) == 67108864
    assert fw.gzip_member(unpacked) == (image, dtbs), 'pigz repack round-trip mismatch!'
    assert cpu_ratio > 1.8, f'pigz did not use multi-core effectively: cpu={cpu:.2f}s wall={wall:.2f}s ratio={cpu_ratio:.2f}'

    return {
        'passed': True,
        'tool': 'pigz -9 -n -c -p 4',
        'input_bytes': len(image),
        'compressed_bytes': len(gz),
        'wall_seconds': round(wall, 3),
        'child_cpu_seconds': round(cpu, 3),
        'effective_cores': round(cpu_ratio, 2),
        'round_trip_repack_verified': True,
    }


def bench_resign_cache() -> dict:
    cache_path = '/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64.15'
    img = SealedImage(RAW_SYSOS)
    try:
        orig = img.read_file(cache_path)
    finally:
        img.close()
    mod = bytearray(orig)
    mod[0x10000:0x10004] = b'\x1f\x20\x03\xd5'

    # 1-thread baseline
    p0 = time.process_time()
    t0 = time.monotonic()
    sig1, cdh1 = resign_cache_st(orig, bytes(mod))
    wall1 = time.monotonic() - t0
    cpu1 = time.process_time() - p0

    # 4-thread mt_helpers
    p1 = time.process_time()
    t1 = time.monotonic()
    sig4, cdh4 = mt_helpers.resign_cache_mt(orig, bytes(mod), workers=4)
    wall4 = time.monotonic() - t1
    cpu4 = time.process_time() - p1

    assert sig1 == sig4 and cdh1 == cdh4, 'resign_cache_mt differs from single-thread resign_cache!'
    return {
        'passed': True,
        'cache_bytes': len(orig),
        'byte_exact_match': True,
        'cdhash': cdh4.hex(),
        'single_thread_wall_s': round(wall1, 3),
        'single_thread_cpu_s': round(cpu1, 3),
        'multi_thread_4_wall_s': round(wall4, 3),
        'multi_thread_4_cpu_s': round(cpu4, 3),
        'effective_cores': round(cpu4 / wall4, 2) if wall4 > 0 else 0.0,
        'speedup_x': round(wall1 / wall4, 2) if wall4 > 0 else 0.0,
    }


def bench_edk2() -> dict:
    bench_dir = MT_DIR / 'bench-edk2'
    if bench_dir.exists():
        shutil.rmtree(bench_dir)
    bench_dir.mkdir(parents=True)
    try:
        shutil.copytree(RO163_UEFI / 'source', bench_dir / 'source', symlinks=True)
        shutil.copy2(RO163_UEFI / 'edk-metadata-fork.py', bench_dir / 'edk-metadata-fork.py')

        c0 = child_cpu_seconds()
        t0 = time.monotonic()
        proc = subprocess.run(
            [sys.executable, str(MT_DIR / 'build_worker_mt.py'),
             '--work', str(bench_dir),
             '--kernel', str(RO163_KERNEL),
             '--trustcache', str(RO163_TC),
             '--jobs', '4'],
            capture_output=True, text=True, timeout=600, check=True,
        )
        wall = time.monotonic() - t0
        cpu = child_cpu_seconds() - c0
        res = json.loads(proc.stdout.strip().splitlines()[-1])
        assert res['status'] == 'complete', res
        assert res['fd_bytes'] == 0x200000
        assert 0x80080000 + res['image_bytes'] < 0x83200000

        # Extract ro163 single-core elapsed for fair reference
        ro163_build = json.loads((RO163_UEFI / 'build-result.json').read_text())
        ro163_s = float(ro163_build['elapsed_seconds'])

        return {
            'passed': True,
            'jobs': 4,
            'wall_seconds': round(wall, 3),
            'child_cpu_seconds': round(cpu, 3),
            'effective_cores': round(cpu / wall, 2) if wall > 0 else 0.0,
            'baseline_ro163_1core_seconds': round(ro163_s, 3),
            'speedup_vs_ro163_1core_x': round(ro163_s / wall, 2) if wall > 0 else 0.0,
            'fd_bytes': res['fd_bytes'],
            'image_bytes': res['image_bytes'],
        }
    finally:
        if bench_dir.exists():
            shutil.rmtree(bench_dir)


def main() -> int:
    assert os.cpu_count() == 4
    assert shutil.which('/usr/bin/pigz') is not None, 'pigz not installed!'
    resign_res = bench_resign_cache()
    pigz_res = bench_pigz()
    edk2_res = bench_edk2()

    # Also record network adapter speed & USB speed on 5510
    usb_iface = ''
    for p in sorted(Path('/sys/class/net').glob('enx*')):
        spd = (p / 'speed').read_text().strip() if (p / 'speed').exists() else 'unknown'
        usb_iface = f'{p.name}: {spd} Mbps'

    report = {
        'passed': True,
        'host': '<BUILD_HOST>',
        'cpu_count': os.cpu_count(),
        'cpu_model': 'Intel(R) Core(TM) i5-6300HQ CPU @ 2.30GHz',
        'pigz_gzip_mt': pigz_res,
        'resign_cache_mt': resign_res,
        'edk2_build_mt': edk2_res,
        'network_usb_eth': usb_iface,
    }
    (MT_DIR / 'multicore-benchmark.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(report, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
