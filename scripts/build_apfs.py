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


def _symlink_force(link_path: Path, target: str) -> None:
    link_path.parent.mkdir(parents=True, exist_ok=True)
    if link_path.exists() or link_path.is_symlink():
        link_path.unlink()
    link_path.symlink_to(target)


def stage_migrators_and_wallpapers(extracted_root: Path, work: Path, sys_stage: Path,
                                   shell_overlay: Path | None = None) -> dict:
    """Prepare migrators, launchd/service readiness plists, shell files, and 9 XZP wallpaper plists."""
    import importlib.util
    import sys

    sysos_tools = CFG.repo_root / 'tools/systemos-patches'
    for p in (str(sysos_tools), str(sysos_tools / 'tools')):
        if p not in sys.path:
            sys.path.insert(0, p)

    import services
    from project.firmware import wallpaper

    sam_out = work / 'staged-migrator-sam'
    sb_out = work / 'staged-migrator-sb'
    fp_out = work / 'staged-fairplay'
    wp_out = work / 'staged-wallpapers'
    for d in (sam_out, sb_out, fp_out, wp_out):
        if d.exists():
            shutil.rmtree(d)

    sam_src = extracted_root / 'System/Library/DataClassMigrators/SystemAppMigrator.migrator/SystemAppMigrator'
    sb_src = extracted_root / 'System/Library/DataClassMigrators/SpringBoard.migrator/SpringBoard'
    fp_src = extracted_root / 'System/Library/LaunchDaemons/com.apple.fairplayd.A2.plist'
    lc_src = extracted_root / 'System/Library/xpc/launchd.plist'
    lc_sig = extracted_root / 'System/Library/xpc/launchd.plist.sig'

    sam_rep = services.prepare_system_app_migrator(sam_src, sam_out)
    sb_rep = services.prepare_springboard_migrator(sb_src, sb_out)
    cache_kwargs = {'cache': lc_src, 'cache_signature': lc_sig} if (lc_src.is_file() and lc_sig.is_file()) else {}
    fp_rep = services.prepare_no_sep_service_readiness(fp_src, fp_out, **cache_kwargs)
    wp_rep = wallpaper.prepare(extracted_root, wp_out, product='iPhoneXZP,1', logical_class='360w-640h@3x~iphone')

    for src_tree in (sam_out / 'overlay', sb_out / 'overlay', fp_out / 'overlay', wp_out):
        shutil.copytree(src_tree, sys_stage, symlinks=True, dirs_exist_ok=True)

    shell_files = []
    if shell_overlay and shell_overlay.is_dir():
        for rel in (
            'usr/bin/bash',
            'usr/lib/libhistory.8.dylib',
            'usr/lib/libiosexec.1.dylib',
            'usr/lib/libncursesw.6.dylib',
            'usr/lib/libreadline.8.dylib',
        ):
            src_f = shell_overlay / rel
            if src_f.is_file():
                dst_f = sys_stage / rel
                dst_f.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src_f, dst_f)
                dst_f.chmod(0o755)
                shell_files.append(rel)

    return {
        'system_app_migrator': str(sys_stage / 'System/Library/DataClassMigrators/SystemAppMigrator.migrator/SystemAppMigrator'),
        'springboard_migrator': str(sys_stage / 'System/Library/DataClassMigrators/SpringBoard.migrator/SpringBoard'),
        'wallpaper_files': sorted(wp_rep['files'].keys()),
        'fairplay_endpoints': fp_rep['endpoints'],
        'shell_files': shell_files,
        'migrator_reports': {'system_app': sam_rep['sha256'], 'springboard': sb_rep['sha256']},
    }


