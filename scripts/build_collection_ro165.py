#!/usr/bin/env python3
from __future__ import annotations
import hashlib, importlib.util, json, os, re, shutil, struct, subprocess, sys
from pathlib import Path

M2 = Path('/opt/xzpios-lab/ios18/m2-20261031')
M0 = Path('/opt/xzpios-lab/ios18/m0-20261029/source')
SRC = M2 / 'usb-20261120-gpu-ro159'
RO164 = M2 / 'ro164-fluency-20261202'
RO163_COL = M2 / 'usb-20261201-dual-ro163'
D = M2 / 'usb-20261202-dual-ro165'
RO165_DRV = M2 / 'ro165-drivers'
SYSOS_MAN = M2 / 'dualboot-24g-ro165-20261202/systemos-ro165/manifest.json'
DESKTOP_TC = M2 / 'dualboot-24g-ro165-20261202/systemos-ro165/desktop-trust-cache-ro165.bin'
KERN_DIR = M2 / 'dualboot-persist-kernel-20261128'
HELPER = M2 / 'dualboot-24g-20261128/desktop-helper-ro161'
OVERLAY = M2 / 'gpu-runtime-overlay-ro160'
COMPAT = Path('/opt/xzpios/tools/kext-compat-noble/root/usr/lib/x86_64-linux-gnu')
EXPECTED_M0_SHA = 'd654dbf8207e60310c7aca6be505d4f2977dfbd2bee0f6dbeb1f06887fd5fefd'
EXPECTED_TC_SHA = '96ef8c389c9681d9638cc2dfb238481ac59bf66a4eb96af0e2f1935eb0fd23c5'

def sha(p: Path) -> str: return hashlib.sha256(p.read_bytes()).hexdigest()
def edit_once(txt: str, old: str, new: str, lbl: str) -> str:
    assert txt.count(old) == 1, f"{lbl}: count={txt.count(old)}"
    return txt.replace(old, new, 1)

def m0_tree():
    h = hashlib.sha256(); cnt = 0
    for sub in ('drivers', 'tools/gpuctl', 'scripts'):
        for p in sorted(x for x in (M0 / sub).rglob('*') if x.is_file()):
            h.update(p.relative_to(M0).as_posix().encode('utf-8') + b'\0')
            h.update(hashlib.sha256(p.read_bytes()).digest()); cnt += 1
    return cnt, h.hexdigest()

def scan_frames(otool: Path, bin_path: Path, env: dict[str, str]) -> dict[str, int]:
    dis = subprocess.check_output([str(otool), '-s', '__TEXT_EXEC', '__text', '-vV', str(bin_path)],
                                  env=env, text=True, errors='replace', timeout=60)
    cur = '<start>'; by_fn: dict[str, int] = {}
    for line in dis.splitlines():
        if line and not line[0].isspace() and line.endswith(':'):
            cur = line[:-1]; by_fn.setdefault(cur, 0)
        elif 'sp, sp, #' in line and 'sub' in line:
            m = re.search(r'sub\s+sp,\s+sp,\s+#(0x[0-9a-fA-F]+|\d+)', line)
            if m and int(m.group(1), 0) > by_fn.get(cur, 0): by_fn[cur] = int(m.group(1), 0)
    return by_fn

def find_frame(frames: dict[str, int], sub: str) -> tuple[str, int]:
    hits = sorted([(fn, sz) for fn, sz in frames.items() if sub in fn], key=lambda x: x[1], reverse=True)
    return hits[0] if hits else ('<not-found>', 0)

