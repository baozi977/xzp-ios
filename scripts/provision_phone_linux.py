#!/usr/bin/env python3
"""Direct USB 3.0 in-place 24 GiB APFS provisioning to Android /data/xzpios/ios18-dual-24g.apfs."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import shlex
import subprocess
import time

from env_config import CFG


SERIAL = CFG.adb_serial
PHONE_IMG = '/data/xzpios/ios18-dual-24g.apfs'
FIXTURE_PATH = '/data/xzpios-stage4/read-fixture.bin'

EXPECTED_BOOT_SHA = '4d3dd1eee8df36bdb6b85198bb478e1f3173af89d791f12ace257ec63cb731e1'
EXPECTED_FOTA_SHA = '019d60fbef413647f2a49c1391d12d64771a63813d8cbcbbbaa30429f112b985'
EXPECTED_FIXTURE_SHA = 'ca403b5c25172fddc20b64fc9eb03aeadb2a84fa8b1fbfee9f90c8e2ebf509e7'

PART_FIRST_LBA = 270601
PART_BLOCKS = 13296370
FIXTURE_LBA = 12886665
FIXTURE_BLOCKS = 16


def adb_shell(cmd: str, timeout: int = 120) -> str:
    res = subprocess.run([CFG.adb, '-s', SERIAL, 'shell', cmd], capture_output=True, text=True, timeout=timeout)
    if res.returncode != 0:
        raise RuntimeError(f'adb shell failed ({res.returncode}): {cmd}\nSTDOUT: {res.stdout}\nSTDERR: {res.stderr}')
    return res.stdout


def adb_su(cmd: str, timeout: int = 120) -> str:
    return adb_shell('su -c ' + shlex.quote(cmd), timeout=timeout)


def check_phone_baseline() -> dict[str, str]:
    state = subprocess.run([CFG.adb, '-s', SERIAL, 'get-state'], capture_output=True, text=True, check=True, timeout=15).stdout.strip()
    assert state == 'device', f'Unexpected adb state: {state}'
    boot_completed = adb_shell('getprop sys.boot_completed', timeout=15).strip()
    assert boot_completed == '1', f'Android not booted: sys.boot_completed={boot_completed}'

    out = adb_su(f'sha256sum /dev/block/bootdevice/by-name/boot /dev/block/bootdevice/by-name/FOTAKernel {FIXTURE_PATH}', timeout=120)
    hashes: dict[str, str] = {}
    for line in out.strip().splitlines():
        parts = line.split()
        if len(parts) >= 2:
            hashes[parts[1]] = parts[0]
    assert hashes.get('/dev/block/bootdevice/by-name/boot') == EXPECTED_BOOT_SHA, hashes
    assert hashes.get('/dev/block/bootdevice/by-name/FOTAKernel') == EXPECTED_FOTA_SHA, hashes
    assert hashes.get(FIXTURE_PATH) == EXPECTED_FIXTURE_SHA, hashes
    return hashes


def validate_extents(probe: dict, fixture_probe: dict, expected_bytes: int) -> list[dict]:
    assert probe['bytes'] == expected_bytes, f"probe bytes mismatch: {probe['bytes']} != {expected_bytes}"
    fix_extents = fixture_probe['extents']
    assert len(fix_extents) == 1, fix_extents
    fix_lba = PART_FIRST_LBA + (fix_extents[0]['physical'] // 4096)
    fix_blocks = fix_extents[0]['length'] // 4096
    assert (fix_lba, fix_blocks) == (FIXTURE_LBA, FIXTURE_BLOCKS), (fix_lba, fix_blocks)

    extents = probe['extents']
    assert 1 <= len(extents) <= 511, f'Extent count {len(extents)} exceeds limit 511!'

    converted: list[dict] = []
    running_logical = 0
    for idx, e in enumerate(extents):
        flags = int(e['flags'])
        assert (flags & ~1) == 0, f'Extent {idx} has forbidden FIEMAP flags={flags:#x}: {e}'
        if idx < len(extents) - 1:
            assert (flags & 1) == 0, f'Non-final extent {idx} has FIEMAP_EXTENT_LAST: {e}'
        logical = int(e['logical'])
        physical = int(e['physical'])
        length = int(e['length'])
        assert logical == running_logical, f'Extent {idx} logical gap: {logical} != {running_logical}'
        assert physical % 4096 == 0 and length > 0 and length % 4096 == 0, e
        lba = PART_FIRST_LBA + (physical // 4096)
        blocks = length // 4096
        assert PART_FIRST_LBA <= lba and lba + blocks <= PART_FIRST_LBA + PART_BLOCKS
        assert not (lba < FIXTURE_LBA + FIXTURE_BLOCKS and FIXTURE_LBA < lba + blocks)
        converted.append({
            'index': idx, 'logical': logical, 'physical': physical,
            'length': length, 'flags': flags, 'lba': lba, 'blocks': blocks,
        })
        running_logical += length
    assert running_logical == expected_bytes
    return converted


def build_sony_files_h(extents: list[dict], expected_bytes: int) -> str:
    lines = [
        '#pragma once',
        'STATIC VOID SonyFillFiles(SONY_UFS_CONTEXT *C){',
        f'C->FileCount=2;C->ExtentCount={1 + len(extents)};',
        'C->File[0].Bytes=65536;C->File[0].First=0;C->File[0].Count=1;CopyMem(C->File[0].Name,"fixture",8);C->File[0].ProofFnv=SONY_FIXTURE_FNV;',
        f'C->Extent[0].Logical=0;C->Extent[0].Lba={FIXTURE_LBA}ULL;C->Extent[0].Blocks={FIXTURE_BLOCKS};',
        f'C->File[1].Bytes={expected_bytes}ULL;C->File[1].First=1;C->File[1].Count={len(extents)};CopyMem(C->File[1].Name,"system",7);',
    ]
    for i, e in enumerate(extents, start=1):
        lines.append(
            f"C->Extent[{i}].Logical={e['logical']}ULL;C->Extent[{i}].Lba={e['lba']}ULL;C->Extent[{i}].Blocks={e['blocks']}ULL;"
        )
    lines.append('}')
    return '\n'.join(lines) + '\n'


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--candidate', default='ro176u', help='Candidate identifier')
    ap.add_argument('--work-dir', type=Path, default=None)
    ap.add_argument('--artifacts', type=Path, default=CFG.artifacts)
    args = ap.parse_args()
    assert re.fullmatch(r'ro[0-9]+[a-z]?', args.candidate), args.candidate

    wdir = (args.work_dir or (CFG.work / f'dualboot-24g-{args.candidate}')).resolve()
    summary = json.loads((wdir / 'step3-apfs-summary.json').read_text(encoding='utf-8'))
    assert summary['passed'] is True and summary['apfsck_passed'] is True
    expected_bytes = int(summary['bytes'])
    expected_sha = str(summary['image_sha256'])
    zst_path = Path(summary['zst_path'])
    zst_bytes = int(summary['zst_bytes'])
    zst_sha = str(summary['zst_sha256'])
    assert zst_path.is_file() and zst_path.stat().st_size == zst_bytes

    check_phone_baseline()
    t0 = time.monotonic()
    phone_zst = f'/data/local/tmp/ios18-dual-24g-{args.candidate}.apfs.zst'
    adb_su('mkdir -p /data/xzpios && chmod 700 /data/xzpios', timeout=30)

    pre_ok = False
    try:
        cur_sz = int(adb_su(f'stat -c %s {PHONE_IMG}', timeout=30).strip())
        if cur_sz == expected_bytes:
            pre_probe = json.loads(adb_su(f'/data/local/tmp/xzpios-stage4-extent-probe {PHONE_IMG}', timeout=60))
            if 1 <= len(pre_probe['extents']) <= 511:
                pre_ok = True
                adb_su(f'chmod 0600 {PHONE_IMG}', timeout=30)
    except Exception:
        pre_ok = False
    if not pre_ok:
        adb_su(f'rm -f {PHONE_IMG} && /system/bin/fallocate -l {expected_bytes} {PHONE_IMG} && chmod 0600 {PHONE_IMG} && sync', timeout=120)

    got_sha = ''
    if pre_ok:
        got_sha = adb_su(f'sha256sum {PHONE_IMG}', timeout=900).strip().split()[0]

    if got_sha != expected_sha:
        adb_shell(f'rm -f {phone_zst}', timeout=30)
        subprocess.run([CFG.adb, '-s', SERIAL, 'push', str(zst_path), phone_zst], check=True, timeout=1800)
        assert adb_shell(f'sha256sum {phone_zst}', timeout=300).strip().split()[0] == zst_sha
        adb_su(f'chmod 0600 {PHONE_IMG}', timeout=30)
        adb_su(
            f'/system_ext/bin/zstd -dc {phone_zst} | /system/bin/dd of={PHONE_IMG} bs=65536 conv=notrunc && sync && rm -f {phone_zst} && chmod 0400 {PHONE_IMG}',
            timeout=900,
        )
        got_sha = adb_su(f'sha256sum {PHONE_IMG}', timeout=900).strip().split()[0]
        assert got_sha == expected_sha, f'Phone APFS SHA mismatch: {got_sha} != {expected_sha}'
    else:
        adb_su(f'rm -f {phone_zst} && chmod 0400 {PHONE_IMG}', timeout=30)

    check_phone_baseline()
    post_probe = json.loads(adb_su(f'/data/local/tmp/xzpios-stage4-extent-probe {PHONE_IMG}', timeout=60))
    fix_probe = json.loads(adb_su(f'/data/local/tmp/xzpios-stage4-extent-probe {FIXTURE_PATH}', timeout=60))
    extents = validate_extents(post_probe, fix_probe, expected_bytes)

    sony_files_h = build_sony_files_h(extents, expected_bytes)
    sony_files_sha = hashlib.sha256(sony_files_h.encode('utf-8')).hexdigest()
    (wdir / f'dual-24g-{args.candidate}-extents.json').write_text(json.dumps({
        'passed': True, 'image_path': PHONE_IMG, 'bytes': expected_bytes, 'sha256': got_sha,
        'partition_first_lba': PART_FIRST_LBA, 'partition_blocks': PART_BLOCKS,
        'fixture_lba': FIXTURE_LBA, 'fixture_blocks': FIXTURE_BLOCKS,
        'fixture_sha256': EXPECTED_FIXTURE_SHA, 'extent_count': len(extents), 'extents': extents,
    }, indent=2) + '\n', encoding='utf-8')
    (wdir / 'SonyFiles.h').write_text(sony_files_h, encoding='utf-8')

    receipt = {
        'passed': True, 'candidate': args.candidate, 'image_path': PHONE_IMG,
        'bytes': expected_bytes, 'image_sha256': got_sha, 'zst_bytes': zst_bytes,
        'zst_sha256': zst_sha, 'elapsed_seconds': round(time.monotonic() - t0, 2),
        'extent_count': len(extents), 'sony_files_h_sha256': sony_files_sha,
        'fixture_preserved': True, 'boot_sha256': EXPECTED_BOOT_SHA, 'fota_sha256': EXPECTED_FOTA_SHA,
    }
    (wdir / f'phone-storage-provision-{args.candidate}.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(receipt, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
