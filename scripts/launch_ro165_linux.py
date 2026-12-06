#!/usr/bin/env python3
"""Single-dispatch live + return runner for Phase 2B ro165 on <DEVICE_SERIAL>."""
from __future__ import annotations

import datetime as dt
import json
from pathlib import Path
import re
import sys
import time

M2 = Path('/opt/xzpios-lab/ios18/m2-20261031')
PKG_ART = Path('/opt/xzpios/local-package-20261031/artifacts')
W = M2 / 'dualboot-24g-ro165-20261202'
ART = PKG_ART / 'm2-b4-ro165'
AUX_TOOLS = M2 / 'ro165-dualboot/inputs/tools'

sys.path.insert(0, str(M2 / 'multicore-tools-20261201'))
import launch_dualboot_linux as base

base.AUX_TOOLS = AUX_TOOLS


def summarize_kernel_log(ktxt: str) -> dict:
    lines = ktxt.splitlines()
    btn_re = re.compile(r'QcomButtons|input-report|Volume|volume')
    btn_lines = [ln for ln in lines if btn_re.search(ln)]
    gpu_lines = [ln for ln in lines if 'QcomGPU' in ln]
    gpu_err = [ln for ln in gpu_lines if any(k in ln.lower() for k in ('quarantined', 'error', 'fail', 'timeout', 'fault'))]
    gpu_fps = [ln for ln in lines if 'fps' in ln.lower() or 'GPU_MD' in ln or 'GPU_PERF' in ln]
    return {
        'dma_quarantine_hits': ktxt.count('DMA unmap did not retire'),
        'usb_terminate_sync_hits': ktxt.count('terminate(kIOServiceSynchronous)'),
        'usb_thread_timed_out_hits': ktxt.count('THREAD_TIMED_OUT'),
        'amfi_launch_constraint_hits': ktxt.count('Launch Constraint Violation'),
        'qcom_buttons_count': len(btn_lines),
        'qcom_buttons_lines_head': btn_lines[:50],
        'qcom_buttons_lines_tail': btn_lines[-50:] if len(btn_lines) > 50 else [],
        'qcom_gpu_line_count': len(gpu_lines),
        'qcom_gpu_error_lines': gpu_err[:50],
        'gpu_perf_sample_lines': gpu_fps[:50],
    }