def build_userland_helpers(work: Path, sagit: Path, sdk: Path, sys_stage: Path, dat_stage: Path | None = None,
                           sam_bin: Path | None = None, sb_bin: Path | None = None) -> dict:
    """Compile and sign Sony userland tools and optional 3-entry extra-tools.trustcache."""
    import importlib.util
    import sys

    scripts_dir = sagit / 'scripts'
    if str(scripts_dir) not in sys.path:
        sys.path.insert(0, str(scripts_dir))

    def _load(path: Path, name: str):
        spec = importlib.util.spec_from_file_location(name, path)
        assert spec and spec.loader, f'Missing {path}'
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod

    tc = _load(scripts_dir / 'toolchain.py', 'toolchain')
    signer = _load(scripts_dir / 'macho_development_sign.py', 'macho_development_sign')
    ui_policy = _load(CFG.repo_root / 'scripts/sony_ui_control_policy.py', 'sony_ui_control_policy')

    env = dict(os.environ)
    if CFG.llvm_bin:
        env['PATH'] = CFG.llvm_bin + os.pathsep + env.get('PATH', '')
    if CFG.compat_lib_dirs:
        env['LD_LIBRARY_PATH'] = os.pathsep.join([*CFG.compat_lib_dirs, env.get('LD_LIBRARY_PATH', '')]).strip(os.pathsep)

    tools_src = CFG.repo_root / 'drivers/sony/tools'
    bin_dir = sys_stage / 'usr/local/bin'
    bin_dir.mkdir(parents=True, exist_ok=True)
    clangxx = tc.BIN / 'clang++-arm64'

    def _compile_and_sign(name: str, src_file: Path, extra_flags: list[str],
                          identifier: str, entitlements: dict) -> Path:
        raw_bin = work / f'{name}.raw'
        out_bin = bin_dir / name
        subprocess.run([
            str(clangxx), '-target', 'arm64-apple-ios18.0', '-isysroot', str(sdk),
            '-fuse-ld=lld', '-std=c++17', '-O2', *extra_flags,
            str(src_file),
            '-Wl,-platform_version,ios,18.0,18.6', '-Wl,-adhoc_codesign',
            '-o', str(raw_bin),
        ], env=env, check=True)
        signed_bytes, sig_info = signer.sign_new_macho(raw_bin.read_bytes(), identifier, entitlements=entitlements)
        verify_info = signer.verify_macho(signed_bytes)
        assert verify_info['cdhash'] == sig_info['cdhash']
        out_bin.write_bytes(signed_bytes)
        out_bin.chmod(0o755)
        if dat_stage is not None:
            media_dir = dat_stage / 'mobile/Media'
            media_dir.mkdir(parents=True, exist_ok=True)
            dat_bin = media_dir / name
            shutil.copy2(out_bin, dat_bin)
            dat_bin.chmod(0o755)
        return out_bin

    wc_id = 'org.darwin.development.wallpaperctl'
    wc_bin = _compile_and_sign(
        'wallpaperctl',
        tools_src / 'wallpaperctl.mm',
        ['-fobjc-arc', '-framework', 'Foundation', '-framework', 'UIKit', '-lobjc'],
        wc_id,
        {wc_id: True},
    )

    tm_bin = _compile_and_sign(
        'sony-touch-monitor',
        tools_src / 'sony_touch_monitor.cpp',
        ['-framework', 'IOKit', '-framework', 'CoreFoundation'],
        'org.darwin.development.sony-touch-monitor',
        {'com.apple.private.hid.client.event-monitor': True},
    )

    ui_ent = {k: True for k in ui_policy.ENTITLEMENTS} | dict(getattr(ui_policy, 'ARRAY_ENTITLEMENTS', {}))
    ui_bin = _compile_and_sign(
        'sony-ui-control',
        tools_src / 'sony_ui_control.mm',
        ['-fobjc-arc', '-framework', 'IOKit', '-framework', 'CoreFoundation', '-framework', 'Foundation', '-lobjc'],
        ui_policy.IDENTIFIER,
        ui_ent,
    )

    result = {
        'wallpaperctl': str(wc_bin),
        'sony_touch_monitor': str(tm_bin),
        'sony_ui_control': str(ui_bin),
        'extra_trustcache': None,
    }
    if sam_bin and sb_bin and sam_bin.is_file() and sb_bin.is_file():
        cdhashes = [bytes.fromhex(signer.verify_macho(p.read_bytes())['cdhash']) for p in (sam_bin, sb_bin, wc_bin)]
        entries = sorted(h + b'\x02\x00' for h in cdhashes)
        assert len(entries) == 3 and len(set(entries)) == 3
        uuid_seed = hashlib.sha256(b''.join(entries)).digest()[:16]
        module = struct.pack('<I16sI', 1, uuid_seed, len(entries)) + b''.join(entries)
        tc_out = work / 'extra-tools.trustcache'
        tc_out.write_bytes(module)
        result['extra_trustcache'] = str(tc_out)
    return result


