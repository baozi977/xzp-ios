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
        'key': 'base_os_dmg',
        'env': 'XZPIOS_BASE_OS_DMG',
        'kind': 'file',
        'sha256': 'be43bec0cdde80a0153c2f80b26b7a4c429ef3eace828f318f81d051b813820c',
        'note': 'Decoded iOS 18.7.10 (22H374) Base OS APFS DMG (094-32804-038.dmg, 6,845,104,128 B)',
    },
    {
        'key': 'ipsw_dmg',
        'env': 'XZPIOS_IPSW_DMG',
        'kind': 'file',
        'sha256': '617c55c3c1b27944a976ae1be22a88068a1e62a157610ddc13d8c8a849e16192',
        'note': 'Decoded iOS 18.7.10 (22H374) Cryptex SystemOS DMG (094-33089-038.dmg, 3,963,617,280 B)',
    },
    {
        'key': 'app_dmg',
        'env': 'XZPIOS_APP_DMG',
        'kind': 'file',
        'sha256': '41172b47944cfa57a7d0545a719799ae6c1a7a87ec2583f2f9e49fad4ea03c78',
        'note': 'Decoded iOS 18.7.10 (22H374) Cryptex AppOS DMG (094-32850-038.dmg, 16,777,216 B)',
    },
    {
        'key': 'native_kc',
        'env': 'XZPIOS_NATIVE_KC',
        'kind': 'file',
        'sha256': 'aa65c36c486a8b5cb1d7a2d565d1d6b3cc228b3c172f8c69c5da664ee19832cf',
        'note': 'Decompressed iOS 18.7.10 (22H374) reference kernelcache.release.ipad7c.macho (48,562,176 B)',
    },
    {
        'key': 'ipsw_trustcaches',
        'env': 'XZPIOS_TRUSTCACHE_DIR',
        'kind': 'dir_files',
        'files': {
            '094-32804-038.dmg.aea.trustcache': '61ce2dc95d72d33f19dcff3de858e4001742593d728239d205e3669794bcebc2',
            '094-33089-038.dmg.aea.trustcache': '3a2be619e7a566b368d13155e2666cbfd1908ddadc4dbae6fa100ab40d421cd5',
            '094-32850-038.dmg.trustcache': '458035c802f845b5730701be49b6a3b737d1b58adf568f713075c7933a34132a',
        },
        'note': 'IPSW Static/Cryptex1 TrustCache files (modules 0..2: 2830, 89, 30 entries)',
    },
    {
        'key': 'pid1_macho',
        'env': 'XZPIOS_PID1_MACHO',
        'kind': 'file',
        'sha256': '11ad9e1e03ab4516c75843da8f7c8aadf267a403f0412b45441f58bf2a546e7d',
        'note': 'Development-signed launchd PID 1 binary pid1.macho (40,960 B)',
    },
    {
        'key': 'shell_overlay',
        'env': 'XZPIOS_SHELL_OVERLAY_DIR',
        'kind': 'dir_files',
        'files': {
            'usr/bin/bash': '50f1a1259ebdcc25453ef53c750aedb52d58eb5053d247bd51b692eb2a29fe68',
            'usr/lib/libhistory.8.dylib': '6e8af1c0ca707bd0f6e4558c1f5748c7d7152f284efacecfde469fd5da244ea7',
            'usr/lib/libiosexec.1.dylib': '9d8f0b10be02f9829854e11dc4a86f70dbfd0f0322f3a3a996716e4d38214391',
            'usr/lib/libncursesw.6.dylib': '2bf1d9a18007f19225f50e9aa73388e301140a33aefe2e7e3186692c3bae15db',
            'usr/lib/libreadline.8.dylib': '0d9df24d0f6cc19931d8d51ffdd6e2c6717ec8c5893119791d34b1e3ffa6ea5a',
        },
        'note': 'Procursus ARM64 shell overlay (bash 5.2.21 + libhistory/libiosexec/libncursesw/libreadline dylibs)',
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
        elif spec['kind'] == 'dir_files':
            file_map = spec['files']
            actual_map = {}
            missing = []
            mismatched = []
            for rel, exp_sha in file_map.items():
                target = p / rel
                if not target.is_file():
                    missing.append(rel)
                else:
                    dig = sha256_file(target)
                    actual_map[rel] = dig
                    if dig != exp_sha:
                        mismatched.append(f'{rel}={dig}')
            actual_sha = actual_map
            ok = not missing and not mismatched
            if missing or mismatched:
                parts = []
                if missing:
                    parts.append('missing: ' + ', '.join(missing))
                if mismatched:
                    parts.append('sha256 mismatch: ' + ', '.join(mismatched))
                err = '; '.join(parts)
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