def main() -> int:
    readiness = json.loads((ART / 'ro165-dualboot-readiness.json').read_text(encoding='utf-8'))
    ext_doc = json.loads((W / 'dual-24g-ro165-extents.json').read_text(encoding='utf-8'))
    prov = json.loads((W / 'phone-storage-provision-ro165.json').read_text(encoding='utf-8'))
    assert readiness.get('passed') is True and ext_doc.get('passed') is True
    assert prov.get('passed') is True
    assert readiness['sony_files_h_sha256'] == prov['sony_files_h_sha256']

    run_id = readiness['run_id']
    cap_dir = M2 / 'captures' / f'ro165-{run_id}'
    dispatched_flag = cap_dir / 'launch-dispatched.json'
    assert not dispatched_flag.exists(), f'Refusing duplicate fastboot boot: {dispatched_flag}'
    assert not (cap_dir / 'ro165-final-report.json').exists(), cap_dir
    cap_dir.mkdir(parents=True, exist_ok=True)
    (cap_dir / 'cdc').mkdir(exist_ok=True)

    panel = base.check_android_panel_ready()
    before = base.check_android_baseline(ext_doc, hash_container=True)
    assert before['container_sha256'] == prov['image_sha256'] == ext_doc['sha256']

    base.run_cmd(['/usr/bin/adb', '-s', base.SERIAL, 'reboot', 'bootloader'], timeout=30)
    fb_deadline = time.monotonic() + 60.0
    while time.monotonic() < fb_deadline:
        devs = base.run_cmd(['/usr/bin/fastboot', 'devices'], timeout=10, check=False).stdout.decode(errors='replace')
        if any(line.split()[0] == base.SERIAL for line in devs.splitlines() if line.split()):
            break
        time.sleep(1.0)
    else:
        raise TimeoutError('Phone did not enter fastboot mode')

    prod = base.run_cmd(['/usr/bin/fastboot', '-s', base.SERIAL, 'getvar', 'product'], timeout=15)
    assert 'G8141' in (prod.stdout + prod.stderr).decode(errors='replace')

    dispatched_flag.write_text(
        json.dumps(
            {
                'run_id': run_id,
                'boot_sha256': readiness['boot_sha256'],
                'timestamp_utc': dt.datetime.now(dt.timezone.utc).isoformat(),
            },
            indent=2,
        ) + '\n',
        encoding='utf-8',
    )

    cdc = base.LinuxCdcConsole(cap_dir / 'cdc/cdc.bin')
    launch_t0 = time.monotonic()
    print(f'Dispatching ONE temporary fastboot boot ({ART / "boot.img"})...', flush=True)
    fb_boot = base.run_cmd(['/usr/bin/fastboot', '-s', base.SERIAL, 'boot', str(ART / 'boot.img')], timeout=60)
    print((fb_boot.stdout + fb_boot.stderr).decode(errors='replace').strip(), flush=True)

    audits: dict = {}
    prereturn: dict = {'captured': False}
    try:
        timing = cdc.wait_pong2(run_id, launch_t0, deadline_s=240.0)
        poll_cmd = (
            'cd /private/var; a=(containers/Bundle/Application/*/*.app); n=0; [ -e "$a" ] && n=${#a[@]}; '
            'm=0; [ -f mobile/Library/Preferences/com.apple.migration.plist ] && m=1; echo POLL apps=$n mig=$m'
        )
        idx, last_apps, last_mig, stable, first_poll, settle = 0, -1, 0, 0, None, {}
        while True:
            elapsed = time.monotonic() - launch_t0
            if elapsed >= base.BOOT1_HARD_CAP_S:
                settle = {'apps': max(0, last_apps), 'mig': last_mig, 'elapsed': round(elapsed, 1), 'capped': True}
                break
            idx += 1
            try:
                rc, body = cdc.run_control(f'poll-{idx}', poll_cmd, timeout_s=30.0)
            except TimeoutError as exc:
                print(f'[{elapsed:5.1f}s] poll timeout: {exc}', flush=True)
                time.sleep(base.POLL_INTERVAL_S)
                continue
            elapsed = time.monotonic() - launch_t0
            m = re.search(r'POLL apps=(\d+) mig=(\d+)', body)
            if m:
                apps, mig = map(int, m.groups())
                if first_poll is None:
                    first_poll = {'elapsed': round(elapsed, 1), 'apps': apps, 'mig': mig}
                print(f'[{elapsed:5.1f}s] rc={rc} apps={apps} mig={mig}', flush=True)
                stable = stable + 1 if apps == last_apps else 0
                last_apps, last_mig = apps, mig
                if mig == 1 and stable >= 2 and (apps >= 30 or elapsed >= 360.0):
                    settle = {'apps': apps, 'mig': mig, 'elapsed': round(elapsed, 1), 'stable_ticks': stable}
                    break
            time.sleep(base.POLL_INTERVAL_S)

        tag = 'ro165'
        rc_w, out_w = cdc.run_control(f'{tag}-wallpaperctl', '/usr/local/bin/wallpaperctl --mobile', timeout_s=75.0)
        wpctl_summary = None
        for ln in out_w.splitlines():
            if ln.startswith('WALLPAPER_NATIVE_SUMMARY '):
                wpctl_summary = json.loads(ln[len('WALLPAPER_NATIVE_SUMMARY '):])
        audits['wallpaperctl'] = {'rc': rc_w, 'summary': wpctl_summary, 'output': out_w[-2000:]}

        apps_cmd = 'a=(/private/var/containers/Bundle/Application/*/*.app); [ -e "$a" ] && printf "%s\\n" "${a[@]}" || true'
        rc_a, out_a = cdc.run_control(f'{tag}-fs-apps', apps_cmd, timeout_s=45.0)
        app_paths = [ln.strip() for ln in out_a.splitlines() if ln.strip().endswith('.app')]
        audits['fs_apps'] = {'rc': rc_a, 'count': len(app_paths), 'paths': app_paths}

        rc_s, out_s = cdc.run_control(
            f'{tag}-fs-state',
            's=(/private/var/staged_system_apps/*); sn=0; [ -e "$s" ] && sn=${#s[@]}; '
            'm=0; [ -f /private/var/mobile/Library/Preferences/com.apple.migration.plist ] && m=1; '
            'ic=0; [ -f /private/var/mobile/Library/SpringBoard/IconState.plist ] && ic=1; '
            'pf=0; [ -f /private/var/.xzpios-m2-persist-proof ] && pf=1; '
            'echo FS_STATE staged=$sn mig_plist=$m icon_state=$ic persist_proof=$pf',
            timeout_s=45.0,
        )
        audits['fs_state'] = {'rc': rc_s, 'output': out_s}

        rc_d, out_d = cdc.run_control(f'{tag}-desktop-audit', '/usr/local/bin/sony-ui-control desktop-audit', timeout_s=90.0)
        sample_rows = []
        for ln in out_d.splitlines():
            if ln.strip().startswith('SONY_DESKTOP_APPLICATIONS '):
                sample_rows = json.loads(ln.strip()[len('SONY_DESKTOP_APPLICATIONS '):])
        audits['desktop_audit'] = {'rc': rc_d, 'output': out_d[-4000:]}
        audits['desktop_audit_sample'] = [
            {k: r.get(k) for k in ('name', 'bundleID', 'proxyPresent', 'isInstalled', 'isPlaceholder', 'bundleURL')}
            for r in sample_rows
        ]

        rc_wa, out_wa = cdc.run_control(f'{tag}-wallpaper-audit', '/usr/local/bin/sony-ui-control wallpaper-audit', timeout_s=45.0)
        wp_parsed = {}
        for ln in out_wa.splitlines():
            if ln.strip().startswith('SONY_DESKTOP_DEFAULT_WALLPAPER '):
                wp_parsed = json.loads(ln.strip()[len('SONY_DESKTOP_DEFAULT_WALLPAPER '):])
        audits['wallpaper_audit'] = {'rc': rc_wa, 'output': out_wa[-3000:]}
        audits['wallpaper_audit_parsed'] = wp_parsed

        rc_sym, out_sym = cdc.run_control(
            f'{tag}-symlinks',
            'ls -la /System/Library/PrivateFrameworks/TextInputUI.framework/KBLayouts_iPhone.dat '
            '/System/Library/PrivateFrameworks/TextInputUI.framework/KBLayouts_iPad.dat '
            '/System/Library/PreferenceBundles/AccountSettings/AppleAccountSettings.bundle/chevron-down.png '
            '/System/Library/PreferenceBundles/AccountSettings/AppleAccountSettings.bundle/chevron-up.png',
            timeout_s=30.0,
        )
        audits['symlinks'] = {'rc': rc_sym, 'output': out_sym}

        rc_btn, out_btn = cdc.run_control(f'{tag}-buttons', 'ioreg -rc QcomButtons', timeout_s=30.0)
        audits['qcom_buttons_ioreg'] = {'rc': rc_btn, 'output': out_btn[-4000:]}

        rc_mtl, out_mtl = cdc.run_control(
            f'{tag}-metalctl',
            'for b in /usr/local/bin/metalctl /usr/bin/metalctl; do [ -x "$b" ] && "$b" info && break; done',
            timeout_s=45.0,
        )
        audits['metalctl_info'] = {'rc': rc_mtl, 'output': out_mtl[-4000:]}

        rc_cr, out_cr = cdc.run_control(
            f'{tag}-crashreporter',
            'ls -lt /private/var/mobile/Library/Logs/CrashReporter 2>/dev/null | head -n 40',
            timeout_s=30.0,
        )
        audits['crash_reporter'] = {'rc': rc_cr, 'output': out_cr[-4000:]}

        verify_cmd = (
            'echo "=== DATE ==="; date -u; date; '
            'echo "=== PS ==="; ps -eo pid,pcpu,pmem,comm | head -n 45; '
            'echo "=== SPLASH ==="; ls -la /private/var/mobile/Library/SplashBoard/Snapshots/*/*/* 2>/dev/null | head -n 30; '
            'echo "=== FILES ==="; ls -la '
            '/Applications/Preferences.app/AppIcon60x60@3x.png '
            '/private/var/mobile/Library/Preferences/com.apple.MobileSMS.plist '
            '/private/var/mobile/Library/Preferences/com.apple.assistant.support.plist '
            '/System/Library/PrivateFrameworks/Settings/DisplayAndBrightnessSettings.framework/Classic-Standard.ca 2>&1; '
            'echo "=== DMESG ==="; dmesg 2>/dev/null | grep -E "QcomPMICRTC|SONY_AKS_LAB_STATE|SONY_DP_NONCPROTECT_F_SETPROTECTIONCLASS|QcomButtons|QcomPMIC|IORTC" | head -n 40 || true'
        )
        rc_v, out_v = cdc.run_control(f'{tag}-verify', verify_cmd, timeout_s=45.0)
        audits['ro165_verify'] = {'rc': rc_v, 'output': out_v[-8000:]}
        cdc_live = cdc.text()
        markers = ('QcomPMICRTC', 'SONY_AKS_LAB_STATE', 'SONY_DP_NONCPROTECT_F_SETPROTECTIONCLASS', 'QcomButtons', 'QcomPMIC', 'IORTC wait timed out')
        audits['ro165_cdc_markers'] = {
            m: {'count': cdc_live.count(m), 'lines': [ln for ln in cdc_live.splitlines() if m in ln][:20]}
            for m in markers
        }
        audits['cdc_live_counters'] = {
            'dma_quarantine_hits': cdc_live.count('DMA unmap did not retire'),
            'usb_terminate_sync_hits': cdc_live.count('terminate(kIOServiceSynchronous)'),
            'usb_thread_timed_out_hits': cdc_live.count('THREAD_TIMED_OUT'),
        }

        live_report = {
            'passed': True,
            'mode': 'ro165-live',
            'run_id': run_id,
            'boot_partition_written': False,
            'timestamp_utc': dt.datetime.now(dt.timezone.utc).isoformat(),
            'timing': timing,
            'first_poll': first_poll,
            'before_android': before,
            'settle': settle,
            'audits': audits,
        }
        (cap_dir / 'ro165-live-audit.json').write_text(json.dumps(live_report, indent=2) + '\n', encoding='utf-8')
        print(f'RO165_LIVE_READY elapsed={round(time.monotonic() - launch_t0, 1)} cap_dir={cap_dir}', flush=True)

        last_adb_chk = 0.0
        while True:
            cdc.pump(0.25)
            elapsed = time.monotonic() - launch_t0
            if not prereturn['captured'] and elapsed >= 815.0 and cdc.fd is not None:
                try:
                    rc1, cr1 = cdc.run_control('prereturn-crash', 'ls -lt /private/var/mobile/Library/Logs/CrashReporter 2>/dev/null | head -n 50', timeout_s=20.0)
                    rc2, qb1 = cdc.run_control('prereturn-buttons', 'ioreg -rc QcomButtons', timeout_s=20.0)
                    prereturn = {
                        'captured': True,
                        'elapsed': round(elapsed, 1),
                        'crash_reporter': {'rc': rc1, 'output': cr1[-4000:]},
                        'qcom_buttons_ioreg': {'rc': rc2, 'output': qb1[-4000:]},
                    }
                    (cap_dir / 'ro165-prereturn-audit.json').write_text(json.dumps(prereturn, indent=2) + '\n', encoding='utf-8')
                except Exception as exc:
                    prereturn = {'captured': False, 'error': str(exc), 'elapsed': round(elapsed, 1)}
                    (cap_dir / 'ro165-prereturn-audit.json').write_text(json.dumps(prereturn, indent=2) + '\n', encoding='utf-8')
            if elapsed >= 500.0 and time.monotonic() - last_adb_chk >= 10.0:
                last_adb_chk = time.monotonic()
                st = base.run_cmd(['/usr/bin/adb', '-s', base.SERIAL, 'get-state'], timeout=5, check=False)
                if st.returncode == 0 and st.stdout.decode(errors='replace').strip() == 'device':
                    print(f'Android ADB detected at elapsed={elapsed:.1f}s', flush=True)
                    break
            if (elapsed >= 895.0 and cdc.fd is None) or elapsed >= 945.0:
                break

        print('Waiting for Android sys.boot_completed=1...', flush=True)
        base.wait_android_ready(max_wait_s=400.0)
    finally:
        cdc_text_final = cdc.text()
        cdc.close()

    sys.path.insert(0, str(AUX_TOOLS))
    import m2_runtime_aux as aux
    pstore_diag: dict = {'captured': False, 'kernel_log_verified': False, 'png_verified': False}
    klog_phase2b: dict = {}
    storage_ok = False
    try:
        raw_pstore, pstore_files = base.capture_pstore_dict()
        (cap_dir / 'first-return-pstore.bin').write_bytes(raw_pstore)
        pstore_diag['captured'] = True
        pstore_diag['pstore_files'] = {k: len(v) for k, v in pstore_files.items()}
        decoded = aux.decode_runtime(pstore_files, bytes.fromhex(run_id), allow_partial=True)
        pstore_diag['errors'] = decoded.get('errors', [])
        if decoded.get('kernel_log') is not None:
            (cap_dir / 'kernel-log.txt').write_bytes(decoded['kernel_log'])
            pstore_diag['kernel_log_verified'] = bool(decoded.get('kernel_log_verified'))
            pstore_diag['kernel_log_bytes'] = len(decoded['kernel_log'])
            ktxt = decoded['kernel_log'].decode(errors='replace')
            klog_phase2b = summarize_kernel_log(ktxt)
            if pstore_diag['kernel_log_verified']:
                try:
                    pstore_diag['kernel_storage_audit'] = base.assess_boot1_kernel_log(ktxt)
                    storage_ok = True
                except Exception as exc:
                    pstore_diag['storage_audit_error'] = str(exc)
        if decoded.get('png') is not None:
            (cap_dir / 'return-frame.png').write_bytes(decoded['png'])
            pstore_diag['png_verified'] = bool(decoded.get('png_verified'))
            pstore_diag['png_bytes'] = len(decoded['png'])
    except Exception as exc:
        pstore_diag['capture_exception'] = str(exc)

    after = base.check_android_baseline(ext_doc, hash_container=True)
    after_ok = (after['boot_id'] != before['boot_id']) and (after['container_sha256'] != before['container_sha256'])

    final_report = {
        'passed': bool(pstore_diag.get('kernel_log_verified') and storage_ok and after_ok),
        'mode': 'ro165-final',
        'run_id': run_id,
        'boot_partition_written': False,
        'timestamp_utc': dt.datetime.now(dt.timezone.utc).isoformat(),
        'panel_before': panel,
        'before_android': before,
        'after_android': after,
        'timing': timing,
        'settle': settle,
        'audits': audits,
        'prereturn': prereturn,
        'pstore_diagnostic': pstore_diag,
        'kernel_log_phase2b_audit': klog_phase2b,
        'cdc_final_counters': {
            'dma_quarantine_hits': cdc_text_final.count('DMA unmap did not retire'),
            'usb_terminate_sync_hits': cdc_text_final.count('terminate(kIOServiceSynchronous)'),
            'usb_thread_timed_out_hits': cdc_text_final.count('THREAD_TIMED_OUT'),
            'ephemeral_skip_init_hits': cdc_text_final.count('EPHEMERAL DATA VOLUME, SKIP INIT'),
        },
    }
    (cap_dir / 'ro165-final-report.json').write_text(json.dumps(final_report, indent=2) + '\n', encoding='utf-8')
    print(f'RO165_DONE passed={final_report["passed"]} cap_dir={cap_dir}', flush=True)
    return 0 if final_report['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())