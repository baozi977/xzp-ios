#!/usr/bin/env python3
"""First-time offline builder for Mesa 24.3.4 IR3 QcomGPUCompiler.dylib, system .air/.qmetallib shaders, and baseline gpu.trustcache."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess

from env_config import CFG


REQUIRED_BUNDLE_ASSETS = (
    'QcomGPUCompiler.dylib',
    'ConstantWindows.air',
    'IntegerTextures.air',
    'NOTICE.Mesa.txt',
    'SampleShading.air',
    'Shaders.air',
    'Textures.air',
    'default.qmetallib',
)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_toolchain(sagit_root: Path):
    spec = importlib.util.spec_from_file_location('toolchain', sagit_root / 'scripts/toolchain.py')
    assert spec and spec.loader, f'Missing toolchain.py under {sagit_root}'
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def ensure_mesa_glibc_const_fix(mesa_root: Path) -> dict[str, dict[str, str]]:
    """Apply the minimal const-correctness patches for newer glibc headers if not already present."""
    fixes = {}
    blob = mesa_root / 'src/util/blob.c'
    if blob.is_file():
        old_bytes = blob.read_bytes()
        text = old_bytes.decode('utf-8')
        old, new = '   uint8_t *nul;', '   const uint8_t *nul;'
        if old in text:
            assert text.count(old) == 1
            blob.write_text(text.replace(old, new, 1), encoding='utf-8')
        fixes['blob.c'] = {'before_sha256': hashlib.sha256(old_bytes).hexdigest(), 'after_sha256': sha256(blob)}

    u_printf = mesa_root / 'src/util/u_printf.c'
    if u_printf.is_file():
        old_bytes = u_printf.read_bytes()
        text = old_bytes.decode('utf-8')
        old, new = '      char *spec_pos = strpbrk(', '      const char *spec_pos = strpbrk('
        if old in text:
            assert text.count(old) == 1
            u_printf.write_text(text.replace(old, new, 1), encoding='utf-8')
        fixes['u_printf.c'] = {'before_sha256': hashlib.sha256(old_bytes).hexdigest(), 'after_sha256': sha256(u_printf)}
    return fixes


def setup_llvm23_strip_alias(llvm23_bin: Path, alias_dir: Path, env: dict[str, str]) -> str | None:
    strip = llvm23_bin / 'llvm-strip'
    if not strip.is_file():
        found = shutil.which('llvm-strip-23') or shutil.which('llvm-strip')
        if not found:
            return None
        strip = Path(found)
    alias_dir.mkdir(parents=True, exist_ok=True)
    alias = alias_dir / 'llvm-strip'
    if alias.exists() or alias.is_symlink():
        if alias.resolve() != strip.resolve():
            alias.unlink()
            alias.symlink_to(strip)
    else:
        alias.symlink_to(strip)
    res = subprocess.run([str(alias), '--version'], env=env, capture_output=True, text=True, timeout=30, check=True)
    return res.stdout.splitlines()[0] if res.stdout else 'llvm-strip'


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--sagit', type=Path, default=CFG.patched_sagit, help='Patched ios_sagit tree')
    ap.add_argument('--mesa', type=Path, default=CFG.mesa_dir, help='Patched Mesa 24.3.4 tree')
    ap.add_argument('--sdk', type=Path, default=CFG.ios_sdk, help='iPhoneOS18.6.sdk directory')
    ap.add_argument('--out', type=Path, default=CFG.work / 'gpu-compiler-assets',
                    help='Output directory holding QcomMTLDriver.bundle/, gpu-rootfs/, and gpu.trustcache')
    ap.add_argument('--llvm23-bin', default=CFG.llvm23_host_bin, help='Host LLVM 23 bin directory (for llvm-strip)')
    ap.add_argument('--llvm23-lib', default=CFG.llvm23_host_lib, help='Host libLLVM-23 library directory')
    ap.add_argument('--llvm23-inc', default=CFG.llvm23_host_inc, help='Host LLVM 23 include directory')
    args = ap.parse_args()

    sagit = args.sagit.resolve()
    mesa = args.mesa.resolve()
    sdk = (args.sdk or CFG.require_path('ios_sdk', 'XZPIOS_IOS_SDK')).resolve()
    out_dir = args.out.resolve()
    assert (sagit / 'scripts/toolchain.py').is_file(), f'Missing patched ios_sagit at {sagit}'
    assert (mesa / 'meson.build').is_file(), f'Missing Mesa 24.3.4 tree at {mesa}'
    assert (sdk / 'usr/lib/libLLVM.tbd').is_file(), f'Missing libLLVM.tbd inside SDK {sdk}'

    out_dir.mkdir(parents=True, exist_ok=True)
    mesa_stage = sagit / 'build/gpu-compiler/mesa'
    mesa_stage.parent.mkdir(parents=True, exist_ok=True)
    if mesa_stage != mesa:
        if mesa_stage.is_symlink() and mesa_stage.resolve() != mesa:
            mesa_stage.unlink()
        if not mesa_stage.exists():
            mesa_stage.symlink_to(mesa)

    const_fixes = ensure_mesa_glibc_const_fix(mesa_stage)

    env = dict(os.environ)
    llvm23_bin = Path(args.llvm23_bin).resolve() if args.llvm23_bin else Path('/usr/lib/llvm-23/bin')
    aliases = out_dir / 'host-aliases'
    path_parts = [str(aliases)]
    if CFG.llvm_bin:
        path_parts.append(CFG.llvm_bin)
    if llvm23_bin.is_dir():
        path_parts.append(str(llvm23_bin))
    path_parts.append(env.get('PATH', ''))
    env['PATH'] = os.pathsep.join(p for p in path_parts if p)

    ld_parts = [*CFG.compat_lib_dirs]
    if args.llvm23_lib:
        ld_parts.extend([args.llvm23_lib, str(Path(args.llvm23_lib).parent / 'llvm-23/lib')])
    if env.get('LD_LIBRARY_PATH'):
        ld_parts.append(env['LD_LIBRARY_PATH'])
    env['LD_LIBRARY_PATH'] = os.pathsep.join(p for p in ld_parts if p)
    env['LLVM23_HOST_LIB'] = args.llvm23_lib
    env['LLVM23_HOST_INC'] = args.llvm23_inc
    if args.llvm23_lib:
        pc_dir = Path(args.llvm23_lib) / 'pkgconfig'
        if pc_dir.is_dir():
            env['PKG_CONFIG_PATH'] = os.pathsep.join(p for p in (str(pc_dir), env.get('PKG_CONFIG_PATH', '')) if p)

    llvm_strip_version = setup_llvm23_strip_alias(llvm23_bin, aliases, env)
    os.environ.update(env)

    tc = load_toolchain(sagit)
    log_path = out_dir / 'build.log'
    with log_path.open('wb') as log_f:
        saved_out, saved_err = os.dup(1), os.dup(2)
        os.dup2(log_f.fileno(), 1)
        os.dup2(log_f.fileno(), 2)
        try:
            tc.build_gpu_metal()
        finally:
            os.dup2(saved_out, 1)
            os.dup2(saved_err, 2)
            os.close(saved_out)
            os.close(saved_err)

    src_bundle = sagit / 'build/output/QcomMTLDriver.bundle'
    assert src_bundle.is_dir(), f'Expected {src_bundle} after build_gpu_metal()'
    dst_bundle = out_dir / 'QcomMTLDriver.bundle'
    if dst_bundle.exists():
        shutil.rmtree(dst_bundle)
    shutil.copytree(src_bundle, dst_bundle, symlinks=True)

    for req in REQUIRED_BUNDLE_ASSETS:
        p = dst_bundle / req
        assert p.is_file(), f'Missing compiler asset {p}'
    compiler_dylib = dst_bundle / 'QcomGPUCompiler.dylib'
    assert struct.unpack_from('<4I', compiler_dylib.read_bytes()) == (0xfeedfacf, 0x100000c, 0, 6)

    staging = sagit / 'build/output/gpu-rootfs'
    if staging.is_dir():
        dst_rootfs = out_dir / 'gpu-rootfs'
        if dst_rootfs.exists():
            shutil.rmtree(dst_rootfs)
        shutil.copytree(staging, dst_rootfs, symlinks=True)

    src_tc = sagit / 'build/output/gpu.trustcache'
    tc_sha = None
    if src_tc.is_file():
        dst_tc = out_dir / 'gpu.trustcache'
        shutil.copy2(src_tc, dst_tc)
        tc_sha = sha256(dst_tc)

    receipt = {
        'passed': True,
        'bundle_dir': str(dst_bundle),
        'qcom_gpu_compiler': {
            'path': str(compiler_dylib),
            'bytes': compiler_dylib.stat().st_size,
            'sha256': sha256(compiler_dylib),
        },
        'assets': {name: {'bytes': (dst_bundle / name).stat().st_size, 'sha256': sha256(dst_bundle / name)}
                   for name in REQUIRED_BUNDLE_ASSETS},
        'gpu_trustcache_sha256': tc_sha,
        'llvm_strip': llvm_strip_version,
        'mesa_const_fixes': const_fixes,
        'build_log': str(log_path),
    }
    (out_dir / 'compiler-receipt.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(receipt, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
