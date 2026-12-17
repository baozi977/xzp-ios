#!/usr/bin/env python3
"""Assemble and verify the 10-module XZPIOS trustcache.bin for ro176u dual-boot."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import plistlib
import struct
import sys

from env_config import CFG


IPSW_STATIC_SPECS = (
    ('StaticTrustCache', '094-32804-038.dmg.aea.trustcache', 2, 2830),
    ('Cryptex1,SystemTrustCache', '094-33089-038.dmg.aea.trustcache', 2, 89),
    ('Cryptex1,AppTrustCache', '094-32850-038.dmg.trustcache', 2, 30),
)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_script(scripts_dir: Path, name: str):
    spec = importlib.util.spec_from_file_location(name, scripts_dir / f'{name}.py')
    assert spec and spec.loader, f'Missing helper script {scripts_dir / (name + ".py")}'
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def unwrap_trustcache_module(raw: bytes, expected_ver: int, expected_entries: int) -> bytes:
    """Accept either a raw serialized trustcache module or an Img4/IM4P wrapped payload."""
    stride = 24 if expected_ver == 2 else 22
    expected_len = 24 + expected_entries * stride
    if len(raw) == expected_len:
        ver, _, cnt = struct.unpack_from('<I16sI', raw)
        if ver == expected_ver and cnt == expected_entries:
            return raw
    if len(raw) > expected_len:
        tail = raw[-expected_len:]
        ver, _, cnt = struct.unpack_from('<I16sI', tail)
        if ver == expected_ver and cnt == expected_entries:
            return tail
        # Search for header match when trailing bytes differ
        hdr_tail = struct.pack('<I', expected_entries)
        for off in range(len(raw) - expected_len + 1):
            if raw[off:off + 4] == struct.pack('<I', expected_ver) and raw[off + 20:off + 24] == hdr_tail:
                return raw[off:off + expected_len]
    raise ValueError(f'Unable to extract v{expected_ver} trustcache ({expected_entries} entries, {expected_len} B) from {len(raw)} B input')


def verify_v1_module(mod: bytes, expected_entries: int, label: str) -> list[str]:
    assert len(mod) == 24 + expected_entries * 22, f'{label}: unexpected module size {len(mod)}'
    ver, _, cnt = struct.unpack_from('<I16sI', mod)
    assert ver == 1 and cnt == expected_entries, f'{label}: unexpected header (ver={ver}, entries={cnt})'
    raw_entries = [mod[at:at + 22] for at in range(24, len(mod), 22)]
    assert raw_entries == sorted(raw_entries) and len(set(raw_entries)) == expected_entries, f'{label}: unsorted or duplicate cdhash entries'
    return [entry[:20].hex() for entry in raw_entries]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--sagit', type=Path, default=CFG.patched_sagit)
    ap.add_argument('--trustcache-dir', type=Path, default=CFG.trustcache_dir,
                    help='Directory containing 094-{32804,33089,32850}-038.dmg.*.trustcache')
    ap.add_argument('--pid1', type=Path, default=CFG.pid1_macho)
    ap.add_argument('--shell-dir', type=Path, default=None,
                    help='Directory containing usr/bin/bash, usr/lib/*.dylib, and System/Library/xpc/launchd.plist{,.sig}')
    ap.add_argument('--system-overlay', type=Path, default=None,
                    help='Staged system overlay (used if --shell-dir is omitted)')
    ap.add_argument('--systemos-manifest', type=Path, default=CFG.work / 'systemos-ro176u/manifest.json')
    ap.add_argument('--metal-dir', type=Path, default=CFG.work / 'ro176-metal')
    ap.add_argument('--touch-monitor', type=Path, required=True, help='Signed sony-touch-monitor binary')
    ap.add_argument('--ui-control', type=Path, required=True, help='Signed sony-ui-control binary')
    ap.add_argument('--extra-tools-trustcache', type=Path, required=True,
                    help='3-entry trustcache module covering SystemAppMigrator, SpringBoard.migrator, wallpaperctl')
    ap.add_argument('--base-trustcache', type=Path, default=None,
                    help='Optional existing multi-module trustcache supplying modules 0..4 instead of --trustcache-dir/--pid1/--shell-dir')
    ap.add_argument('--out', type=Path, default=CFG.work / 'ro176-collection/trustcache.bin')
    args = ap.parse_args()

    sagit = args.sagit.resolve()
    scripts_dir = sagit / 'scripts'
    sys.path.insert(0, str(scripts_dir))
    bt = load_script(scripts_dir, 'bridge_trustcache')
    signer = load_script(scripts_dir, 'macho_development_sign')
    ui_policy = load_script(CFG.repo_root / 'scripts', 'sony_ui_control_policy')

    modules: list[bytes] = []
    module_meta: list[dict] = []

    if args.base_trustcache:
        base_bytes = args.base_trustcache.resolve().read_bytes()
        cnt, = struct.unpack_from('<I', base_bytes)
        assert cnt >= 5, f'Expected >= 5 base modules, got {cnt}'
        offsets = struct.unpack_from(f'<{cnt}I', base_bytes, 4)
        base_mods = [base_bytes[a:b] for a, b in zip(offsets, (*offsets[1:], len(base_bytes)))]
        assert bt.handoff(base_mods) == base_bytes
        for idx, (comp, _fn, exp_v, exp_n) in enumerate(IPSW_STATIC_SPECS):
            ver, _, entries = struct.unpack_from('<I16sI', base_mods[idx])
            assert ver == exp_v and entries == exp_n, (comp, ver, entries)
        modules.extend(base_mods[:5])
        for idx in range(5):
            info = bt.module_info(base_mods[idx])
            module_meta.append({'index': idx, 'source': 'base-trustcache', **info})
    else:
        tc_dir = (args.trustcache_dir or CFG.require_path('trustcache_dir', 'XZPIOS_TRUSTCACHE_DIR')).resolve()
        pid1_path = (args.pid1 or CFG.require_path('pid1_macho', 'XZPIOS_PID1_MACHO')).resolve()
        for idx, (comp, fname, exp_v, exp_n) in enumerate(IPSW_STATIC_SPECS):
            raw = (tc_dir / fname).read_bytes()
            mod = unwrap_trustcache_module(raw, exp_v, exp_n)
            modules.append(mod)
            module_meta.append({'index': idx, 'component': comp, 'source': fname, **bt.module_info(mod)})

        pid1_mod, pid1_files = bt.development_module([pid1_path])
        verify_v1_module(pid1_mod, 1, 'mod3:pid1')
        modules.append(pid1_mod)
        module_meta.append({'index': 3, 'component': 'pid1', 'files': pid1_files, **bt.module_info(pid1_mod)})

        shell_src = args.shell_dir or args.system_overlay
        assert shell_src is not None, 'Specify --shell-dir / --system-overlay or --base-trustcache'
        shell_src = shell_src.resolve()
        shell_targets = [
            shell_src / 'usr/bin/bash',
            shell_src / 'usr/lib/libhistory.8.dylib',
            shell_src / 'usr/lib/libiosexec.1.dylib',
            shell_src / 'usr/lib/libncursesw.6.dylib',
            shell_src / 'usr/lib/libreadline.8.dylib',
            shell_src / 'System/Library/xpc/launchd.plist.sig',
        ]
        for target in shell_targets:
            assert target.is_file(), f'Missing shell/launchd artifact {target}'
        shell_mod, shell_files = bt.development_module(shell_targets)
        verify_v1_module(shell_mod, 6, 'mod4:shell')
        modules.append(shell_mod)
        module_meta.append({'index': 4, 'component': 'usb-shell', 'files': shell_files, **bt.module_info(shell_mod)})

    # Module 5: 5-entry SystemOS dyld shared cache module (.09, .15, .25, .40, .54; .17 untouched)
    sysos_manifest = json.loads(args.systemos_manifest.resolve().read_text(encoding='utf-8'))
    assert sysos_manifest['passed'] and sysos_manifest['trustcache_entries'] == 5
    desktop_tc_path = Path(sysos_manifest['trustcache_path'])
    if not desktop_tc_path.is_file():
        desktop_tc_path = args.systemos_manifest.resolve().parent / 'desktop-trust-cache.bin'
    desktop_tc = desktop_tc_path.read_bytes()
    assert sha256_bytes(desktop_tc) == sysos_manifest['trustcache_sha256']
    desktop_cdhashes = verify_v1_module(desktop_tc, 5, 'mod5:systemos-dyld')
    expected_desktop = sorted(c['cdhash'] for c in sysos_manifest['caches'])
    assert desktop_cdhashes == expected_desktop
    modules.append(desktop_tc)
    module_meta.append({'index': 5, 'component': 'desktop-dyld-caches', 'suffixes': sysos_manifest['cache_suffixes'], **bt.module_info(desktop_tc)})

    # Module 6: sony-touch-monitor
    tm_path = args.touch_monitor.resolve()
    signer.NATIVE_TOOL_ENTITLEMENTS['org.darwin.development.sony-touch-monitor'] = frozenset({
        'com.apple.private.hid.client.event-monitor',
    })
    mon_mod, mon_files = bt.development_module([tm_path])
    verify_v1_module(mon_mod, 1, 'mod6:sony-touch-monitor')
    modules.append(mon_mod)
    module_meta.append({'index': 6, 'component': 'sony-touch-monitor', 'files': mon_files, **bt.module_info(mon_mod)})

    # Module 7: sony-ui-control
    ui_path = args.ui_control.resolve()
    signer.NATIVE_TOOL_ENTITLEMENTS[ui_policy.IDENTIFIER] = ui_policy.ENTITLEMENTS
    if hasattr(ui_policy, 'ARRAY_ENTITLEMENTS'):
        signer.NATIVE_TOOL_ARRAY_ENTITLEMENTS[ui_policy.IDENTIFIER] = ui_policy.ARRAY_ENTITLEMENTS
    ui_mod, ui_files = bt.development_module([ui_path])
    verify_v1_module(ui_mod, 1, 'mod7:sony-ui-control')
    modules.append(ui_mod)
    module_meta.append({'index': 7, 'component': 'sony-ui-control', 'files': ui_files, **bt.module_info(ui_mod)})

    # Module 8: gpu.trustcache (3 entries)
    metal_dir = args.metal_dir.resolve()
    gpu_tc_path = metal_dir / 'build/gpu.trustcache'
    if not gpu_tc_path.is_file():
        gpu_tc_path = metal_dir / 'gpu.trustcache'
    assert gpu_tc_path.is_file(), f'Missing gpu.trustcache under {metal_dir}'
    gpu_mod = gpu_tc_path.read_bytes()
    verify_v1_module(gpu_mod, 3, 'mod8:gpu')
    modules.append(gpu_mod)
    module_meta.append({'index': 8, 'component': 'gpu-runtime', **bt.module_info(gpu_mod)})

    # Module 9: extra-tools.trustcache (SystemAppMigrator, SpringBoard.migrator, wallpaperctl)
    extra_tc = args.extra_tools_trustcache.resolve().read_bytes()
    verify_v1_module(extra_tc, 3, 'mod9:extra-tools')
    modules.append(extra_tc)
    module_meta.append({'index': 9, 'component': 'extra-tools', **bt.module_info(extra_tc)})

    assert len(modules) == 10
    assembled = bt.handoff(modules)
    count, = struct.unpack_from('<I', assembled)
    offsets = struct.unpack_from(f'<{count}I', assembled, 4)
    assert count == 10 and offsets[0] == 44 and list(offsets) == sorted(set(offsets))

    out_path = args.out.resolve()
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(assembled)
    report = {
        'passed': True,
        'path': str(out_path),
        'bytes': len(assembled),
        'sha256': sha256_bytes(assembled),
        'module_count': 10,
        'modules': module_meta,
    }
    out_path.with_suffix('.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(json.dumps({k: report[k] for k in ('passed', 'path', 'bytes', 'sha256', 'module_count')}, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
