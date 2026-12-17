#!/usr/bin/env python3
"""Apply XZPIOS kernel, driver, toolchain, Mesa, and UEFI patches cleanly against pinned upstreams."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile

from env_config import CFG


SONY_DRIVER_MAP = {
    'display': 'drivers/display',
    'include': 'drivers/include',
    'input': 'drivers/input',
    'platform': 'drivers/platform',
    'storage': 'drivers/storage',
    'QcomGPU': 'drivers/gpu/QcomGPU',
    'QcomOSM': 'drivers/power/QcomOSM',
    'QcomRPM': 'drivers/power/QcomRPM',
    'QcomSCM': 'drivers/security/QcomSCM',
    'QcomUSB': 'drivers/bus/QcomUSB',
    'tools': 'tools',
}


def run_git_apply(target: Path, patch_file: Path, check_only: bool) -> None:
    cmd = ['git', '-C', str(target), 'apply']
    if check_only:
        cmd.append('--check')
    cmd.append(str(patch_file.resolve()))
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(target.resolve().parent))
    res = subprocess.run(cmd, env=env, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f'Patch {"check" if check_only else "apply"} failed for {patch_file.name}:\n{res.stderr}')


def overlay_tree(src_root: Path, dst_root: Path) -> int:
    count = 0
    for src in sorted(src_root.rglob('*')):
        if not src.is_file() or src.name.endswith('.example'):
            continue
        dst = dst_root / src.relative_to(src_root)
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)
        count += 1
    return count


def copy_sony_drivers(sony_root: Path, sagit_dir: Path) -> int:
    count = 0
    for top in sorted(sony_root.iterdir()):
        if top.name not in SONY_DRIVER_MAP:
            raise ValueError(f'Unexpected drivers/sony subdirectory: {top.name}')
        dst_base = sagit_dir / SONY_DRIVER_MAP[top.name]
        if top.is_dir():
            count += overlay_tree(top, dst_base)
    return count


def series_patches(patch_dir: Path) -> list[Path]:
    series = patch_dir / 'series'
    if series.is_file():
        return [
            patch_dir / line.strip()
            for line in series.read_text(encoding='utf-8').splitlines()
            if line.strip() and not line.strip().startswith('#')
        ]
    return sorted(patch_dir.glob('*.patch'))


def clone_or_copy(src: Path, dst: Path) -> None:
    if dst.exists():
        shutil.rmtree(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src, dst, symlinks=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--upstreams-dir', type=Path, default=CFG.upstreams)
    ap.add_argument('--patched-dir', type=Path, default=CFG.patched)
    ap.add_argument('--xnu-dir', type=Path, default=None, help='Override path to XNU kernel tree')
    ap.add_argument('--sagit-dir', type=Path, default=None, help='Override path to clean ios_sagit tree')
    ap.add_argument('--mesa-dir', type=Path, default=None, help='Override path to clean Mesa 24.3.4 tree')
    ap.add_argument('--edk2-msm8998-dir', type=Path, default=None, help='Override path to clean edk2-msm8998 tree')
    ap.add_argument('--components', default='kernel,drivers,toolchain,mesa',
                    help='Comma-separated components from {kernel,drivers,toolchain,mesa,uefi}')
    ap.add_argument('--kernel-base-stacked', action='store_true',
                    help='Set when --xnu-dir already has ios_sagit kernel_patch_stack applied')
    ap.add_argument('--check', action='store_true', help='Verify patches apply cleanly onto scratch copies in --patched-dir or check mode')
    args = ap.parse_args()

    wanted = {c.strip() for c in args.components.split(',') if c.strip()}
    valid = {'kernel', 'drivers', 'toolchain', 'mesa', 'uefi'}
    unknown = wanted - valid
    if unknown:
        ap.error(f'Unknown component(s): {sorted(unknown)}')

    repo = CFG.repo_root
    lock = json.loads((repo / 'upstreams.lock.json').read_text(encoding='utf-8'))
    patched_root = args.patched_dir.resolve()
    up_root = args.upstreams_dir.resolve()
    summary: dict[str, dict] = {}

    sagit_src = (args.sagit_dir or (up_root / 'git/ios_sagit')).resolve()
    if not sagit_src.is_dir():
        alt = up_root / 'ios_sagit'
        if alt.is_dir():
            sagit_src = alt

    if 'drivers' in wanted or 'toolchain' in wanted:
        assert sagit_src.is_dir(), f'Missing clean ios_sagit source at {sagit_src}'
        sagit_dst = patched_root / 'ios_sagit'
        if not args.check or sagit_dst != sagit_src:
            clone_or_copy(sagit_src, sagit_dst)
        if 'drivers' in wanted:
            added = copy_sony_drivers(repo / 'drivers/sony', sagit_dst)
            drv_patches = series_patches(repo / 'drivers/patches')
            for p in drv_patches:
                run_git_apply(sagit_dst, p, check_only=args.check)
            if not args.check:
                for script_name in ('bridge_sony_watchdog_policy.py', 'sony_ui_control_policy.py'):
                    src_script = repo / 'scripts' / script_name
                    if src_script.is_file():
                        (sagit_dst / 'scripts').mkdir(parents=True, exist_ok=True)
                        shutil.copy2(src_script, sagit_dst / 'scripts' / script_name)
            summary['drivers'] = {'target': str(sagit_dst), 'sony_files': added, 'patches_checked': len(drv_patches)}
        if 'toolchain' in wanted:
            tc_patch = repo / 'toolchain/patches/ios_sagit-toolchain.patch'
            run_git_apply(sagit_dst, tc_patch, check_only=args.check)
            if not args.check:
                subprocess.run([sys.executable, '-m', 'py_compile', str(sagit_dst / 'scripts/toolchain.py')], check=True)
            summary['toolchain'] = {'target': str(sagit_dst), 'patch': tc_patch.name}

    if 'kernel' in wanted:
        xnu_src = (args.xnu_dir or (up_root / 'git/xnu')).resolve()
        if not xnu_src.is_dir():
            alt = up_root / 'xnu'
            if alt.is_dir():
                xnu_src = alt
        xnu_dst = patched_root / 'xnu'
        if xnu_src.is_dir():
            if not args.check or xnu_dst != xnu_src:
                clone_or_copy(xnu_src, xnu_dst)
        else:
            tar_xnu_init = up_root / 'tarballs' / lock['upstreams']['apple_xnu']['archive']
            assert tar_xnu_init.is_file(), f'Missing XNU source dir ({xnu_src}) and tarball ({tar_xnu_init})'
            if xnu_dst.exists():
                shutil.rmtree(xnu_dst)
            xnu_dst.mkdir(parents=True, exist_ok=True)
            with tarfile.open(tar_xnu_init) as tf:
                members = tf.getmembers()
                top = members[0].name.split('/')[0] if members else ''
                for m in members:
                    parts = m.name.split('/', 1)
                    if parts[0] != top or len(parts) < 2 or not parts[1]:
                        continue
                    m.name = parts[1]
                    tf.extract(m, path=xnu_dst, set_attrs=False)
        if not args.kernel_base_stacked:
            assert sagit_src.is_dir(), 'Unstacked XNU requires --sagit-dir / ios_sagit for kernel_patch_stack.py'
            tar_xnu = up_root / 'tarballs' / lock['upstreams']['apple_xnu']['archive']
            assert tar_xnu.is_file(), f'Missing XNU tarball {tar_xnu} for kernel_patch_stack'
            sys.path.insert(0, str(sagit_src / 'scripts'))
            from kernel_patch_stack import ensure_kernel_patch_stack, order_kernel_patches
            other_source_patches = set()
            for dependency in ('apfs-tools.json', 'usb-storage.json'):
                spec = sagit_src / 'tools' / dependency
                if spec.is_file():
                    other_source_patches.update(json.loads(spec.read_text(encoding='utf-8')).get('patches', []))
            other_source_patches.update({'apfsprogs-ios18-native-metadata.patch', 'go-apfs-sealed-readonly.patch'})
            base_patches = order_kernel_patches([
                p for p in (sagit_src / 'tools/patches').glob('*.patch')
                if p.name not in other_source_patches
            ])
            ensure_kernel_patch_stack(
                xnu_dst, base_patches, tar_xnu,
                lock['upstreams']['apple_xnu']['sha256'],
                patched_root / '.xnu-base-patches.log',
            )
        k_added = overlay_tree(repo / 'kernel/sony', xnu_dst)
        k_patches = series_patches(repo / 'kernel/patches')
        for p in k_patches:
            run_git_apply(xnu_dst, p, check_only=args.check)
        summary['kernel'] = {'target': str(xnu_dst), 'sony_files': k_added, 'patches': len(k_patches), 'check_only': args.check}

    if 'mesa' in wanted:
        mesa_src = (args.mesa_dir or (up_root / 'git/mesa')).resolve()
        assert mesa_src.is_dir(), f'Missing clean Mesa 24.3.4 tree at {mesa_src}'
        mesa_dst = patched_root / 'mesa'
        if not args.check or mesa_dst != mesa_src:
            clone_or_copy(mesa_src, mesa_dst)
        mp = repo / 'toolchain/patches/mesa-24.3.4-glibc-const.patch'
        run_git_apply(mesa_dst, mp, check_only=args.check)
        summary['mesa'] = {'target': str(mesa_dst), 'patch': mp.name, 'check_only': args.check}

    if 'uefi' in wanted:
        edk_src = (args.edk2_msm8998_dir or (up_root / 'git/edk2_msm8998')).resolve()
        assert edk_src.is_dir(), f'Missing clean edk2-msm8998 tree at {edk_src}'
        edk_dst = patched_root / 'edk2-msm8998'
        clone_or_copy(edk_src, edk_dst)
        edk2_src = up_root / 'git/edk2'
        if not edk2_src.is_dir():
            edk2_src = CFG.edk2_dir
        target_edk2 = edk_dst / 'Common/edk2'
        if edk2_src.is_dir() and not (target_edk2 / 'MdePkg').is_dir():
            if target_edk2.exists() or target_edk2.is_symlink():
                shutil.rmtree(target_edk2) if target_edk2.is_dir() else target_edk2.unlink()
            target_edk2.parent.mkdir(parents=True, exist_ok=True)
            shutil.copytree(edk2_src, target_edk2, symlinks=True)
        wired_submods = 0
        for sname, sentry in sorted(lock['upstreams'].get('edk2_msm8998_submodules', {}).items()):
            src_sub = up_root / 'git' / sname
            dst_sub = edk_dst / sentry['path']
            if src_sub.is_dir() and (not dst_sub.exists() or (dst_sub.is_dir() and not any(dst_sub.iterdir()))):
                if dst_sub.exists():
                    shutil.rmtree(dst_sub)
                dst_sub.parent.mkdir(parents=True, exist_ok=True)
                shutil.copytree(src_sub, dst_sub, symlinks=True)
                wired_submods += 1
        u_added = overlay_tree(repo / 'uefi/SonyProbe', edk_dst / 'SonyProbe')
        summary['uefi'] = {'target': str(edk_dst), 'sonyprobe_files': u_added, 'wired_submodules': wired_submods}

    print(json.dumps({'passed': True, 'summary': summary}, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
