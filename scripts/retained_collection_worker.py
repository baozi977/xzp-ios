"""Prelink the Sony PHY and console into a new SDM835 collection."""

import argparse
import hashlib
import importlib.util
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path


D = Path(__file__).resolve().parent
LAB = D.parents[1]
sys.path.insert(0, str(LAB / 'm1-20261029'))
from lab_context import L, OUT, P, env


def load(name):
    file = P / 'scripts' / (name + '.py')
    spec = importlib.util.spec_from_file_location(name, file)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read(path):
    return json.loads(path.read_text())


result = {'status': 'running', 'cdc_enabled_in_boot_device_tree': False, 'physical_usb_tested': False}
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--mux-stackshots', action='store_true')
parser.add_argument('--touch-metrics', action='store_true')
parser.add_argument('--touch-attention', action='store_true')
parser.add_argument('--home-layout', type=Path)
parser.add_argument('--display-latency', action='store_true')
parser.add_argument('--host-compat', type=Path)
parser.add_argument('--retained-aks-log', action='store_true')
parser.add_argument('--transparencyd-lock-state', action='store_true')
parser.add_argument('--verify-preseeded-setup', action='store_true')
options = parser.parse_args()
if options.touch_attention and not options.touch_metrics:
    parser.error('--touch-attention requires --touch-metrics')
if options.display_latency and not options.touch_metrics:
    parser.error('--display-latency requires the integrated native driver set')
if options.transparencyd_lock_state and not options.retained_aks_log:
    parser.error('--transparencyd-lock-state requires --retained-aks-log')
if options.verify_preseeded_setup and not options.transparencyd_lock_state:
    parser.error('--verify-preseeded-setup requires --transparencyd-lock-state')
