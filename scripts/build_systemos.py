#!/usr/bin/env python3
"""Prepare modified iOS 18.7.10 (22H374) Cryptex SystemOS DMG and 5-entry dyld cache trustcache."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

from env_config import CFG


RAW_SYSOS_SHA = '617c55c3c1b27944a976ae1be22a88068a1e62a157610ddc13d8c8a849e16192'
RAW_CACHE17_SHA = 'e364b2273a68dd28b9bb1e780c4caf2d587b0d32de0b610fc4bc24aea74481b4'


def sha_file(path: Path) -> str:
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--raw-sysos', type=Path, default=CFG.ipsw_dmg)
    ap.add_argument('--ref-tools', type=Path, default=CFG.repo_root / 'tools/systemos-patches/tools',
                    help='Directory containing patched project.firmware.patches Python tools')
    ap.add_argument('--out', type=Path, default=CFG.work / 'systemos-ro176u')
    args = ap.parse_args()

    raw_sysos = (args.raw_sysos or CFG.require_path('ipsw_dmg', 'XZPIOS_IPSW_DMG')).resolve()
    assert sha_file(raw_sysos) == RAW_SYSOS_SHA, 'raw SystemOS DMG SHA mismatch'

    ref_tools = args.ref_tools.resolve()
    assert ref_tools.is_dir(), f'Missing ref-tools dir {ref_tools}'
    out_dir = args.out.resolve()
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    sys.path.insert(0, str(ref_tools))
    if CFG.llvm_bin:
        os.environ['PATH'] = CFG.llvm_bin + os.pathsep + os.environ.get('PATH', '')
    if CFG.compat_lib_dirs:
        os.environ['LD_LIBRARY_PATH'] = os.pathsep.join(
            [*CFG.compat_lib_dirs, os.environ.get('LD_LIBRARY_PATH', '')]
        ).strip(os.pathsep)
    from project.firmware.patches.keybag import prepare as prepare_sealed
    from project.firmware.sealed import SealedImage, BLOCK
    from project.firmware.trustcache import module_info

    sealed_dir = out_dir / 'sealed'
    manifest = prepare_sealed(raw_sysos, sealed_dir)
    assert manifest['source_sha256'] == RAW_SYSOS_SHA
    assert len(manifest['caches']) == 5, len(manifest['caches'])
    suffixes = sorted(c['path'].rsplit('.', 1)[-1] for c in manifest['caches'])
    assert suffixes == ['09', '15', '25', '40', '54'], suffixes

    out_dmg = out_dir / 'SystemOS-ro176u.dmg'
    tmp_dmg = out_dir / 'SystemOS-ro176u.dmg.tmp'
    shutil.copyfile(raw_sysos, tmp_dmg)
    raw_delta = (sealed_dir / 'sealed-blocks.bin').read_bytes()
    magic, length, count = struct.unpack_from('<8sQQ', raw_delta, 0)
    assert magic == b'APFSPAT1' and length == tmp_dmg.stat().st_size and len(raw_delta) == 24 + count * 8200
    with tmp_dmg.open('r+b') as f:
        pos = 24
        for _ in range(count):
            blk = struct.unpack_from('<Q', raw_delta, pos)[0]
            before = raw_delta[pos + 8:pos + 4104]
            after = raw_delta[pos + 4104:pos + 8200]
            f.seek(blk * BLOCK)
            assert f.read(BLOCK) == before, f'preimage mismatch at block {blk}'
            f.seek(blk * BLOCK)
            f.write(after)
            pos += 8200
        f.flush()
        os.fsync(f.fileno())
    tmp_dmg.replace(out_dmg)
    dmg_sha = sha_file(out_dmg)
    assert dmg_sha == manifest['derived_sha256']

    chk = SealedImage(out_dmg)
    try:
        chk.verify_seal()
        cryptex_uuid = chk.volume_uuid
        for c in manifest['caches']:
            assert sha_bytes(chk.read_file(c['path'])) == c['derived_sha256']
        cache17_sha = sha_bytes(chk.read_file('/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64.17'))
        assert cache17_sha == RAW_CACHE17_SHA, f'Unexpected change to .17: {cache17_sha}'
    finally:
        chk.close()

    out_tc = out_dir / 'desktop-trust-cache.bin'
    tc_bytes = (sealed_dir / 'trust-cache.bin').read_bytes()
    tc_info = module_info(tc_bytes)
    assert tc_info['version'] == 1 and tc_info['entries'] == 5
    out_tc.write_bytes(tc_bytes)

    summary = {
        'passed': True,
        'source_sha256': RAW_SYSOS_SHA,
        'derived_sha256': dmg_sha,
        'cache17_untouched_sha256': cache17_sha,
        'systemos_dmg': str(out_dmg),
        'cryptex_volume_uuid': cryptex_uuid,
        'trustcache_path': str(out_tc),
        'trustcache_sha256': sha_bytes(tc_bytes),
        'trustcache_entries': tc_info['entries'],
        'changed_blocks': count,
        'cache_suffixes': suffixes,
        'caches': manifest['caches'],
        'hooks': manifest['hooks'],
    }
    (out_dir / 'manifest.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    print(json.dumps({k: summary[k] for k in ('passed', 'derived_sha256', 'trustcache_sha256', 'cache_suffixes')}, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