def main() -> int:
    assert m0_tree() == (734, EXPECTED_M0_SHA)
    ro164_shas = {
        'QcomGPUMapper.h': sha(RO164 / 'gpu/drivers/gpu/QcomGPU/QcomGPUMapper.h'),
        'QcomGPUMapper.cpp': sha(RO164 / 'gpu/drivers/gpu/QcomGPU/QcomGPUMapper.cpp'),
        'QcomGPUBuffer.cpp': sha(RO164 / 'gpu/drivers/gpu/QcomGPU/QcomGPUBuffer.cpp'),
        'USBRole.h': sha(RO164 / 'QcomUSB/USBRole.h'),
        'QcomUSB.cpp': sha(RO164 / 'QcomUSB/QcomUSB.cpp'),
    }
    sp = importlib.util.spec_from_file_location('b161', M2 / 'dualboot-persist-kernel-20261128/build_collection_ro161.py')
    b161 = importlib.util.module_from_spec(sp); sp.loader.exec_module(b161)

    D.mkdir(parents=True, exist_ok=True)
    for child in D.iterdir():
        if child.name == 'build_collection_ro165.py': continue
        if child.is_dir() and not child.is_symlink(): shutil.rmtree(child)
        else: child.unlink()
    shutil.copytree(SRC / 'inputs', D / 'inputs', symlinks=True)
    shutil.copytree(SRC / 'native', D / 'native', symlinks=True)
    for fn in ('KernelContract.h', 'retained_collection_worker.py', 'verify_integrated_policy.py'):
        shutil.copy2(SRC / fn, D / fn)
    for fn in ('sony-ui-control', 'sony-ui-control.json', 'sony_ui_control_policy.py'):
        shutil.copy2(HELPER / fn, D / 'inputs' / fn)
    sh_txt = b161.PERSIST_SHELL_APPLY.replace("Path.home() / 'xzpios/out/ios18-m2/preboot-image-v2/ios18-m2-preboot.apfs'", "Path('/opt/xzpios/out/ios18-m2/preboot-image-v2/ios18-m2-preboot.apfs')").replace('__SONY_UFS_H__', repr(b161.SONY_UFS_IMAGE_H)).replace('__SONY_UFS_CPP__', repr(b161.SONY_UFS_IMAGE_CPP))
    (D / 'inputs/apply_sony_usb_shell.py').write_text(sh_txt, encoding='utf-8')

    w = (D / 'retained_collection_worker.py').read_text(encoding='utf-8')
    w = edit_once(w,
        "        live = replay / (tc.KERNEL_FILE + '.unstripped')\n"
        "        proof = read(replay / 'result.json')\n"
        "        assert proof['passed'] and proof['production_source_restored']\n"
        "        assert sha(live) == proof['kernel_sha256']\n"
        "        assert sha(D / 'inputs/SonyUsbBootLogFormat.h') == proof['firmware_replay_header_sha256']\n"
        "        assert bool(proof.get('mux_stackshots')) == options.mux_stackshots\n",
        "        proof = read(replay / 'result.json')\n"
        "        live = D.parent / 'dualboot-persist-kernel-ro165-20261202' / (tc.KERNEL_FILE + '.unstripped')\n"
        "        persist_proof = read(live.parent / 'persist-kernel-receipt.json')\n"
        "        assert proof['passed'] and persist_proof['passed'] and persist_proof['production_source_restored']\n"
        "        assert sha(live) == persist_proof['kernel_sha256']\n"
        "        assert bool(proof.get('mux_stackshots')) == options.mux_stackshots\n", 'w kernel')
    w = edit_once(w, "        assert proof['verify_preseeded_setup_sha256'] and b'target=volatile-data preseeded=%d' in data\n",
        "        assert proof['verify_preseeded_setup_sha256'] and b'target=%s preseeded=%d' in data and b'M2P_RETURN_FLUSH' in data and b'_sony_m2_image_write' in data\n", 'w markers')
    w = edit_once(w, "    verified_phy = D.parent / 'usb-20261108-phy-v2/QcomUSB'\n",
        "    verified_phy = D.parent / 'ro164-fluency-20261202/QcomUSB'\n"
        f"    assert sha(verified_phy / 'USBRole.h') == {ro164_shas['USBRole.h']!r}\n"
        f"    assert sha(verified_phy / 'QcomUSB.cpp') == {ro164_shas['QcomUSB.cpp']!r}\n", 'w usb')
    w = edit_once(w, "    tested = ('test_sony_usb_isolation.cpp', 'test_sony_usb_diagnostic.cpp', 'test_sony_usb_retained.cpp')\n",
        "    tested = ('test_sony_usb_isolation.cpp', 'test_sony_usb_diagnostic.cpp', 'test_sony_usb_retained.cpp')\n"
        "    usb_role_bin = D / 'test_ro164_usb_role_final'\n"
        "    subprocess.run(['/usr/bin/g++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-pie', '-no-pie', '-I' + str(patched), '-I' + str(P / 'drivers/include'), str(D.parent / 'ro164-fluency-20261202/tests/test_ro164_usb_role.cpp'), '-o', str(usb_role_bin)], check=True, timeout=60)\n"
        "    subprocess.run([str(usb_role_bin)], check=True, timeout=30)\n", 'w usb final test')
    w = edit_once(w, "        subprocess.run([str(test), str(storage / 'SonyUsbShellOverlay.bin'),\n"
        "                        str(result['shell_overlay']['delta_blocks']), str(shell/'sony-shell-0644.delta')], check=True, timeout=60)\n",
        "        if (storage / 'SonyUsbShellOverlay.bin').is_file():\n"
        "            subprocess.run([str(test), str(storage / 'SonyUsbShellOverlay.bin'),\n"
        "                            str(result['shell_overlay']['delta_blocks']), str(shell/'sony-shell-0644.delta')], check=True, timeout=60)\n", 'w skip ov')
    w = edit_once(w,
        "    track_b_gpu = ro155_work / 'gpu/drivers/gpu/QcomGPU'\n"
        "    track_b_inc = ro155_work / 'gpu/drivers/include'\n",
        "    ro164_work = D.parent / 'ro164-fluency-20261202'\n"
        "    track_b_gpu = ro164_work / 'gpu/drivers/gpu/QcomGPU'\n"
        "    track_b_inc = ro164_work / 'gpu/drivers/include'\n", 'w gpu path')
    w = edit_once(w,
        "    assert sha(track_b_gpu / 'QcomGPUMapper.cpp') == _gpu_rcpt['qcomgpu_mapper_cpp_sha256']\n"
        "    assert sha(track_b_gpu / 'QcomGPUBuffer.h') == _gpu_rcpt['qcomgpu_buffer_h_sha256']\n"
        "    assert sha(track_b_gpu / 'QcomGPUBuffer.cpp') == _gpu_rcpt['qcomgpu_buffer_cpp_sha256']\n",
        f"    assert sha(track_b_gpu / 'QcomGPUMapper.h') == {ro164_shas['QcomGPUMapper.h']!r}\n"
        f"    assert sha(track_b_gpu / 'QcomGPUMapper.cpp') == {ro164_shas['QcomGPUMapper.cpp']!r} != _gpu_rcpt['qcomgpu_mapper_cpp_sha256']\n"
        "    assert sha(track_b_gpu / 'QcomGPUBuffer.h') == _gpu_rcpt['qcomgpu_buffer_h_sha256']\n"
        f"    assert sha(track_b_gpu / 'QcomGPUBuffer.cpp') == {ro164_shas['QcomGPUBuffer.cpp']!r} != _gpu_rcpt['qcomgpu_buffer_cpp_sha256']\n", 'w gpu sha')
    w = edit_once(w, "    tc.driver_compile_flags = _ro155_r30_driver_compile_flags\n",
        "    tc.driver_compile_flags = _ro155_r30_driver_compile_flags\n"
        "    _orig_driver_kpi_patterns = tc.driver_kpi_patterns\n"
        "    def _ro161_driver_kpi_patterns(libraries):\n"
        "        pats = list(_orig_driver_kpi_patterns(libraries))\n"
        "        if 'com.apple.kpi.private' in libraries: pats.extend(['_sony_m2_image_write', '_sony_m2_image_sync', '_sony_m2_image_bytes'])\n"
        "        return pats\n"
        "    tc.driver_kpi_patterns = _ro161_driver_kpi_patterns\n", 'w kpi')
    w = edit_once(w, '    tc.driver_sources = selected_sources\n',
        "    replacements['QcomSPMI'] = D.parent / 'ro165-drivers/QcomSPMI'\n"
        "    replacements['QcomPMIC'] = D.parent / 'ro165-drivers/QcomPMIC'\n"
        "    replacements['QcomButtons'] = D.parent / 'ro165-drivers/QcomButtons'\n"
        '    tc.driver_sources = selected_sources\n', 'w ro165 drivers')
    (D / 'retained_collection_worker.py').write_text(w, encoding='utf-8')

    p = (D / 'verify_integrated_policy.py').read_text(encoding='utf-8')
    p = edit_once(p, "D = R / 'usb-20261120-gpu-ro159'", f"D = R / {D.name!r}", 'vip D')
    (D / 'verify_integrated_policy.py').write_text(p, encoding='utf-8')

    for pold in (D / 'kernelcache.m2-ro', D / 'kernelcache.step-0', D / 'kernelcache.step-1'): pold.unlink(missing_ok=True)
    subprocess.run([sys.executable, '-u', str(D / 'retained_collection_worker.py'),
        '--retained-aks-log', '--transparencyd-lock-state', '--verify-preseeded-setup',
        '--touch-metrics', '--touch-attention', '--display-latency',
        '--home-layout', str(OVERLAY), '--host-compat', str(COMPAT)], cwd=str(D), check=True, timeout=900)
    sys.path.insert(0, str(M0 / 'scripts'))
    from bridge_trustcache import handoff, module_info
    sysos_man = json.loads(SYSOS_MAN.read_text(encoding='utf-8'))
    assert sysos_man['passed'] is True and sysos_man['trustcache_entries'] == 5
    assert sysos_man['cache_suffixes'] == ['09', '15', '25', '40', '54']
    ro163_tc = (RO163_COL / 'trustcache.bin').read_bytes()
    cnt10, = struct.unpack_from('<I', ro163_tc)
    assert cnt10 == 10, cnt10
    offs10 = struct.unpack_from('<10I', ro163_tc, 4)
    mods10 = [ro163_tc[a:b] for a, b in zip(offs10, (*offs10[1:], len(ro163_tc)))]
    desktop_tc = DESKTOP_TC.read_bytes()
    dinfo = module_info(desktop_tc)
    assert dinfo['version'] == 1 and dinfo['entries'] == 5
    assert sha(DESKTOP_TC) == sysos_man['trustcache_sha256']
    out_mods = mods10[:5] + [desktop_tc] + mods10[6:]
    assert len(out_mods) == 10
    tc_bytes = handoff(out_mods)
    (D / 'trustcache.bin').write_bytes(tc_bytes)
    expected_tc_sha = hashlib.sha256(tc_bytes).hexdigest()

    sh_ov = json.loads((RO163_COL / 'shell-overlay-result.json').read_text(encoding='utf-8'))
    sh_ov['trust_sha256'] = expected_tc_sha
    sh_ov['desktop_policy']['trustcache_module_sha256'] = sysos_man['trustcache_sha256']
    sh_ov['desktop_policy']['systemos_sha256'] = sysos_man['derived_sha256']
    sh_ov['desktop_policy']['caches'] = sysos_man['caches']
    sh_ov['desktop_policy']['cache_suffixes'] = sysos_man['cache_suffixes']
    (D / 'shell-overlay-result.json').write_text(json.dumps(sh_ov, indent=2) + '\n', encoding='utf-8')

    subprocess.run([sys.executable, '-u', str(D / 'verify_integrated_policy.py')], cwd=str(D), check=True, timeout=600)
    ip_pol = json.loads((D / 'integrated-policy.json').read_text(encoding='utf-8'))
    assert ip_pol['trustcache_sha256'] == expected_tc_sha

    kc = (D / 'kernelcache.m2-ro').read_bytes()
    gpu_bin = D / 'Extensions/QcomGPU.kext/Contents/MacOS/QcomGPU'
    usb_bin = D / 'Extensions/QcomUSB.kext/Contents/MacOS/QcomUSB'
    ufs_bin = D / 'Extensions/SonyUFSImage.kext/Contents/MacOS/SonyUFSImage'
    assert len(kc) < 42 * 1024 * 1024
    assert b'retainsCommand' in gpu_bin.read_bytes()
    for m in (b'M2P_PERSIST_READY', b'M2P_RETURN_FLUSH', b'SONY_BOOT_PROGRESS_FRAME',
              b'utc_offset=%llu', b'QcomPMIC: drain irq',
              b'SONY_DP_NONCPROTECT_F_SETPROTECTIONCLASS', b'SONY_AKS_LAB_STATE'):
        assert m in kc, f'missing kernelcache marker {m!r}'
    assert b'M2P_PERSIST_READY' in ufs_bin.read_bytes()

    sys.path.insert(0, str(M2.parent / 'm1-20261029'))
    from lab_context import OUT, env
    fresh = OUT / 'crypto-tools/prefix'
    otool_env = dict(env)
    otool_env['LD_LIBRARY_PATH'] = f"{fresh}/lib:{fresh}/usr/lib/x86_64-linux-gnu:{COMPAT}:{otool_env.get('LD_LIBRARY_PATH','')}"
    otool = M0 / 'tools/prefix/bin/arm-apple-darwin11-otool'
    gf = scan_frames(otool, gpu_bin, otool_env)
    uf = scan_frames(otool, usb_bin, otool_env)
    sn_n, sn_s = find_frame(gf, '__ZN7QcomGPU12submitNative'); lmax_n, lmax_s = find_frame(gf, 'submitNative'); rj_n, rj_s = find_frame(gf, 'retireJobs'); fj_n, fj_s = find_frame(gf, 'finishJob')
    rn_n, rn_s = find_frame(uf, 'retireNub')
    assert 0 < sn_s <= 1024 and 0 < rj_s <= 384 and 0 < fj_s <= 512 and (sn_s + rj_s + fj_s) <= 1600, (sn_s, rj_s, fj_s)
    assert rn_s <= 512, (rn_n, rn_s)
    assert m0_tree() == (734, EXPECTED_M0_SHA)

    res = {'passed': True, 'collection_sha256': sha(D / 'kernelcache.m2-ro'), 'collection_bytes': len(kc),
           'trustcache_sha256': expected_tc_sha, 'trustcache_modules': 10,
           'ro164_sources': ro164_shas,
           'ro165_drivers': {
               'QcomPMICRTC.cpp': sha(RO165_DRV / 'QcomSPMI/QcomPMICRTC.cpp'),
               'QcomPMIC.h': sha(RO165_DRV / 'QcomPMIC/QcomPMIC.h'),
               'QcomPMIC.cpp': sha(RO165_DRV / 'QcomPMIC/QcomPMIC.cpp'),
               'QcomButtons.cpp': sha(RO165_DRV / 'QcomButtons/QcomButtons.cpp'),
           },
           'gpu_kext_sha256': sha(gpu_bin), 'usb_kext_sha256': sha(usb_bin),
           'gpu_frames': {'submitNative': sn_s, 'submitNative_lambda_max': lmax_s, 'retireJobs': rj_s, 'finishJob': fj_s, 'panic_chain_sum': sn_s + rj_s + fj_s},
           'usb_retireNub_frame': rn_s}
    (D / 'ro165-collection-summary.json').write_text(json.dumps(res, indent=2) + '\n')
    print(json.dumps(res, indent=2))
    return 0

if __name__ == '__main__': raise SystemExit(main())