def apply_ui_overlay_fixes(sys_stage: Path, dat_stage: Path, raw_assets_dir: Path | None = None) -> dict:
    """Apply Preferences/Multitasking BOM idiom fixes, UI symlinks, debug launchd, EventTiming, and Data plists."""
    import plistlib

    def _pick_asset(*candidates: Path) -> Path | None:
        for cand in candidates:
            if cand.is_file():
                return cand
        return None

    patched_assets = []
    asset_specs = (
        (
            'Applications/Preferences.app/Assets.car',
            'Applications__Preferences.app__Assets.car',
            {(0, 1): 4, (0, 2): 1},
        ),
        (
            'System/Library/PreferenceBundles/MultitaskingAndGesturesSettings.bundle/Assets.car',
            'System__Library__PreferenceBundles__MultitaskingAndGesturesSettings.bundle__Assets.car',
            {(0, 1): 6, (0, 2): 6},
        ),
    )
    for rel, flat_name, counts in asset_specs:
        cands = []
        if raw_assets_dir:
            cands.extend([raw_assets_dir / rel, raw_assets_dir / flat_name])
        cands.append(sys_stage / rel)
        src = _pick_asset(*cands)
        if src is not None:
            dst = sys_stage / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(patch_bom_idiom(src.read_bytes(), counts))
            dst.chmod(0o644)
            patched_assets.append(rel)

    icon_rel = 'Applications/Preferences.app/Preferences__AppIcon76x76@2x~ipad.png'
    icon_cands = []
    if raw_assets_dir:
        icon_cands.extend([raw_assets_dir / icon_rel, raw_assets_dir / 'Preferences__AppIcon76x76@2x~ipad.png'])
    icon_cands.append(sys_stage / icon_rel)
    icon_src = _pick_asset(*icon_cands)
    if icon_src is not None:
        icon_dst = sys_stage / 'Applications/Preferences.app/AppIcon60x60@3x.png'
        icon_dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(icon_src, icon_dst)
        icon_dst.chmod(0o644)

    db_fw = sys_stage / 'System/Library/PrivateFrameworks/Settings/DisplayAndBrightnessSettings.framework'
    ca_links = 0
    for variant in ('Classic-Standard', 'Classic-Zoomed', 'Modern-Dense', 'Modern-Standard', 'Modern-Zoomed'):
        for suffix in ('', '-RTL', '-Dark', '-RTL-Dark'):
            _symlink_force(db_fw / f'{variant}{suffix}.ca', f'{variant}{suffix}~ipad.ca')
            ca_links += 1

    _symlink_force(
        sys_stage / 'System/Library/PrivateFrameworks/TextInputUI.framework/KBLayouts_iPhone.dat',
        'KBLayouts_iPad.dat',
    )
    for chevron in ('chevron-down', 'chevron-up'):
        _symlink_force(
            sys_stage / f'System/Library/PreferenceBundles/AccountSettings/AppleAccountSettings.bundle/{chevron}.png',
            f'{chevron}~ipad.png',
        )

    _symlink_force(sys_stage / 'System/Cryptexes/OS', '/private/preboot/Cryptexes')
    _symlink_force(
        sys_stage / 'System/Library/Caches/com.apple.dyld',
        '/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld',
    )

    usb_plist_rel = 'System/Library/LaunchDaemons/org.xzpios.debug.usb-console.plist'
    usb_plist_src = CFG.repo_root / 'overlays/system' / usb_plist_rel
    assert usb_plist_src.is_file(), f'Missing debug launchd plist {usb_plist_src}'
    usb_plist_dst = sys_stage / usb_plist_rel
    usb_plist_dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(usb_plist_src, usb_plist_dst)
    usb_plist_dst.chmod(0o644)

    ev_dst = sys_stage / 'System/Library/EventTimingProfiles/SDM835.Default.plist'
    ev_dst.parent.mkdir(parents=True, exist_ok=True)
    ev_dst.write_bytes(plistlib.dumps({}, fmt=plistlib.FMT_BINARY))
    ev_dst.chmod(0o644)

    prefs_dir = dat_stage / 'mobile/Library/Preferences'
    prefs_dir.mkdir(parents=True, exist_ok=True)
    data_plists = {
        'com.apple.assistant.support.plist': {'Dictation Allowed': False, 'Dictation Enabled': False},
        'com.apple.springboard.plist': {'SBMinimumLockscreenIdleTime': 30.0},
        'com.apple.MobileSMS.plist': {
            'AlwaysShowAppleIntelligenceOnboarding': False,
            'AlwaysShowNicknameOnboarding': False,
            'AlwaysShowSyndicationOnboarding': False,
            'AlwaysShowWhatsNewScreen': False,
            'CollaborationOnboardingVersion': 100,
            'DisableMOCWelcomeScreen': True,
            'DisableWhatsNewScreen': True,
            'HasShownPrivacyAtFirstLaunch': True,
            'LastShownAppleIntelligenceOnboardingVersion': 100,
            'NicknameOnboardingVersion': 100,
            'SyndicationOnboardingVersion': 100,
            'didShowWhatsNewMOC': True,
            'whatsNewInMessagesVersion': 5,
        },
    }
    for fname, payload in data_plists.items():
        p = prefs_dir / fname
        p.write_bytes(plistlib.dumps(payload, fmt=plistlib.FMT_BINARY))
        p.chmod(0o600)

    return {
        'patched_bom_assets': patched_assets,
        'display_brightness_ca_symlinks': ca_links,
        'ui_symlinks': 3,
        'cryptex_symlinks': 2,
        'usb_console_plist': usb_plist_rel,
        'event_timing_profile': 'System/Library/EventTimingProfiles/SDM835.Default.plist',
        'data_plists': sorted(data_plists),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--work', type=Path, default=CFG.work / 'dualboot-24g-ro176u')
    ap.add_argument('--base-apfs', type=Path, default=CFG.systemos_apfs)
    ap.add_argument('--cryptex-os', type=Path, default=CFG.work / 'systemos-ro176u/SystemOS-ro176u.dmg')
    ap.add_argument('--cryptex-app', type=Path, default=CFG.app_dmg)
    ap.add_argument('--system-overlay', type=Path, default=None)
    ap.add_argument('--data-overlay', type=Path, default=None)
    ap.add_argument('--preboot-overlay', type=Path, required=True)
    ap.add_argument('--identity-report', type=Path, required=True)
    ap.add_argument('--stage-overlays', action='store_true',
                    help='Assemble migrators, wallpapers, userland tools, UI fixes, and Data plists before APFS build')
    ap.add_argument('--extracted-originals', type=Path, default=None,
                    help='Directory with original files extracted from base APFS (migrators, fairplayd, launchd, Library/Wallpaper, Assets.car)')
    ap.add_argument('--raw-assets', type=Path, default=None,
                    help='Optional override root holding raw Assets.car / icon files for BOM idiom patching')
    ap.add_argument('--shell-overlay', type=Path, default=CFG.shell_overlay_dir,
                    help='Directory with ARM64 bash and readline/ncurses/iosexec dylibs')
    ap.add_argument('--sagit', type=Path, default=CFG.patched_sagit)
    ap.add_argument('--sdk', type=Path, default=CFG.ios_sdk)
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
    if args.system_overlay:
        shutil.copytree(args.system_overlay.resolve(), sys_stage, symlinks=True)
    else:
        assert args.stage_overlays, '--system-overlay is required unless --stage-overlays is specified'
        sys_stage.mkdir(parents=True, exist_ok=True)
    if args.data_overlay:
        shutil.copytree(args.data_overlay.resolve(), dat_stage, symlinks=True)
    else:
        assert args.stage_overlays, '--data-overlay is required unless --stage-overlays is specified'
        dat_stage.mkdir(parents=True, exist_ok=True)

    if args.stage_overlays:
        sam_bin = sb_bin = None
        if args.extracted_originals:
            staged_meta = stage_migrators_and_wallpapers(
                args.extracted_originals.resolve(), work, sys_stage, shell_overlay=args.shell_overlay,
            )
            sam_bin = Path(staged_meta['system_app_migrator'])
            sb_bin = Path(staged_meta['springboard_migrator'])
        if args.sdk:
            build_userland_helpers(
                work, args.sagit.resolve(), args.sdk.resolve(), sys_stage, dat_stage=dat_stage,
                sam_bin=sam_bin, sb_bin=sb_bin,
            )
        raw_assets = args.raw_assets.resolve() if args.raw_assets else (
            args.extracted_originals.resolve() if args.extracted_originals else None
        )
        apply_ui_overlay_fixes(sys_stage, dat_stage, raw_assets_dir=raw_assets)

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
