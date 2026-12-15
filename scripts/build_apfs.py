#!/usr/bin/env python3
"""Build 24 GiB persistent 6-volume APFS dual-boot image using vendored tools/apfs-tool & tools/verify-apfs."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess

from env_config import CFG


EXPECTED_BYTES = 24576 * 1024 * 1024


def sha_file(path: Path) -> str:
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def patch_bom_idiom(raw: bytes, expected_counts: dict[tuple[int, int], int] | None = None) -> bytes:
    buf = bytearray(raw)
    assert buf[:8] == b'BOMStore'
    _, _, ioff, _, voff, _ = struct.unpack_from('>6I', buf, 8)
    vcnt, = struct.unpack_from('>I', buf, voff)
    pos = voff + 4
    vmap = {}
    for _ in range(vcnt):
        blk, nlen = struct.unpack_from('>IB', buf, pos)
        vmap[buf[pos + 5:pos + 5 + nlen].decode('latin1')] = blk
        pos += 5 + nlen

    def blk_span(idx: int) -> tuple[int, int]:
        return struct.unpack_from('>II', buf, ioff + 4 + 8 * idx)

    kaddr, _ = blk_span(vmap['KEYFORMAT'])
    kcnt, = struct.unpack_from('<I', buf, kaddr + 8)
    kfmt = struct.unpack_from(f'<{kcnt}I', buf, kaddr + 12)
    idiom_idx, scale_idx = kfmt.index(15), kfmt.index(12)
    rt_addr, _ = blk_span(vmap['RENDITIONS'])
    sig, _, root_blk, _, _ = struct.unpack_from('>4sIIII', buf, rt_addr)
    assert sig == b'tree'
    raddr, _ = blk_span(root_blk)
    is_leaf, cnt, _, _ = struct.unpack_from('>HHII', buf, raddr)
    assert is_leaf == 1
    for i in range(cnt):
        _, key_blk = struct.unpack_from('>II', buf, raddr + 12 + 8 * i)
        ka, _ = blk_span(key_blk)
        cur_idiom, = struct.unpack_from('<H', buf, ka + 2 * idiom_idx)
        if cur_idiom == 2:
            struct.pack_into('<H', buf, ka + 2 * idiom_idx, 0)
    seen, counts = [], {}
    for i in range(cnt):
        _, key_blk = struct.unpack_from('>II', buf, raddr + 12 + 8 * i)
        ka, ks = blk_span(key_blk)
        kb = bytes(buf[ka:ka + ks])
        if seen:
            assert kb > seen[-1], f'BOM key order fail at {i}'
        seen.append(kb)
        tup = struct.unpack_from(f'<{ks // 2}H', kb, 0)
        k = (tup[idiom_idx], tup[scale_idx])
        counts[k] = counts.get(k, 0) + 1
    if expected_counts is not None:
        assert counts == expected_counts, (counts, expected_counts)
    return bytes(buf)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--work', type=Path, default=CFG.work / 'dualboot-24g-ro176u')
    ap.add_argument('--base-apfs', type=Path, default=CFG.systemos_apfs)
    ap.add_argument('--cryptex-os', type=Path, default=CFG.work / 'systemos-ro176u/SystemOS-ro176u.dmg')
    ap.add_argument('--cryptex-app', type=Path, default=CFG.app_dmg)
    ap.add_argument('--system-overlay', type=Path, required=True)
    ap.add_argument('--data-overlay', type=Path, required=True)
    ap.add_argument('--preboot-overlay', type=Path, required=True)
    ap.add_argument('--identity-report', type=Path, required=True)
    ap.add_argument('--apfsck', default=os.environ.get('XZPIOS_APFSCK', 'apfsck'))
    args = ap.parse_args()

    work = args.work.resolve()
    work.mkdir(parents=True, exist_ok=True)
    base_apfs = (args.base_apfs or CFG.require_path('systemos_apfs', 'XZPIOS_SYSTEMOS_APFS')).resolve()
    cryptex_app = (args.cryptex_app or CFG.require_path('app_dmg', 'XZPIOS_APP_DMG')).resolve()
    cryptex_os = args.cryptex_os.resolve()
    assert cryptex_os.is_file(), f'Missing Cryptex OS DMG {cryptex_os}'

    apfs_tool_dir = CFG.repo_root / 'tools/apfs-tool'
    verify_tool_dir = CFG.repo_root / 'tools/verify-apfs'
    apfs_bin = work / 'apfs-image-tool'
    subprocess.run([CFG.go_bin, 'build', '-o', str(apfs_bin), '.'], cwd=str(apfs_tool_dir), check=True)

    sys_stage = work / 'system-overlay'
    dat_stage = work / 'data-overlay'
    for dst in (sys_stage, dat_stage):
        if dst.exists():
            shutil.rmtree(dst)
    shutil.copytree(args.system_overlay.resolve(), sys_stage, symlinks=True)
    shutil.copytree(args.data_overlay.resolve(), dat_stage, symlinks=True)

    out_apfs = work / 'ios18-dual-24g.apfs'
    out_zst = work / 'ios18-dual-24g.apfs.zst'
    tmp_out = work / 'ios18-dual-24g.apfs.tmp'
    for p in (out_apfs, out_zst, tmp_out):
        p.unlink(missing_ok=True)

    subprocess.run([
        str(apfs_bin),
        '--source', str(base_apfs),
        '--output', str(tmp_out),
        '--system-min-mib', '6528',
        '--data-free-mib', '2048',
        '--container-mib', '24576',
        '--extra-role-volumes',
        '--cryptex-os', str(cryptex_os),
        '--cryptex-app', str(cryptex_app),
        '--system-overlay', str(sys_stage),
        '--data-overlay', str(dat_stage),
        '--preboot-overlay', str(args.preboot_overlay.resolve()),
        '--preboot-uuid', '64A592D2-1052-5C05-9814-D509D23703D2',
        '--identity-report', str(args.identity_report.resolve()),
        '--initialize-persona',
        '--development-setup-complete',
    ], check=True, timeout=1200)
    tmp_out.replace(out_apfs)
    Path(str(tmp_out) + '.json').replace(Path(str(out_apfs) + '.json'))
    Path(str(tmp_out) + '.fstab').replace(Path(str(out_apfs) + '.fstab'))
    assert out_apfs.stat().st_size == EXPECTED_BYTES

    ck = subprocess.run([args.apfsck, '-c', '-w', str(out_apfs)], capture_output=True, text=True, timeout=600)
    (work / 'apfsck.txt').write_text(ck.stdout + ck.stderr, encoding='utf-8')
    assert ck.returncode == 0, f'apfsck failed rc={ck.returncode}: {ck.stderr}'

    vr = subprocess.run(
        [CFG.go_bin, 'run', '.', '--image', str(out_apfs)],
        cwd=str(verify_tool_dir), capture_output=True, text=True, check=True, timeout=180,
    )
    readback = json.loads(vr.stdout)

    tmp_zst = work / 'ios18-dual-24g.apfs.zst.tmp'
    subprocess.run(['zstd', f'-T{CFG.jobs}', '-3', '-f', str(out_apfs), '-o', str(tmp_zst)], check=True, timeout=900)
    tmp_zst.replace(out_zst)

    report = json.loads(Path(str(out_apfs) + '.json').read_text(encoding='utf-8'))
    summary = {
        'passed': True,
        'image': str(out_apfs),
        'bytes': out_apfs.stat().st_size,
        'image_sha256': report['image_sha256'],
        'zst_path': str(out_zst),
        'zst_bytes': out_zst.stat().st_size,
        'zst_sha256': sha_file(out_zst),
        'apfsck_passed': True,
        'readback': readback,
    }
    (work / 'step3-apfs-summary.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(summary, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