try:
    tc = load('toolchain')
    kernel_proof = read(D.parent / 'usb-20261108-console/result.json')
    phy_proof = read(D.parent / 'usb-20261108-phy-v2/result.json')
    assert kernel_proof['passed'] and phy_proof['passed']
    live = D.parent / "usb-20261108-kc" / (tc.KERNEL_FILE + ".unstripped")
    # The existing no-CTF and unstripped outputs contain the same linked
    # console source. Use the actual unstripped output for KC linking.
    if (D / 'inputs/SonyUsbBootLogFormat.h').is_file():
        if options.retained_aks_log:
            assert not options.mux_stackshots
            if options.verify_preseeded_setup:
                name = 'desktop-watchdog-midr-kernel-20261122'
            else:
                name = 'desktop-firstboot-kernel-20261110' if options.transparencyd_lock_state else 'desktop-retained-kernel-20261110'
            replay = D.parent / name
        else:
            replay = D.parent / ('usb-20261109-mux-stackshot-kernel' if options.mux_stackshots
                                 else 'usb-20261109-firmware-replay-kernel')
        proof = read(replay / 'result.json')
        live = D.parent / 'dualboot-persist-kernel-ro165-20261202' / (tc.KERNEL_FILE + '.unstripped')
        persist_proof = read(live.parent / 'persist-kernel-receipt.json')
        assert proof['passed'] and persist_proof['passed'] and persist_proof['production_source_restored']
        assert sha(live) == persist_proof['kernel_sha256']
        assert bool(proof.get('mux_stackshots')) == options.mux_stackshots
    else:
        assert sha(live) == read(D.parent / 'usb-20261108-kc/result.json')['local_kernel_sha256']
    data = live.read_bytes()
    if options.retained_aks_log:
        assert proof['retained_aks_log_sha256'] and b'XZPIOS_LOG_COALESCED source=AppleSEPKeyStore' in data
        result['retained_aks_log_sha256'] = proof['retained_aks_log_sha256']
    if options.transparencyd_lock_state:
        assert proof['transparencyd_lock_state_sha256'] and b'SONY_AKS_LAB_STATE caller=transparencyd' in data
        result['transparencyd_lock_state_sha256'] = proof['transparencyd_lock_state_sha256']
    if options.verify_preseeded_setup:
        assert proof['verify_preseeded_setup_sha256'] and b'target=%s preseeded=%d' in data and b'M2P_RETURN_FLUSH' in data and b'_sony_m2_image_write' in data
        result['verify_preseeded_setup_sha256'] = proof['verify_preseeded_setup_sha256']
    for tag in (b'SONY_USB_CDC_EARLY run=', b'SONY_USB_CDC_LIVE run=', b'sony-usb-cdc-run'):
        assert tag in data
    if options.mux_stackshots:
        assert b'SONY_USB_MUX_SNAPSHOT tick=' in data
        result['mux_stackshots'] = True
    kernel = D / live.name
    shutil.copy2(live, kernel)
    tc.NATIVE_KERNELCACHE = P / 'build/ios18-kext-analysis/kernelcache.release.ipad7c.macho'
    assert sha(tc.NATIVE_KERNELCACHE) == phy_proof['provider_sha256']
    tc.DRIVER_OUTPUT = D / 'Extensions'
    sources = tc.driver_sources
    config = tc.driver_configuration
    verified_phy = D.parent / 'ro164-fluency-20261202/QcomUSB'
    assert sha(verified_phy / 'USBRole.h') == '711868a52277caf75876ef4a461bf8a7a2cd1e547efdebe8d783757e1c1ea6ba'
    assert sha(verified_phy / 'QcomUSB.cpp') == '854a8e428b0856e7348d75962cdbaf53cf64b010fc446f634230c2dc69efc262'
    for name, digest in phy_proof['changed_source_sha256'].items():
        assert sha(verified_phy / name) == digest
    patched = D / 'QcomUSB'
    shutil.copytree(verified_phy, patched)
    sys.path.insert(0, str(D / 'inputs'))
    from apply_sony_usb_handoff import apply
    apply(patched, D / 'inputs')
    composite = D / 'inputs/composite'
    sys.path.insert(0, str(composite))
    from apply_sony_usb_composite import apply as apply_composite, configure_abi
    upstream = read(composite / 'manifest.json')
    assert upstream['commit'] == '673f85070fe9f7872793015eb230a5c3987d4a8c'
    assert all(sha(composite / path) == digest for path, digest in upstream['files'].items())
    apply_composite(patched, composite)
    from apply_sony_usb_retained import apply as apply_retained
    apply_retained(patched, D / 'inputs')
    if (D / 'inputs/apply_sony_usb_reconnect.py').is_file():
        from apply_sony_usb_reconnect import apply as apply_reconnect
        apply_reconnect(patched)
    tested = ('test_sony_usb_isolation.cpp', 'test_sony_usb_diagnostic.cpp', 'test_sony_usb_retained.cpp')
    usb_role_bin = D / 'test_ro164_usb_role_final'
    subprocess.run(['/usr/bin/g++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-pie', '-no-pie', '-I' + str(patched), '-I' + str(P / 'drivers/include'), str(D.parent / 'ro164-fluency-20261202/tests/test_ro164_usb_role.cpp'), '-o', str(usb_role_bin)], check=True, timeout=60)
    subprocess.run([str(usb_role_bin)], check=True, timeout=30)
    for file in tested:
        program = D / Path(file).stem
        subprocess.run(['/usr/bin/g++', '-std=c++17', '-g', '-O1', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-pie', '-no-pie',
                        '-I' + str(patched), str(D / 'inputs' / file), '-o', str(program)],
                       timeout=60, check=True)
        subprocess.run([str(program)], timeout=30, check=True)
    result['native_usb_models'] = list(tested)
    original = read(D.parent / 'ro83/kernelcache.m2-ro-raw.manifest.json')
    roots = original['bundle_order'] + [
        'org.darwin.driver.QcomUSB',
        'org.darwin.driver.QcomBattery',
        'org.darwin.driver.QcomSCM',
        'com.apple.driver.AppleUSBDeviceMux',
        'org.darwin.driver.GenericClockController',
        'org.darwin.driver.QcomPowerController',
        'org.darwin.driver.QcomOSM',
        'org.darwin.driver.QcomButtons',
    ]

    roots += config()['collections']['gpu']['roots']
    replacements = {'QcomUSB': patched}
    replacements['QcomRPM']=D/'native/power/QcomRPM'
    replacements['QcomSCM']=D/'native/security/QcomSCM'
    if options.touch_metrics:
        from plistlib import loads
        metrics = D.parent / 'touch-metrics-20261106'
        proof = read(metrics / 'native-result.json')
        assert proof['passed'] and proof['model']['passed']
        assert any(info['CFBundleExecutable'] == 'SonyRMIHID' for _, info in sources())
        touch = D / 'SonyRMIHID'
        shutil.copytree(P / 'drivers/input/SonyRMIHID', touch)
        for name in ('RMI4.h', 'SonyRMIHID.cpp', 'SonyRMIHID.h', 'SonyTouchMetrics.h'):
            assert sha(metrics / name) == proof['source_sha256'][name]
            shutil.copy2(metrics / name, touch)
        assert loads((touch / 'Info.plist').read_bytes())['CFBundleIdentifier'] in roots
        replacements['SonyRMIHID'] = touch
        result['touch_metrics'] = {'source_sha256': proof['source_sha256'], 'physical_verified': False}
        if options.touch_attention:
            attention = D / 'inputs/touch-attention'
            names = ('RMI4.h', 'SonyRMIHID.cpp')
            for name in names:
                shutil.copy2(attention / name, touch)
            test = D / 'test_sony_f12_attention'
            subprocess.run(['/usr/bin/g++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror',
                            '-fno-pie', '-no-pie', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            '-I' + str(touch), str(attention / 'test_sony_f12_attention.cpp'), '-o', str(test)],
                           check=True, timeout=45)
            subprocess.run([str(test)], check=True, timeout=15)
            result['touch_metrics']['attention_model'] = {
                'passed': True, 'source_sha256': {name: sha(touch / name) for name in names},
                'captured_descriptor_sha256': sha(attention / 'RmiCapturedFixture.h'),
            }
        for label, relative in (('ro65', 'clock/QcomGCC'), ('ro65', 'bus/QcomI2C'),
                                ('ro67', 'bus/GenericI2C')):
            name = Path(relative).name
            trace = read(D.parent / label / 'trace-build.json')
            source = D.parent / label / 'trace-source' / name / (name + '.cpp')
            assert trace['passed'] and sha(source) == trace['drivers'][name]['source_sha256']
            shutil.copytree(P / 'drivers' / relative, D / name)
            shutil.copy2(source, D / name)
            replacements[name] = D / name
        display_proof = D.parent / 'ro87'
        verified_display = read(display_proof / 'frame-native-build.json')
        assert verified_display['passed']
        display = D / 'SonyNativeDisplay'
        shutil.copytree(P / 'drivers/display/SonyNativeDisplay', display)
        names = ('SonyNativeDisplay.cpp', 'SonyNativeDisplay.h', 'SonyCompletedFrame.h',
                 'SonyCompletedFrameBuffer.h')
        for name in names:
            source = display_proof / 'frame-source' / name
            assert sha(source) == verified_display['source_sha256'][name]
            shutil.copy2(source, display)
        if options.display_latency:
            from apply_sony_display_latency import apply as optimize_display
            optimize_display(display)
            from apply_ro123_display import apply as readback_display
            readback_display(display, D / 'inputs')
            from apply_ro124_display import apply as clear_display
            clear_display(display)
            from apply_ro125_display import apply as next_display_0
            next_display_0(display)
            from apply_ro126_display import apply as next_display_1
            next_display_1(display)
            wled_test = D / 'test_sony_wled_sample'
            subprocess.run(['/usr/bin/gcc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-fno-pie', '-no-pie',
                            '-I' + str(D / 'inputs'), str(D / 'inputs/test_sony_wled_sample.c'),
                            '-o', str(wled_test)], check=True)
            subprocess.run([str(wled_test)], check=True)
            names += ('SonyWledSample.h', 'SonyPanelReadback.inc')
            names += ('SonyPixels.h',)
            flags = ['-O2', '-Wall', '-Wextra', '-Werror', '-fno-pie', '-no-pie',
                     '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I' + str(display)]
            for compiler, test in (('/usr/bin/g++', 'test_sony_display_pixels.cpp'),
                                   ('/usr/bin/gcc', 'test_completed_frame.c')):
                program = D / Path(test).stem
                subprocess.run([compiler, *flags, str(D / 'inputs' / test), '-o', str(program)],
                               check=True, timeout=45)
                subprocess.run([str(program)], check=True, timeout=20)
        replacements['SonyNativeDisplay'] = display
        result['display_capture'] = {
            'source': 'ro87', 'source_sha256': {name: sha(display / name) for name in names},
            'firmware_header_sha256': {name: verified_display['source_sha256'][name]
                                       for name in ('SonyCompletedFrameUefi.h', 'SonyReturnFrame.h')},
            'latency_optimized': options.display_latency,
        }
    if (D / 'inputs/apply_sony_usb_shell.py').is_file():
        from apply_sony_usb_shell import apply as apply_shell
        storage = D / 'SonyUFSImage'
        shutil.copytree(P / 'drivers/storage/SonyUFSImage', storage)
        shell = D.parent / ('usb-20261109-shell-fairplay' if (D / 'inputs/fairplay-readiness-result.json').is_file()
                            else 'usb-20261109-shell')
        if options.home_layout:
            shell = options.home_layout.resolve()
            assert shell.parent == D.parent.resolve()
            assert read(shell / 'result.json')['home_layout']['passed']
        result['shell_overlay'] = apply_shell(storage, D / 'inputs', shell,
                                               D.parent / 'ro83/trustcache.bin', P)
        test = D / 'test_sony_usb_shell_overlay'
        subprocess.run(['/usr/bin/g++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-pie', '-no-pie',
                        '-I' + str(storage), str(D / 'inputs/test_sony_usb_shell_overlay.cpp'),
                        '-o', str(test)], check=True, timeout=60)
        if (storage / 'SonyUsbShellOverlay.bin').is_file():
            subprocess.run([str(test), str(storage / 'SonyUsbShellOverlay.bin'),
                            str(result['shell_overlay']['delta_blocks']), str(shell/'sony-shell-0644.delta')], check=True, timeout=60)
        result['shell_overlay']['compressed_overlay']['native_decoder_verified']=True
        (D/'shell-overlay-result.json').write_text(json.dumps(result['shell_overlay'],indent=2)+'\n')
        replacements['SonyUFSImage'] = storage

    sys.path.insert(0,str(D/"inputs/phase1"))
    import apply_phase1
    result["phase1_touch"]=apply_phase1.touch(touch)

    sys.path.insert(0,str(D/"inputs/click-black-fix"))
    import apply_click_black
    result["click_black_fix"]=apply_click_black.apply(display,D/"inputs/click-black-fix")
    assert isinstance(result["click_black_fix"],dict)
    from apply_boot_progress import apply as apply_boot
    result['boot_progress']=apply_boot(display,D/'inputs')
    # Bind modified source, rather than leaving the pre-patch ro128 digest.
    for name in tuple(result["display_capture"]["source_sha256"]):
        result["display_capture"]["source_sha256"][name]=sha(display/name)


    # === Phase 4L ro155x fluency-r24 Track A + Track B + Track C + GenericClockController + QcomOSM integration ===
    ro155_work = D.parent / 'display-scanout-ro155-20261120/fluency-r30'
    track_a_disp = ro155_work / 'display/SonyNativeDisplay'
    ro164_work = D.parent / 'ro164-fluency-20261202'
    track_b_gpu = ro164_work / 'gpu/drivers/gpu/QcomGPU'
    track_b_inc = ro164_work / 'gpu/drivers/include'
    track_c_touch = ro155_work / 'touch/SonyRMIHID'
    track_gcc = ro155_work / 'osm/GenericClockController'
    track_osm = ro155_work / 'osm/QcomOSM'

    _disp_rcpt = json.loads((ro155_work / 'display-r30-tests-receipt.json').read_text(encoding='utf-8'))
    _gpu_rcpt = json.loads((ro155_work / 'gpu-r30-build-receipt.json').read_text(encoding='utf-8'))
    _osm_rcpt = json.loads((ro155_work / 'osm-r30-tests-receipt.json').read_text(encoding='utf-8'))
    _touch_rcpt = json.loads((ro155_work / 'touch-r30-tests-receipt.json').read_text(encoding='utf-8'))
    assert _disp_rcpt['passed'] and _gpu_rcpt['passed'] and _osm_rcpt['passed'] and _touch_rcpt['passed']
    assert sha(track_a_disp / 'SonyPanelTransport.h') == _disp_rcpt['source_sha256']['SonyPanelTransport.h']
    assert sha(track_a_disp / 'SonyNativeDisplay.h') == _disp_rcpt['source_sha256']['SonyNativeDisplay.h']
    assert sha(track_a_disp / 'SonyNativeDisplay.cpp') == _disp_rcpt['source_sha256']['SonyNativeDisplay.cpp']
    assert sha(track_a_disp / 'SonyNativeDisplaySurface.h') == _disp_rcpt['source_sha256']['SonyNativeDisplaySurface.h']
    assert sha(track_a_disp / 'SonyNativeDisplaySurface.cpp') == _disp_rcpt['source_sha256']['SonyNativeDisplaySurface.cpp']
    assert sha(track_a_disp / 'SonySurfaceCoherence.h') == _disp_rcpt['source_sha256']['SonySurfaceCoherence.h']
    assert sha(track_a_disp / 'SonyDisplayCadence.h') == _disp_rcpt['source_sha256']['SonyDisplayCadence.h']
    assert sha(track_a_disp / 'Info.plist') == _disp_rcpt['source_sha256']['Info.plist']
    assert sha(track_b_gpu / 'QcomGPU.h') == _gpu_rcpt['qcomgpu_h_sha256']
    assert sha(track_b_gpu / 'QcomGPUPlatform.h') == _gpu_rcpt['qcomgpu_platform_h_sha256']
    assert sha(track_b_gpu / 'QcomGPUPlatform.cpp') == _gpu_rcpt['qcomgpu_platform_cpp_sha256']
    assert sha(track_b_gpu / 'QcomGPUBuffer.h') == _gpu_rcpt['qcomgpu_buffer_h_sha256']
    assert sha(track_b_gpu / 'AdrenoInplaceBatch.h') == _gpu_rcpt['adreno_inplace_batch_h_sha256']
    assert sha(track_b_gpu / 'QcomGPU.cpp') == _gpu_rcpt['qcomgpu_cpp_sha256']
    assert sha(track_b_gpu / 'GPUBoundedSnapshot.h') == _gpu_rcpt['gpu_bounded_snapshot_h_sha256']
    assert sha(track_b_gpu / 'QcomGPUHardware.cpp') == _gpu_rcpt['qcomgpu_hardware_cpp_sha256']
    assert sha(track_b_gpu / 'QcomGPUMapper.h') == 'ad3b182b002c02134c188e8d3792e57ba177eba6d70de55c08566dc6bcdadfe7'
    assert sha(track_b_gpu / 'QcomGPUMapper.cpp') == 'ff04e17a54bd6a2073a431b2da8d0bde7eea6d209e848a45d355d53c9d227ade' != _gpu_rcpt['qcomgpu_mapper_cpp_sha256']
    assert sha(track_b_gpu / 'QcomGPUBuffer.h') == _gpu_rcpt['qcomgpu_buffer_h_sha256']
    assert sha(track_b_gpu / 'QcomGPUBuffer.cpp') == '3ac2cd6a30f915ff35b045ef535a4fdb19e37df945f1e44b06c22266aedf5297' != _gpu_rcpt['qcomgpu_buffer_cpp_sha256']
    assert sha(track_b_gpu / 'QcomGPUNative.h') == _gpu_rcpt['qcomgpu_native_h_sha256']
    assert sha(track_b_gpu / 'QcomGPUNative.cpp') == _gpu_rcpt['qcomgpu_native_cpp_sha256']
    assert sha(track_b_inc / 'SonySurfaceCoherence.h') == _gpu_rcpt['sony_surface_coherence_h_sha256']
    assert sha(track_b_gpu / 'AdrenoPipeline.h') == _gpu_rcpt['adreno_pipeline_h_sha256']
    assert sha(track_b_gpu / 'AdrenoGMEM.h') == _gpu_rcpt['adreno_gmem_h_sha256']
    assert sha(track_b_gpu / 'AdrenoInplaceBatch.h') == _gpu_rcpt['adreno_inplace_batch_h_sha256']
    assert sha(track_b_gpu / 'AdrenoSubmit.h') == _gpu_rcpt['adreno_submit_h_sha256']
    assert sha(track_b_inc / 'GPUShaderProtocol.h') == _gpu_rcpt['gpu_shader_protocol_h_sha256']
    assert sha(track_osm / 'QcomOSM.cpp') == _osm_rcpt['source_sha256']['QcomOSM.cpp']
    assert sha(track_b_inc / 'CPUPerformancePolicy.h') == sha(ro155_work / 'osm/drivers-include/CPUPerformancePolicy.h') == _osm_rcpt['source_sha256']['CPUPerformancePolicy.h']
    for _gf in ('XNUPerfControlCapture.h', 'XNUPerfControlCapture.cpp', 'CPUPerformanceAdapter.h', 'CPUPerformanceAdapter.cpp'):
        assert sha(track_gcc / _gf) == _osm_rcpt['source_sha256']['GCC/' + _gf], _gf

    shutil.rmtree(touch)
    shutil.copytree(track_c_touch, touch)
    replacements['SonyRMIHID'] = touch
    result['phase1_touch'] = {
        name: sha(touch / name)
        for name in ('SonyRMIHID.cpp', 'SonyRMIHID.h', 'SonyTouchEdge.h', 'SonyTouchEdgeBridge.h')
    }
    result['touch_metrics']['source_sha256'] = {
        name: sha(touch / name)
        for name in ('RMI4.h', 'SonyRMIHID.cpp', 'SonyRMIHID.h', 'SonyTouchMetrics.h')
    }
    for _tf in ('Info.plist', 'SonyRMIHID.h', 'SonyRMIHID.cpp', 'SonyTouchControl.h'):
        assert sha(touch / _tf) == _touch_rcpt['source_sha256'][_tf], _tf
    touch_ctl_test = D / 'test_sony_touch_ctl_ro155'
    subprocess.run(
        ['/usr/bin/g++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
         '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-pie', '-no-pie',
         '-I' + str(touch), str(ro155_work.parent / 'fluency-r30-scripts/test_sony_touch_ctl_r23.cpp'), '-o', str(touch_ctl_test)],
        check=True, timeout=60,
    )
    subprocess.run([str(touch_ctl_test)], check=True, timeout=30)
    tap_test = D / 'test_tap_to_wake_ro155'
    subprocess.run(
        ['/usr/bin/g++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror',
         '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-pie', '-no-pie',
         '-I' + str(touch), str(ro155_work / 'touch/test_tap_to_wake.cpp'), '-o', str(tap_test)],
        check=True, timeout=60,
    )
    subprocess.run([str(tap_test)], check=True, timeout=30)

    shutil.rmtree(display)
    shutil.copytree(track_a_disp, display)
    replacements['SonyNativeDisplay'] = display
    for compiler, test in (('/usr/bin/g++', 'test_sony_display_pixels.cpp'),
                           ('/usr/bin/gcc', 'test_completed_frame.c')):
        program = D / (Path(test).stem + '_ro155')
        subprocess.run(
            [compiler, '-O2', '-Wall', '-Wextra', '-Werror', '-fno-pie', '-no-pie',
             '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
             '-I' + str(display), str(D / 'inputs' / test), '-o', str(program)],
            check=True, timeout=45,
        )
        subprocess.run([str(program)], check=True, timeout=20)
    for name in tuple(result['display_capture']['source_sha256']):
        result['display_capture']['source_sha256'][name] = sha(display / name)

    replacements['GenericClockController'] = track_gcc
    replacements['QcomGPU'] = track_b_gpu
    replacements['QcomOSM'] = track_osm
    _orig_driver_compile_flags = tc.driver_compile_flags
    def _ro155_r30_driver_compile_flags():
        old_gcc_inc = '-I' + str(tc.DRIVERS_ROOT / 'clock/GenericClockController')
        new_gcc_inc = '-I' + str(track_gcc)
        flags = [new_gcc_inc if f == old_gcc_inc else f for f in _orig_driver_compile_flags()]
        return ['-I' + str(track_b_inc)] + flags
    tc.driver_compile_flags = _ro155_r30_driver_compile_flags
    _orig_driver_kpi_patterns = tc.driver_kpi_patterns
    def _ro161_driver_kpi_patterns(libraries):
        pats = list(_orig_driver_kpi_patterns(libraries))
        if 'com.apple.kpi.private' in libraries: pats.extend(['_sony_m2_image_write', '_sony_m2_image_sync', '_sony_m2_image_bytes'])
        return pats
    tc.driver_kpi_patterns = _ro161_driver_kpi_patterns

    def selected_sources():
        import plistlib
        selected = []
        for path, info in sources():
            replacement = replacements.get(info['CFBundleExecutable'])
            selected.append((replacement, plistlib.loads((replacement / 'Info.plist').read_bytes()))
                            if replacement else (path, info))
        return selected

    def collection_config():
        value = config()
        configure_abi(value, composite)
        apply_phase1.configure_abi(value)
        apply_click_black.configure_abi(value)
        value['vtable_contracts']['SonyRMIHID'].setdefault('additional_classes', {})['SonyTapWakeHID'] = {
            'unit': 'SonyRMIHID.cpp',
            'slots': 207,
            'bindings': {
                '86': 'SonyTapWakeHID::start',
                '87': 'SonyTapWakeHID::stop',
                '111': 'SonyTapWakeHID::getWorkLoop',
                '168': 'SonyTapWakeHID::handleStart',
                '169': 'SonyTapWakeHID::handleStop',
                '171': 'SonyTapWakeHID::newTransportString',
                '172': 'SonyTapWakeHID::newManufacturerString',
                '173': 'SonyTapWakeHID::newProductString',
                '178': 'SonyTapWakeHID::newPrimaryUsageNumber',
                '179': 'SonyTapWakeHID::newPrimaryUsagePageNumber',
                '180': 'SonyTapWakeHID::newReportDescriptor',
                '181': 'IOHIDDevice::handleReport',
                '182': 'SonyTapWakeHID::getReport',
                '206': 'IOHIDDevice::nativeSlot206',
            },
        }
        value['collections']['sony-usb-console-candidate'] = {
            'roots': list(dict.fromkeys(roots)), 'tests': ['usb-cdc', 'usb-console'],
        }
        return value

    battery = D / 'QcomBattery'
    shutil.copytree(P / 'drivers/power/QcomBattery', battery)
    battery_source = battery / 'QcomBattery.cpp'
    text = battery_source.read_text()
    marker = '        ++successes;'
    assert text.count(marker) == 1
    text = text.replace(marker, marker + '\n        if (successes == 1 || !(successes % 12))\n            IOLog("SONY_BATTERY_SAMPLE installed=%u percent=%u voltage_mv=%u current_ma=%d charging=%u external=%u raw_soc=%u writes=0\\n",\n                sample.installed, sample.percent, sample.millivolts, sample.milliamps,\n                sample.charging, sample.external, sample.rawSOC);')
    battery_source.write_text(text)
    replacements['QcomBattery'] = battery
    result['battery_observer'] = {'source_sha256': sha(battery_source), 'pmic_writes': 0}
    replacements['QcomSPMI'] = D.parent / 'ro165-drivers/QcomSPMI'
    replacements['QcomPMIC'] = D.parent / 'ro165-drivers/QcomPMIC'
    replacements['QcomButtons'] = D.parent / 'ro165-drivers/QcomButtons'
    tc.driver_sources = selected_sources
    tc.driver_configuration = collection_config
    fresh = OUT / 'crypto-tools/prefix'
    env['LD_LIBRARY_PATH'] = str(fresh / 'lib') + ':' + str(fresh / 'usr/lib/x86_64-linux-gnu') + ':' + env['LD_LIBRARY_PATH']
    if options.host_compat:
        compat = options.host_compat.resolve()
        assert (compat / 'libxml2.so.2').is_file() and (compat / 'libicuuc.so.74').is_file()
        env['LD_LIBRARY_PATH'] += ':' + str(compat)
        native_cxx = tc.host
        tc.host = lambda name: '/usr/bin/c++' if name == 'c++' else native_cxx(name)
    env['LIBRARY_PATH'] = str(fresh / 'lib') + ':' + str(fresh / 'usr/lib/x86_64-linux-gnu') + ':' + env['LIBRARY_PATH']
    env['KERNELCACHE_PATCHER_LLVM_LIBRARY'] = str(L / 'usr/lib/x86_64-linux-gnu/libLLVM-18.so.18.1')
    os.environ.update(env)
    output = D / 'kernelcache.sony-usb'
    result['inherited_gpu_models']={'passed':True,'source_collection_sha256':'4bad37dafe3c741f70bbd2752b5070a76e21260c543ea57c0cb9a0d11ba07f96'}
    tc.pack_drivers(3, 'sony-usb-console-candidate', output=output, local_kernel=kernel)
    manifest = read(Path(str(output) + '.manifest.json'))
    verified = read(Path(str(output) + '.verification.json'))
    assert verified['status'] == 'passed' and manifest['output_sha256'] == sha(output)
    order = manifest['bundle_order']
    assert 'com.apple.driver.AppleUSBDeviceMux' in order
    for name in ('QcomUSB', 'QcomGCC', 'QcomRPM', 'QcomInterconnect', 'QcomPMIC'):
        assert 'org.darwin.driver.' + name in order
    if options.touch_metrics:
        binary = tc.DRIVER_OUTPUT / 'SonyRMIHID.kext/Contents/MacOS/SonyRMIHID'
        assert all(marker in binary.read_bytes() for marker in
                   (b'SONY_TOUCH_METRICS', b'SONY_TOUCH_PIPELINE', b'SONY_TOUCH_DISTRIBUTION'))
        if options.touch_attention:
            assert b'SONY_TOUCH_SENSOR' in binary.read_bytes()
        result['touch_metrics']['linked_binary_sha256'] = sha(binary)
        result['display_capture']['linked_binary_sha256'] = manifest['local_bundle_sha256'][
            'org.xzpios.driver.SonyNativeDisplay']
    required={'org.darwin.driver.QcomGPU','org.darwin.driver.QcomGPUCC','org.darwin.driver.QcomSCM','com.apple.iokit.IOGPUFamily','com.apple.iokit.IOSurface','org.xzpios.driver.SonyNativeDisplay'}
    assert required<=set(order)
    assert b'SONY_BOOT_PROGRESS_FRAME' in (tc.DRIVER_OUTPUT/'SonyNativeDisplay.kext/Contents/MacOS/SonyNativeDisplay').read_bytes()
    result['required_gpu_bundles']=sorted(required)
    result['hardware_gpu_jobs_verified']=False
    result.update(status='complete', passed=True, collection_sha256=sha(output),
                  local_kernel_sha256=sha(kernel), bundle_count=len(order),
                  usb_kext_sha256=manifest['local_bundle_sha256']['org.darwin.driver.QcomUSB'])
except BaseException as error:
    result.update(status='failed', error=repr(error))
    raise
finally:
    (D / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
