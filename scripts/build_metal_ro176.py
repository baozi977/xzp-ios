#!/usr/bin/env python3
"""Compile isolated ARM64 QcomMTLDriver + metalctl for ro176 (Fix 1A + Fix 12C) and emit gpu.trustcache."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

from env_config import CFG


EXPECTED_COMPILER_SHA = 'be7806f2703b0bec425f2341e775b41b3398ede85cc69b659651268ab73cc8f0'
EXPECTED_COMPILER_CDHASH = '5fce1dc101322052bb67641cf921c4e79b64d6b0'


def load_toolchain(sagit_root: Path):
    spec = importlib.util.spec_from_file_location('toolchain', sagit_root / 'scripts/toolchain.py')
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify_embedded_code_pages_sha256(bridge_trustcache, image: bytes) -> str:
    entries = bridge_trustcache.code_directory_entries(image)
    assert len(entries) == 1 and entries[0][1] == 2
    ncmds = struct.unpack_from('<I', image, 16)[0]
    pos = 32
    sig_off = sig_len = 0
    for _ in range(ncmds):
        cmd, sz = struct.unpack_from('<II', image, pos)
        if cmd == 0x1d:
            sig_off, sig_len = struct.unpack_from('<II', image, pos + 8)
        pos += sz
    assert sig_off and sig_off + sig_len <= len(image)
    sig = image[sig_off : sig_off + sig_len]
    sb_magic, sb_len, sb_count = struct.unpack_from('>III', sig, 0)
    assert sb_magic == 0xfade0cc0 and sb_len <= len(sig)
    verified_cd = False
    for slot in range(sb_count):
        kind, cd_off = struct.unpack_from('>II', sig, 12 + 8 * slot)
        if kind != 0:
            continue
        cd_magic, _cd_len, _ver, _flags, hash_off, _ident_off, _n_spec, n_code, code_limit, hash_sz, hash_type, _plat, page_sz_log2 = struct.unpack_from(
            '>IIIIIIIIIBBBB', sig, cd_off
        )
        assert cd_magic == 0xfade0c02 and hash_sz == 32 and hash_type == 2
        page_sz = 1 << page_sz_log2
        assert page_sz in (4096, 16384) and n_code == (code_limit + page_sz - 1) // page_sz
        for p_idx in range(n_code):
            p_start = p_idx * page_sz
            p_end = min(code_limit, p_start + page_sz)
            expected_slot = sig[cd_off + hash_off + p_idx * 32 : cd_off + hash_off + (p_idx + 1) * 32]
            actual_slot = hashlib.sha256(image[p_start:p_end]).digest()
            assert actual_slot == expected_slot, f'CodeDirectory page {p_idx} SHA-256 mismatch!'
        verified_cd = True
    assert verified_cd
    return entries[0][0].hex()


def run_cmd(cmd: list[str | Path], env: dict[str, str]) -> subprocess.CompletedProcess:
    str_cmd = [str(x) for x in cmd]
    proc = subprocess.run(str_cmd, env=env, capture_output=True, text=True, timeout=180)
    if proc.returncode != 0:
        raise RuntimeError(
            f"Command failed (rc={proc.returncode}): {' '.join(str_cmd)}\n"
            f"STDOUT:\n{proc.stdout[-2000:]}\nSTDERR:\n{proc.stderr[-2000:]}"
        )
    return proc


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--sagit', type=Path, default=CFG.patched_sagit, help='Patched ios_sagit tree')
    ap.add_argument('--compiler-assets', type=Path, default=CFG.work / 'gpu-compiler-assets/QcomMTLDriver.bundle',
                    help='Directory holding prebuilt QcomGPUCompiler.dylib, .air, default.qmetallib')
    ap.add_argument('--out', type=Path, default=CFG.work / 'ro176-metal')
    ap.add_argument('--sdk', type=Path, default=CFG.ios_sdk)
    ap.add_argument('--verify-compiler-pin', action='store_true')
    args = ap.parse_args()

    sagit = args.sagit.resolve()
    out_root = args.out.resolve()
    assets_dir = args.compiler_assets.resolve()
    sdk = (args.sdk or CFG.require_path('ios_sdk', 'XZPIOS_IOS_SDK')).resolve()

    env = dict(os.environ)
    extra_ld = [d for d in (*CFG.compat_lib_dirs, CFG.llvm23_host_lib) if d]
    if extra_ld:
        env['LD_LIBRARY_PATH'] = ':'.join([*extra_ld, env.get('LD_LIBRARY_PATH', '')]).strip(':')
    if CFG.llvm23_host_bin:
        env['PATH'] = CFG.llvm23_host_bin + ':' + env.get('PATH', '')
    os.environ.update(env)

    sys.path.insert(0, str(sagit / 'scripts'))
    import bridge_trustcache
    import gpu_archive_context

    tc = load_toolchain(sagit)
    mtl_src_dir = sagit / 'drivers/gpu/QcomMTL'
    gpuctl_dir = sagit / 'tools/gpuctl'
    inc_dir = sagit / 'drivers/include'
    m0_gen = sagit / 'build/drivers/generated/GPU'
    llvm_headers = sagit / 'build/gpu-compiler/include'
    runtime_dylib = assets_dir / 'QcomGPUCompiler.dylib'
    assert runtime_dylib.is_file(), f'Missing {runtime_dylib}; build QcomGPUCompiler.dylib with toolchain.py first'
    if args.verify_compiler_pin:
        assert sha256(runtime_dylib) == EXPECTED_COMPILER_SHA
    assert llvm_headers.is_dir() and m0_gen.is_dir(), f'Expected generated headers under {sagit / "build"}'

    mtl_tex_text = (mtl_src_dir / 'MetalTexture.h').read_text(encoding='utf-8')
    assert 'minImageBytes=blockRows?(blockRows-1)*pitch+activeRowBytes:0;' in mtl_tex_text
    mtl_mm_text = (mtl_src_dir / 'QcomMTL.mm').read_text(encoding='utf-8')
    for tok in (
        'MaxPipelinedQueueJobs = 4;',
        'MaxCommandBufferOperations = 2048;',
        '_completions.pending()>=MaxPipelinedQueueJobs',
        '1*NSEC_PER_MSEC',
        'SubmissionNotifiedErrorStatus',
    ):
        assert tok in mtl_mm_text, f'Missing QcomMTL.mm token: {tok}'

    build_dir = out_root / 'metal/build'
    gen_dir = build_dir / 'generated'
    obj_mtl = build_dir / 'obj/QcomMTLDriver'
    staging = build_dir / 'gpu-rootfs'
    for d in (gen_dir, obj_mtl, staging):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True, exist_ok=True)

    def overlay_read(path: Path) -> bytes:
        resolved = path.resolve()
        try:
            rel = resolved.relative_to(sagit).as_posix()
        except ValueError:
            return resolved.read_bytes()
        cand = CFG.repo_root / 'drivers/sony' / rel.removeprefix('drivers/gpu/')
        if cand.is_file():
            return cand.read_bytes()
        return resolved.read_bytes()

    compiler_ver = run_cmd([tc.BIN / 'clang++-arm64', '--version'], env).stdout.strip()
    archive_ctx = gpu_archive_context.build_context(sagit, runtime_dylib, m0_gen, compiler_ver, read=overlay_read)
    ctx_bytes = bytes.fromhex(archive_ctx['context'])
    (gen_dir / 'GPUArchiveBuild.h').write_text(
        '// Generated by build_metal_ro176.py.\n#pragma once\n#include <stdint.h>\n'
        'namespace GPUArchiveBuild { constexpr uint8_t Context[32] = {'
        + ','.join(f'0x{b:02x}' for b in ctx_bytes)
        + '}; }\n',
        encoding='utf-8',
    )
    (gen_dir / 'archive-build.json').write_text(json.dumps(archive_ctx, indent=2) + '\n', encoding='utf-8')

    installed_bundle = staging / 'System/Library/Extensions/QcomMTLDriver.bundle'
    installed_bundle.mkdir(parents=True, exist_ok=True)
    shutil.copy2(runtime_dylib, installed_bundle / 'QcomGPUCompiler.dylib')
    (installed_bundle / 'QcomGPUCompiler.dylib').chmod(0o644)

    mtl_sources = [
        mtl_src_dir / 'QcomMTL.mm',
        gpuctl_dir / 'GPUConnection.cpp',
        tc.TOOLS / 'gpu-compiler/MSL.cpp',
        tc.TOOLS / 'gpu-compiler/AIRRuntime.cpp',
        tc.TOOLS / 'gpu-compiler/Compiler.cpp',
    ]
    mtl_inc_dirs = [
        gen_dir,
        inc_dir,
        mtl_src_dir,
        gpuctl_dir,
        tc.TOOLS / 'include',
        tc.TOOLS / 'gpuctl',
        tc.TOOLS / 'gpu-compiler',
        llvm_headers,
        m0_gen,
    ]
    exception_names = {'MSL.cpp', 'AIRRuntime.cpp', 'Compiler.cpp'}
    mtl_objs: list[Path] = []
    for src in mtl_sources:
        obj = obj_mtl / (src.name + '.o')
        objc_flags = ['-fobjc-arc', '-fblocks', '-fobjc-exceptions', '-fvisibility=hidden'] if src.suffix == '.mm' else []
        exc_flag = '-fexceptions' if src.name in exception_names else '-fno-exceptions'
        run_cmd([
            tc.BIN / 'clang++-arm64', '-isysroot', sdk, '-std=c++17', exc_flag, '-fno-rtti',
            '-Wall', '-Wextra', '-Werror', '-O2', '-mcpu=generic', '-march=armv8-a+crc+crypto',
            *['-I' + str(p) for p in mtl_inc_dirs], *objc_flags,
            '-c', src, '-o', obj,
        ], env)
        mtl_objs.append(obj)

    llvm_tbd = (sdk / 'usr/lib/libLLVM.tbd').read_text(encoding='utf-8')
    for obj in mtl_objs:
        undef = run_cmd([tc.host('llvm-nm'), '--undefined-only', obj], env).stdout
        for sym in re.findall(r'\b(_LLVM\w+)\b', undef):
            assert re.search(r'\b' + re.escape(sym) + r'\b', llvm_tbd), f'Missing LLVM symbol {sym}'

    mtl_out = installed_bundle / 'QcomMTLDriver'
    run_cmd([
        tc.host('ld64.lld'), '-arch', 'arm64', '-syslibroot', sdk,
        '-platform_version', 'ios', '18.6', '18.6', '-o', mtl_out, *mtl_objs,
        '-adhoc_codesign',
        '-dylib', '-install_name', '@rpath/QcomMTLDriver.bundle/QcomMTLDriver', '-lobjc', '-lc++',
        '-exported_symbol', '_QcomMTLCreateDevice',
        '-exported_symbol', '_QcomMTLCreateSystemDefaultDevice',
        '-exported_symbol', '_QcomMTLEncodeComposition',
        '-exported_symbol', '_OBJC_CLASS_$_QcomMTLDevice',
        '-exported_symbol', '_OBJC_METACLASS_$_QcomMTLDevice',
        '-lSystem', '-framework', 'IOKit', '-framework', 'CoreFoundation',
        '-framework', 'Foundation', '-framework', 'Metal', '-framework', 'IOSurface',
        installed_bundle / 'QcomGPUCompiler.dylib',
        sdk / 'usr/lib/libLLVM.tbd',
        '-rpath', '@executable_path', '-lobjc', '-lc++',
    ], env)
    mtl_out.chmod(0o755)
    assert struct.unpack_from('<4I', mtl_out.read_bytes()) == (0xfeedfacf, 0x100000c, 0, 6)

    mtl_cdhash = verify_embedded_code_pages_sha256(bridge_trustcache, mtl_out.read_bytes())
    compiler_cdhash = verify_embedded_code_pages_sha256(bridge_trustcache, (installed_bundle / 'QcomGPUCompiler.dylib').read_bytes())
    if args.verify_compiler_pin:
        assert compiler_cdhash == EXPECTED_COMPILER_CDHASH

    shutil.copy2(mtl_src_dir / 'Info.plist', installed_bundle / 'Info.plist')
    (installed_bundle / 'Info.plist').chmod(0o644)
    for asset_name in (
        'ConstantWindows.air', 'IntegerTextures.air', 'NOTICE.Mesa.txt',
        'SampleShading.air', 'Shaders.air', 'Textures.air', 'default.qmetallib',
    ):
        src_asset = assets_dir / asset_name
        if src_asset.is_file():
            dst_asset = installed_bundle / asset_name
            shutil.copy2(src_asset, dst_asset)
            dst_asset.chmod(0o644)

    ctl_obj = obj_mtl / 'metalctl.mm.o'
    ctl_inc = [gpuctl_dir, inc_dir, gen_dir, mtl_src_dir, tc.TOOLS / 'include', tc.TOOLS / 'gpuctl', tc.TOOLS / 'gpu-compiler', m0_gen]
    run_cmd([
        tc.BIN / 'clang++-arm64', '-isysroot', sdk, '-std=c++17', '-fno-exceptions', '-fno-rtti',
        '-Wall', '-Wextra', '-Werror', '-O2', '-mcpu=generic', '-march=armv8-a+crc+crypto',
        *['-I' + str(p) for p in ctl_inc],
        '-fobjc-arc', '-fblocks', '-fobjc-exceptions', '-fvisibility=hidden',
        '-c', gpuctl_dir / 'metalctl.mm', '-o', ctl_obj,
    ], env)
    ctl_out = staging / 'usr/local/bin/metalctl'
    ctl_out.parent.mkdir(parents=True, exist_ok=True)
    run_cmd([
        tc.host('ld64.lld'), '-arch', 'arm64', '-syslibroot', sdk,
        '-platform_version', 'ios', '18.6', '18.6', '-o', ctl_out, ctl_obj,
        '-adhoc_codesign',
        '-lSystem', '-framework', 'IOKit', '-framework', 'CoreFoundation',
        '-framework', 'Foundation', '-framework', 'Metal', '-framework', 'IOSurface',
        '-framework', 'QuartzCore', '-framework', 'CoreGraphics', '-lobjc', '-lc++',
    ], env)
    ctl_out.chmod(0o755)
    assert struct.unpack_from('<4I', ctl_out.read_bytes()) == (0xfeedfacf, 0x100000c, 0, 2)
    ctl_cdhash = verify_embedded_code_pages_sha256(bridge_trustcache, ctl_out.read_bytes())

    tc_bytes, tc_execs = bridge_trustcache.development_module([installed_bundle, ctl_out])
    tc_info = bridge_trustcache.module_info(tc_bytes)
    assert tc_info['version'] == 1 and tc_info['entries'] == 3 and tc_info['bytes'] == 90
    tc_path = build_dir / 'gpu.trustcache'
    tc_path.write_bytes(tc_bytes)

    receipt = {
        'passed': True,
        'candidate': 'ro176-gmem-spill-token-bgra',
        'qcom_mtl_driver': {'path': str(mtl_out), 'bytes': mtl_out.stat().st_size, 'sha256': sha256(mtl_out), 'cdhash': mtl_cdhash},
        'qcom_gpu_compiler': {'path': str(installed_bundle / 'QcomGPUCompiler.dylib'), 'sha256': sha256(installed_bundle / 'QcomGPUCompiler.dylib'), 'cdhash': compiler_cdhash},
        'metalctl': {'path': str(ctl_out), 'sha256': sha256(ctl_out), 'cdhash': ctl_cdhash},
        'gpu_trustcache': {'path': str(tc_path), **tc_info, 'executables': tc_execs},
    }
    (out_root / 'metal-ro176-receipt.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(receipt, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
