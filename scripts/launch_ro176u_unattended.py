#!/usr/bin/env python3
"""Single-dispatch unattended heavy-load live + return runner for ro176u on MSM8998."""
from __future__ import annotations

import argparse
import datetime as dt
import glob
import json
import pathlib
from pathlib import Path
import re
import time

from env_config import CFG
import launch_dualboot_linux as base


def summarize_kernel_log(ktxt: str) -> dict:
    lines = ktxt.splitlines()
    gpu_lines = [ln for ln in lines if 'QcomGPU' in ln or 'SONY_GPU_MAPPER' in ln]
    smmu_fault_lines = [ln for ln in lines if ('SMMU' in ln and 'fault' in ln.lower()) or 'QcomGPU: fault ' in ln]
    fault_job_lines = [ln for ln in lines if 'QcomGPU: fault-job' in ln]
    mapper_lines = [ln for ln in lines if 'SONY_GPU_MAPPER' in ln]
    stage_cpu_lines = [ln for ln in lines if 'stage-cpu-' in ln]
    cadence_lines = [ln for ln in lines if 'SONY_CADENCE_METRICS' in ln]
    swap_lines = [ln for ln in lines if 'SONY_SWAP_METRICS' in ln]
    dasync_lines = [ln for ln in lines if 'SONY_DIRECT_ASYNC_METRICS' in ln]
    comp_adms = [int(m.group(1)) for ln in lines if 'scope=comp' in ln for m in [re.search(r'\badm=(\d+)/', ln)] if m]
    comp_prog = [v for i, v in enumerate(comp_adms) if i == 0 or v != comp_adms[i - 1]]
    last_stages = {}
    for tag in ('stage-cpu-a', 'stage-cpu-b', 'stage-cpu-c', 'stage-cpu-d', 'stage-cpu-e', 'stage-cpu-f'):
        ls = [ln.strip() for ln in lines if tag in ln]
        if ls:
            last_stages[tag] = {'count': len(ls), 'last': ls[-1]}
    return {
        'smmu_context_fault_hits': len(smmu_fault_lines),
        'smmu_fault_lines': smmu_fault_lines[:30],
        'fault_job_lines': fault_job_lines[:30],
        'dma_quarantine_hits': ktxt.count('DMA unmap did not retire'),
        'm2c_stackshot_data_hits': ktxt.count('M2C_STACKSHOT_DATA'),
        'm2c_process_hits': ktxt.count('M2C_PROCESS'),
        'usb_terminate_sync_hits': ktxt.count('terminate(kIOServiceSynchronous)'),
        'usb_thread_timed_out_hits': ktxt.count('THREAD_TIMED_OUT'),
        'amfi_launch_constraint_hits': ktxt.count('Launch Constraint Violation'),
        'sony_gpu_mapper_lines': mapper_lines[:10],
        'stage_cpu_last': last_stages,
        'stage_cpu_lines': stage_cpu_lines[-40:],
        'sony_cadence_metrics_lines': cadence_lines[-30:],
        'sony_swap_metrics_lines': swap_lines[-10:],
        'sony_direct_async_lines': dasync_lines[-10:],
        'sony_touch_synthetic_count': sum(1 for ln in lines if 'SONY_TOUCH_SYNTHETIC' in ln),
        'qcom_gpu_line_count': len(gpu_lines),
        'primary_clear_intent7_count': ktxt.count('SONY_DISPLAY_PRIMARY_CLEAR intent=7'),
        'primary_clear_lines': [ln.strip() for ln in lines if 'SONY_DISPLAY_PRIMARY_CLEAR' in ln][-20:],
        'compositor_adm_samples': len(comp_adms),
        'compositor_adm_first': comp_adms[0] if comp_adms else None,
        'compositor_adm_last': comp_adms[-1] if comp_adms else None,
        'compositor_adm_distinct': len(set(comp_adms)),
        'compositor_adm_progression': comp_prog[:60],
        'gpu_notification_malformed_hits': ktxt.count('GPU_NOTIFICATION malformed'),
        'gpu_notification_job_failed_hits': ktxt.count('GPU_NOTIFICATION job_failed'),
    }


