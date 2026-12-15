#!/usr/bin/env python3
"""Verify host build tools and user-supplied proprietary inputs for XZPIOS."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys

from env_config import CFG


PROPRIETARY_SPECS = [
    {
        'key': 'ios_sdk',
        'env': 'XZPIOS_IOS_SDK',
        'kind': 'dir',
        'required_subpath': 'usr/lib/libLLVM.tbd',
        'note': 'Apple iPhoneOS18.6.sdk (Xcode SDK or pinned archive sha256=e654ecf1c841a908a09b39f663249bdcc05468b4d10f998e0d29800a5337a9b7)',
    },
    {
        'key': 'ipsw_dmg',
        'env': 'XZPIOS_IPSW_DMG',
        'kind': 'file',
        'sha256': '617c55c3c1b27944a976ae1be22a88068a1e62a157610ddc13d8c8a849e16192',
        'note': 'Decoded iOS 18.7.10 (22H374) Cryptex SystemOS DMG (094-33089-038.dmg)',
    },
    {
        'key': 'stock_boot',
        'env': 'XZPIOS_STOCK_BOOT',
        'kind': 'file',
        'sha256': '4cd49393897e42ffdc488b17f85aebadfe2e24282fe23e01bb06efdce0e16ca8',
        'note': 'Stock Sony Xperia XZ Premium (SO-04J) Android boot.img (provides header + 4 DTBs)',
    },
    {
        'key': 'gpu_zap_bin',
        'env': 'XZPIOS_GPU_FW_DIR',
        'kind': 'dir_file',
        'filename': 'gpu-zap.bin',
        'sha256': '4fad820d29d4ea81c06a31c0e944237e493436854632a8c3af71fc1a89005ea0',
        'note': 'Adreno 540 ZAP ELF (18,404 B) extracted from stock Android /vendor/firmware/a540_zap.*',
    },
    {
        'key': 'gpu_firmware_bin',
        'env': 'XZPIOS_GPU_FW_DIR',
        'kind': 'dir_file',
        'filename': 'gpu-firmware.bin',
        'sha256': 'dc2fc3d00aef4f29d579d54dba72e0cec2be88db308c138c968f37b7a74b6b2a',
        'note': 'Adreno 540/530 PFP/PM4 firmware image (48,312 B) from stock Android /vendor/firmware',
    },
]

HOST_TOOLS = [
    ('python3', 'python3'),
    ('git', 'git'),
    ('g++', 'g++'),
    ('gcc', 'gcc'),
    ('make', 'make'),
    ('go', CFG.go_bin),
    ('qemu-system-aarch64', 'qemu-system-aarch64'),
    ('7z', '7z'),
    ('zstd', 'zstd'),
    ('pigz', 'pigz'),
    ('adb', CFG.adb),
    ('fastboot', CFG.fastboot),
]


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--require-proprietary', action='store_true', help='Fail if user-supplied proprietary files are absent')
    ap.add_argument('--json', action='store_true', help='Print machine-readable JSON only')
    args = ap.parse_args()

    tool_status = []
    for label, cmd in HOST_TOOLS:
        resolved = shutil.which(cmd)
        tool_status.append({'tool': label, 'command': cmd, 'found': bool(resolved), 'path': resolved})

    prop_status = []
    for spec in PROPRIETARY_SPECS:
        raw_env = os.environ.get(spec['env'], '').strip()
        p = Path(raw_env).expanduser() if raw_env else None
        ok = False
        actual_sha = None
        err = None
        if p is None:
            err = f'{spec["env"]} not set'
        elif spec['kind'] == 'dir':
            ok = p.is_dir() and (p / spec['required_subpath']).exists()
            if not ok:
                err = f'missing {p / spec["required_subpath"]}'
        elif spec['kind'] == 'file':
            if p.is_file():
                actual_sha = sha256_file(p)
                ok = actual_sha == spec['sha256']
                if not ok:
                    err = f'sha256 mismatch: {actual_sha}'
            else:
                err = f'missing file {p}'
        elif spec['kind'] == 'dir_file':
            target = p / spec['filename']
            if target.is_file():
                actual_sha = sha256_file(target)
                ok = actual_sha == spec['sha256']
                if not ok:
                    err = f'sha256 mismatch: {actual_sha}'
            else:
                err = f'missing file {target}'
        prop_status.append({
            'key': spec['key'],
            'env': spec['env'],
            'ok': ok,
            'actual_sha256': actual_sha,
            'expected_sha256': spec.get('sha256'),
            'error': err,
            'note': spec['note'],
        })

    device_headers = []
    for rel in (
        'uefi/SonyProbe/SonyFiles.h',
        'uefi/SonyProbe/SonyFixture.h',
        'uefi/SonyProbe/SonyBootLogoPixels.h',
        'uefi/SonyProbe/SonyPasWatchdogRun.h',
        'kernel/sony/bsd/dev/M2Expected.h',
    ):
        hp = CFG.repo_root / rel
        device_headers.append({'path': rel, 'present': hp.is_file(), 'example': (CFG.repo_root / (rel + '.example')).is_file()})

    out = {
        'host_tools': tool_status,
        'proprietary_inputs': prop_status,
        'device_headers': device_headers,
    }
    print(json.dumps(out, indent=2))
    missing_tools = [t for t in tool_status if not t['found']]
    missing_prop = [p for p in prop_status if not p['ok']]
    if args.require_proprietary and (missing_tools or missing_prop):
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