def extract_ps_targets(ps_text: str) -> dict:
    out = {}
    for ln in ps_text.splitlines():
        for name in ('backboardd', 'SpringBoard', 'biomed'):
            if ln.rstrip().endswith(name) or f'/{name}' in ln:
                out.setdefault(name, []).append(ln.strip())
    return out


def run_with_retry(cdc, tag: str, cmd: str, timeout_s: float = 45.0, retries: int = 1):
    last_exc = None
    for attempt in range(retries + 1):
        try:
            return cdc.run_control(f'{tag}-a{attempt}', cmd, timeout_s=timeout_s)
        except Exception as exc:
            last_exc = exc
            time.sleep(2.0)
    raise last_exc


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--artifacts', type=Path, default=CFG.artifacts / 'm2-b4-ro176u')
    ap.add_argument('--extents', type=Path, default=CFG.work / 'dual-24g-extents.json')
    ap.add_argument('--provision', type=Path, default=CFG.work / 'phone-storage-provision.json')
    ap.add_argument('--captures', type=Path, default=CFG.captures)
    args = ap.parse_args()

    art = args.artifacts.resolve()
    readiness = json.loads((art / 'ro176u-dualboot-readiness.json').read_text(encoding='utf-8'))
    ext_doc = json.loads(args.extents.read_text(encoding='utf-8'))
    prov = json.loads(args.provision.read_text(encoding='utf-8'))
    assert readiness.get('passed') is True and ext_doc.get('passed') is True
    assert prov.get('passed') is True
    assert readiness['sony_files_h_sha256'] == prov['sony_files_h_sha256']

    run_id = readiness['run_id']
    cap_dir = args.captures.resolve() / f'ro176u-{run_id}'
    dispatched_flag = cap_dir / 'launch-dispatched.json'
    assert not dispatched_flag.exists(), f'Refusing duplicate fastboot boot: {dispatched_flag}'
    assert not (cap_dir / 'ro176u-final-report.json').exists(), cap_dir
    cap_dir.mkdir(parents=True, exist_ok=True)
    (cap_dir / 'cdc').mkdir(exist_ok=True)

    st0 = base.run_cmd([CFG.adb, '-s', base.SERIAL, 'get-state'], timeout=10)
    assert st0.stdout.decode(errors='replace').strip() == 'device'
    panel = base.check_android_panel_ready()
    before = base.check_android_baseline(ext_doc, hash_container=True)
    assert before['container_sha256'] == ext_doc['sha256']

    base.run_cmd([CFG.adb, '-s', base.SERIAL, 'reboot', 'bootloader'], timeout=30)
    fb_deadline = time.monotonic() + 60.0
    while time.monotonic() < fb_deadline:
        devs = base.run_cmd([CFG.fastboot, 'devices'], timeout=10, check=False).stdout.decode(errors='replace')
        if any(line.split()[0] == base.SERIAL for line in devs.splitlines() if line.split()):
            break
        time.sleep(1.0)
    else:
        raise TimeoutError('Phone did not enter fastboot mode')

    prod = base.run_cmd([CFG.fastboot, '-s', base.SERIAL, 'getvar', 'product'], timeout=15)
    assert 'G8141' in (prod.stdout + prod.stderr).decode(errors='replace')

    dispatched_flag.write_text(
        json.dumps({'run_id': run_id, 'boot_sha256': readiness['boot_sha256'], 'timestamp_utc': dt.datetime.now(dt.timezone.utc).isoformat()}, indent=2) + '\n',
        encoding='utf-8',
    )

    cdc = base.LinuxCdcConsole(cap_dir / 'cdc/cdc.bin')
    launch_t0 = time.monotonic()
    fb_boot = base.run_cmd([CFG.fastboot, '-s', base.SERIAL, 'boot', str(art / 'boot.img')], timeout=60)
    print((fb_boot.stdout + fb_boot.stderr).decode(errors='replace').strip(), flush=True)

    audits: dict = {}
    stress_results: list = []
    ca_probe: dict = {}
    prereturn: dict = {'captured': False}
    try:
        cdc.wait_pong2(run_id, launch_t0, deadline_s=240.0)
        rc_mtl, out_mtl = run_with_retry(cdc, 'ro176u-metalctl', 'metalctl --system info', timeout_s=45.0, retries=1)
        audits['metalctl_system_info'] = {'rc': rc_mtl, 'output': out_mtl[-4000:]}
        rc_gm, out_gm = run_with_retry(cdc, 'ro176u-gmem-test', 'metalctl --system gmem-test', timeout_s=60.0, retries=1)
        audits['gmem_test'] = {'rc': rc_gm, 'ok': bool(rc_gm == 0 and 'GMEM_TEST passed' in out_gm), 'output': out_gm[-8000:]}
        rc_bg, out_bg = run_with_retry(cdc, 'ro176u-gmem-bgra-audit', 'metalctl --system gmem-bgra-audit', timeout_s=120.0, retries=0)
        audits['gmem_bgra_audit'] = {
            'rc': rc_bg,
            'ok': bool(rc_bg == 0 and 'GMEM_BGRA_AUDIT_SUMMARY passed=1' in out_bg and 'ok=0' not in out_bg),
            'output': out_bg[-12000:],
        }
        rc_ca, out_ca = run_with_retry(cdc, 'ro176u-ca-render-probe', 'metalctl --system ca-render-probe 1080 1920 iosurface', timeout_s=90.0, retries=1)
        ca_probe = {'rc': rc_ca, 'ok': bool(rc_ca == 0 and out_ca.count('pixels_correct=2073600') >= 8), 'output': out_ca[-16000:]}
        remain = max(120.0, 960.0 - (time.monotonic() - launch_t0) + 180.0)
        base.wait_android_ready(max_wait_s=remain)
    finally:
        cdc_text_final = cdc.text()
        cdc.close()

    import m2_runtime_aux as aux
    raw_pstore, pstore_files = base.capture_pstore_dict()
    (cap_dir / 'first-return-pstore.bin').write_bytes(raw_pstore)
    decoded = aux.decode_runtime(pstore_files, bytes.fromhex(run_id), allow_partial=True)
    ktxt = (decoded.get('kernel_log') or b'').decode(errors='replace') or cdc_text_final
    klog_summary = summarize_kernel_log(ktxt)
    after = base.check_android_baseline(ext_doc, hash_container=True)
    hashes_intact = (
        after['boot_sha256'] == before['boot_sha256']
        and after['fota_sha256'] == before['fota_sha256']
        and after['fixture_sha256'] == before['fixture_sha256']
    )
    final_report = {
        'mode': 'ro176u-unattended-final',
        'hashes_intact': hashes_intact,
        'container_changed': after['container_sha256'] != before['container_sha256'],
        'boot_partition_written': False,
        'run_id': run_id,
        'panel_preboot': panel,
        'audits': audits,
        'stress_summary': stress_results,
        'ca_render_probe': ca_probe,
        'prereturn': prereturn,
        'kernel_log_ro176u_audit': klog_summary,
    }
    (cap_dir / 'ro176u-final-report.json').write_text(json.dumps(final_report, indent=2) + '\n', encoding='utf-8')
    print(json.dumps({'run_id': run_id, 'hashes_intact': hashes_intact, 'ca_probe_ok': ca_probe.get('ok')}, indent=2))
    return 0 if hashes_intact else 1


if __name__ == '__main__':
    raise SystemExit(main())
