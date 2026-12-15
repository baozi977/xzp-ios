#!/usr/bin/env python3
"""Native Linux dual-storage Boot #1 and Boot #2 runner on Precision 5510 (/dev/ttyACM*).

ZERO PowerShell dependency, ZERO WinError 5 file lock contention, direct USB 3.0 adb/fastboot.
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import re
import select
import shlex
import subprocess
import sys
import termios
import time
import uuid

from env_config import CFG

M2 = CFG.work
PKG_ART = CFG.artifacts
CAPTURES = CFG.captures
AUX_TOOLS = CFG.repo_root / 'uefi/tools'

SERIAL = CFG.adb_serial
PHONE_IMG = '/data/xzpios/ios18-dual-24g.apfs'
FIXTURE_PATH = '/data/xzpios-stage4/read-fixture.bin'

EXPECTED_BOOT_SHA = '4d3dd1eee8df36bdb6b85198bb478e1f3173af89d791f12ace257ec63cb731e1'
EXPECTED_FOTA_SHA = '019d60fbef413647f2a49c1391d12d64771a63813d8cbcbbbaa30429f112b985'
EXPECTED_FIXTURE_SHA = 'ca403b5c25172fddc20b64fc9eb03aeadb2a84fa8b1fbfee9f90c8e2ebf509e7'
EXPECTED_CONTAINER_BYTES = 25769803776

PART_FIRST_LBA = 270601
SAFE_EARLY_RETURN_MIN_ELAPSED_S = 240.0
POLL_INTERVAL_S = 12.0
BOOT1_HARD_CAP_S = 420.0
BOOT2_WAIT_S = 120.0
BOOT2_HARD_CAP_S = 300.0
PSTORE_MAGIC = b'XZPAUX1\0'
PSTORE_MAX_BANKS = 192


def run_cmd(args: list[str], timeout: int = 30, check: bool = True) -> subprocess.CompletedProcess[bytes]:
    res = subprocess.run(args, capture_output=True, timeout=timeout)
    if check and res.returncode != 0:
        raise RuntimeError(
            f'Command failed rc={res.returncode}: {args}\n'
            f'stdout={res.stdout.decode(errors="replace")[:800]}\n'
            f'stderr={res.stderr.decode(errors="replace")[:800]}'
        )
    return res


def adb(*args: str, timeout: int = 30, check: bool = True) -> bytes:
    return run_cmd([CFG.adb, '-s', SERIAL, *args], timeout=timeout, check=check).stdout


def adb_su(cmd: str, timeout: int = 60) -> bytes:
    return adb('exec-out', 'su -c ' + shlex.quote(cmd), timeout=timeout, check=True)


def wait_android_ready(max_wait_s: float = 240.0) -> None:
    deadline = time.monotonic() + max_wait_s
    while time.monotonic() < deadline:
        r = run_cmd([CFG.adb, '-s', SERIAL, 'shell', 'getprop sys.boot_completed'], timeout=10, check=False)
        if r.returncode == 0 and r.stdout.decode(errors='replace').strip() == '1':
            return
        time.sleep(2.0)
    raise TimeoutError('Timed out waiting for Android sys.boot_completed=1')


def assess_android_panel(power: str, display: str, brightness: int) -> dict:
    awake = bool(re.search(r'^\s*mWakefulness=Awake\s*$', power, re.M))
    settled = bool(re.search(r'^\s*mWakefulnessChanging=false\s*$', power, re.M))
    panels = [ln for ln in display.splitlines()
              if 'DisplayDeviceInfo{' in ln and 'uniqueId="local:0"' in ln and 'type INTERNAL' in ln]
    on = len(panels) == 1 and bool(re.search(r'\bstate ON(?:[,}\s]|$)', panels[0]))
    committed = on and bool(re.search(r'\bcommittedState ON(?:[,}\s]|$)', panels[0]))
    return {
        'awake': awake, 'wakefulness_settled': settled, 'internal_panel_matches': len(panels),
        'display_state_on': on, 'committed_state_on': committed, 'brightness': brightness,
        'ready': bool(awake and settled and on and committed and 0 < brightness <= 4095),
    }


def check_android_panel_ready() -> dict:
    run_cmd([CFG.adb, '-s', SERIAL, 'shell', 'input keyevent KEYCODE_WAKEUP'], timeout=10, check=False)
    time.sleep(0.8)
    stable = 0
    last: dict = {}
    for _ in range(10):
        power = adb_su('dumpsys power', timeout=15).decode(errors='replace')
        disp = adb_su('dumpsys display', timeout=15).decode(errors='replace')
        br = int(adb_su('cat /sys/class/backlight/panel0-backlight/brightness', timeout=10).decode().strip())
        last = assess_android_panel(power, disp, br)
        if last['ready']:
            stable += 1
            if stable >= 2:
                return last
        else:
            stable = 0
            run_cmd([CFG.adb, '-s', SERIAL, 'shell', 'input keyevent KEYCODE_WAKEUP'], timeout=10, check=False)
        time.sleep(0.6)
    raise AssertionError(f'Android panel did not become ready before boot: {last}')


def compare_extents(probe_json: dict, expected_extents_doc: dict) -> list[dict]:
    assert int(probe_json['bytes']) == EXPECTED_CONTAINER_BYTES, probe_json
    part_first_lba = int(expected_extents_doc['partition_first_lba'])
    actual = []
    for ext in probe_json['extents']:
        flags = int(ext['flags'])
        physical = int(ext['physical'])
        length = int(ext['length'])
        assert (flags & ~1) == 0, f'Unexpected extent flags: {ext}'
        assert physical % 4096 == 0 and length > 0 and length % 4096 == 0, ext
        actual.append({'logical': int(ext['logical']), 'lba': part_first_lba + (physical // 4096), 'blocks': length // 4096})
    expected = [{'logical': int(e['logical']), 'lba': int(e['lba']), 'blocks': int(e['blocks'])}
                for e in expected_extents_doc['extents']]
    assert actual == expected, f'Container extent mismatch: {len(actual)} vs {len(expected)}'
    return actual


def check_android_baseline(expected_extents_doc: dict, *, hash_container: bool = True) -> dict:
    boot_id = adb_su('cat /proc/sys/kernel/random/boot_id', timeout=15).decode().strip()
    parts = adb_su('sha256sum /dev/block/bootdevice/by-name/boot /dev/block/bootdevice/by-name/FOTAKernel', timeout=60).decode().splitlines()
    boot_sha = parts[0].split()[0]
    fota_sha = parts[1].split()[0]
    assert boot_sha == EXPECTED_BOOT_SHA, f'boot partition changed: {boot_sha}'
    assert fota_sha == EXPECTED_FOTA_SHA, f'FOTAKernel partition changed: {fota_sha}'

    stage4_ls = sorted(adb_su('ls -1 /data/xzpios-stage4', timeout=15).decode().split())
    assert stage4_ls == ['read-fixture.bin'], f'Unexpected files in /data/xzpios-stage4: {stage4_ls}'
    fix_sha = adb_su(f'sha256sum {FIXTURE_PATH}', timeout=30).decode().split()[0]
    assert fix_sha == EXPECTED_FIXTURE_SHA, f'read-fixture SHA changed: {fix_sha}'

    csize = int(adb_su(f'stat -c %s {PHONE_IMG}', timeout=15).decode().strip())
    assert csize == EXPECTED_CONTAINER_BYTES, csize
    probe = json.loads(adb_su(f'/data/local/tmp/xzpios-stage4-extent-probe {PHONE_IMG}', timeout=60).decode())
    compare_extents(probe, expected_extents_doc)

    container_sha = None
    if hash_container:
        print('Hashing 24 GiB container on Android (~45s)...', flush=True)
        container_sha = adb_su(f'sha256sum {PHONE_IMG}', timeout=900).decode().split()[0]

    return {
        'boot_id': boot_id, 'boot_sha256': boot_sha, 'fota_sha256': fota_sha,
        'fixture_sha256': fix_sha, 'stage4_files': stage4_ls,
        'extent_count': len(probe['extents']), 'container_size': csize,
        'container_sha256': container_sha,
    }


def parse_pstore_archive(raw: bytes) -> dict[str, bytes]:
    files: dict[str, bytes] = {}
    at = 0
    while at < len(raw):
        end = raw.find(b'\n', at)
        if end < 0:
            raise ValueError('Truncated pstore archive header')
        hdr = raw[at:end]
        m = re.fullmatch(rb'XZPFILE ((?:console|dmesg)-ramoops-\d+) (\d+)', hdr)
        if not m:
            raise ValueError(f'Invalid pstore header: {hdr!r}')
        name = m[1].decode()
        size = int(m[2])
        at = end + 1
        if name.startswith('dmesg-') and not 0 <= int(re.search(r'ramoops-(\d+)', name)[1]) < PSTORE_MAX_BANKS:
            raise ValueError('pstore bank outside layout')
        limit = 262144 if name.startswith('console-') else 4096 if name.endswith('.enc.z') else 65536
        if size > limit or at + size > len(raw) or name in files or len(files) >= 193:
            raise ValueError('pstore file bound/duplicate')
        data = raw[at:at + size]
        if name.startswith('dmesg-') and size > 4096 and data.startswith(PSTORE_MAGIC):
            raise ValueError('Binary pstore carrier exceeds one bank')
        files[name] = data
        at += size
    return files


def capture_pstore_dict() -> tuple[bytes, dict[str, bytes]]:
    cmd = (
        'for p in /sys/fs/pstore/*; do n=${p##*/}; '
        'case "$n" in console-ramoops-[0-9]*|dmesg-ramoops-[0-9]*) ;; *) continue;; esac; '
        '[ -f "$p" ] || continue; z=$(wc -c < "$p"); printf "XZPFILE %s %s\\n" "$n" "$z"; cat "$p"; done'
    )
    raw = adb_su(cmd, timeout=60)
    return raw, parse_pstore_archive(raw)


def assess_boot1_kernel_log(kernel_log_text: str) -> dict:
    open_m = re.search(r'M2B4_IMAGE_OPEN_PASS bytes=(\d+) extents=(\d+) physical_readonly=(\d+) persistent=(\d+)', kernel_log_text)
    assert open_m, 'Missing M2B4_IMAGE_OPEN_PASS'
    assert int(open_m.group(1)) == EXPECTED_CONTAINER_BYTES and int(open_m.group(3)) == 0 and int(open_m.group(4)) == 1
    persist_m = re.search(r'M2P_PERSIST_READY bytes=(\d+) blocks=(\d+) physical_writes=(\d+) ram_cow=(\d+)', kernel_log_text)
    assert persist_m and int(persist_m.group(3)) == 1 and int(persist_m.group(4)) == 0
    pub_m = re.search(r'M2B4_IMAGE_PUBLISHED blocks=(\d+) block_size=4096 readonly=(\d+) physical_readonly=(\d+) ram_cow=(\d+) persistent=(\d+)', kernel_log_text)
    assert pub_m and int(pub_m.group(2)) == 0 and int(pub_m.group(4)) == 0 and int(pub_m.group(5)) == 1
    data_m = re.search(r'M2P_DATA_FILE_PASS path=\S+ bytes=131072 sha256=[0-9a-f]{64} reopened=1 persistent=1', kernel_log_text)
    assert data_m, 'Missing M2P_DATA_FILE_PASS'
    flush_m = re.search(r'M2P_RETURN_FLUSH lookup=(\d+) vfs_sync=(\d+) ufs_sync=(\d+)', kernel_log_text)
    assert flush_m and tuple(int(flush_m.group(i)) for i in (1, 2, 3)) == (0, 0, 0)
    ufs_stats = list(re.finditer(
        r'ufs: native: ([^:]+): (\d+) writes \((\d+) bytes, (\d+) syncs\); (\d+) reads, (\d+) errors, (\d+) bytes, (\d+) ms waiting [^,]+, at most \d+ in flight, (\d+) refused',
        kernel_log_text,
    ))
    assert ufs_stats, 'Missing ufs: native: statistics line'
    last = ufs_stats[-1]
    assert int(last.group(2)) > 0 and int(last.group(6)) == 0 and int(last.group(9)) == 0
    assert kernel_log_text.count('rdar:45025538') == 0
    return {
        'open_line': open_m.group(0),
        'persist_line': persist_m.group(0),
        'published_line': pub_m.group(0),
        'data_file_line': data_m.group(0),
        'return_flush_line': flush_m.group(0),
        'ufs_native_writes': int(last.group(2)),
        'ufs_native_write_bytes': int(last.group(3)),
        'ufs_native_errors': int(last.group(6)),
        'ufs_native_refused': int(last.group(9)),
    }


def find_apple_cdc_tty() -> str | None:
    for dev in sorted(Path('/sys/class/tty').glob('ttyACM*')):
        cur = (dev / 'device').resolve()
        for _ in range(4):
            vid_p = cur / 'idVendor'
            if vid_p.is_file() and vid_p.read_text().strip().lower() == '05ac':
                return '/dev/' + dev.name
            if cur.parent == cur:
                break
            cur = cur.parent
    return None


class LinuxCdcConsole:
    """Raw termios serial client for Apple USB CDC root shell with chunked writes."""

    def __init__(self, log_path: Path) -> None:
        self.log_path = log_path
        self.log_file = log_path.open('wb')
        self.fd: int | None = None
        self.open_since: float | None = None
        self.buf = bytearray()

    def close(self) -> None:
        if self.fd is not None:
            try:
                os.close(self.fd)
            except OSError:
                pass
            self.fd = None
        if self.log_file:
            self.log_file.close()

    def open_if_ready(self) -> bool:
        if self.fd is not None:
            return True
        tty = find_apple_cdc_tty()
        if not tty:
            return False
        fd = os.open(tty, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        attrs = termios.tcgetattr(fd)
        attrs[0] = 0
        attrs[1] = 0
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0
        attrs[4] = termios.B115200
        attrs[5] = termios.B115200
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
        self.fd = fd
        if self.open_since is None:
            self.open_since = time.monotonic()
        print(f'Opened Apple CDC TTY: {tty}', flush=True)
        return True

    def write_chunked(self, text: str) -> None:
        assert self.fd is not None
        raw = text.encode('ascii')
        for at in range(0, len(raw), 24):
            chunk = raw[at:at + 24]
            written = 0
            while written < len(chunk):
                try:
                    n = os.write(self.fd, chunk[written:])
                    written += n
                except BlockingIOError:
                    time.sleep(0.01)
            time.sleep(0.025)

    def pump(self, timeout_s: float = 0.2) -> None:
        if not self.open_if_ready():
            time.sleep(min(0.25, timeout_s))
            return
        rlist, _, _ = select.select([self.fd], [], [], timeout_s)
        if not rlist:
            return
        try:
            data = os.read(self.fd, 65536)
        except OSError:
            try:
                os.close(self.fd)
            except OSError:
                pass
            self.fd = None
            return
        if not data:
            try:
                os.close(self.fd)
            except OSError:
                pass
            self.fd = None
            return
        self.log_file.write(data)
        self.log_file.flush()
        self.buf.extend(data)

    def text(self) -> str:
        return bytes(self.buf).replace(b'\r', b'').decode('utf-8', errors='replace')

    def wait_pong2(self, run_id: str, launch_t0: float, deadline_s: float = 240.0) -> dict:
        end = time.monotonic() + deadline_s
        live_pat = f'SONY_USB_CDC_LIVE run={run_id}'
        pong_tokens: list[str] = []
        confirmed: set[str] = set()
        last_sent = 0.0
        while time.monotonic() < end:
            self.pump(0.2)
            txt = self.text()
            ready_to_probe = (
                live_pat in txt
                or 'bash-5.2#' in txt
                or (self.open_since is not None and time.monotonic() - self.open_since >= 35.0)
            )
            if ready_to_probe and len(confirmed) < 2 and time.monotonic() - last_sent >= 3.0:
                tok = uuid.uuid4().hex
                pong_tokens.append(tok)
                cmd = f'printf "\\n%s%s %s %s\\n" "SONY_USB_SHELL_PONG " "{tok}" "$EUID" "${{BASH_VERSINFO[0]}}.${{BASH_VERSINFO[1]}}.${{BASH_VERSINFO[2]}}"\r'
                self.write_chunked(cmd)
                last_sent = time.monotonic()
            for tok in pong_tokens:
                if f'SONY_USB_SHELL_PONG {tok} 0 5.2.21' in txt:
                    confirmed.add(tok)
            if len(confirmed) >= 2:
                now = time.monotonic()
                print('CDC shell pong2 verified (2 distinct pongs)', flush=True)
                return {
                    'cdc_open_elapsed': round(self.open_since - launch_t0, 2) if self.open_since is not None else None,
                    'pong2_elapsed': round(now - launch_t0, 2),
                    'saw_live_banner': live_pat in txt,
                }
        raise TimeoutError('Timed out waiting for SONY_USB_SHELL_PONG pong2')

    def run_control(self, label: str, command: str, timeout_s: float = 90.0) -> tuple[int, str]:
        assert 0 < len(command) <= 2048 and all(32 <= ord(c) <= 126 for c in command)
        assert not command.lstrip().startswith('('), command
        req_id = uuid.uuid4().hex
        wrapped = (
            f"(printf '\\nSONY_CONTROL_BEGIN {req_id}\\n'; ({command}); "
            f"status=$?; printf '\\nSONY_CONTROL_END {req_id} status=%s\\n' \"$status\")\r"
        )
        start_len = len(self.buf)
        self.write_chunked(wrapped)
        begin_s = f'SONY_CONTROL_BEGIN {req_id}\n'
        end_pat = re.compile(rf'SONY_CONTROL_END {re.escape(req_id)} status=(\d+)')
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            self.pump(0.25)
            txt = bytes(self.buf[start_len:]).replace(b'\r', b'').decode('utf-8', errors='replace')
            bm = txt.find(begin_s)
            em = end_pat.search(txt)
            if bm != -1 and em and bm + len(begin_s) <= em.start():
                return int(em.group(1)), txt[bm + len(begin_s):em.start()].strip()
        raise TimeoutError(f'Timed out waiting for SONY_CONTROL_END on {label} ({req_id})')


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument('--candidate', default='ro163')
    ap.add_argument('--mode', choices=['boot1', 'boot2'], required=True)
    args = ap.parse_args()
    assert re.fullmatch(r'ro[0-9]+[a-z]?', args.candidate)

    wdir = M2 / f'dualboot-24g-{args.candidate}-20261201'
    art_dir = PKG_ART / f'm2-b4-{args.candidate}'
    readiness = json.loads((art_dir / f'{args.candidate}-dualboot-readiness.json').read_text(encoding='utf-8'))
    ext_doc = json.loads((wdir / f'dual-24g-{args.candidate}-extents.json').read_text(encoding='utf-8'))
    assert readiness.get('passed') is True and ext_doc.get('passed') is True

    run_id = readiness['run_id']
    tag = f'{args.candidate}{"a" if args.mode == "boot1" else "b"}'
    cap_dir = CAPTURES / f'{tag}-{run_id}'
    assert not (cap_dir / f'{args.mode}-report.json').exists() and not (cap_dir / 'boot2-live-audit.json').exists(), cap_dir
    cap_dir.mkdir(parents=True, exist_ok=True)
    (cap_dir / 'cdc').mkdir(exist_ok=True)

    panel = check_android_panel_ready()
    before = check_android_baseline(ext_doc, hash_container=True)
    if args.mode == 'boot1':
        prov = json.loads((wdir / f'phone-storage-provision-{args.candidate}.json').read_text(encoding='utf-8'))
        assert prov.get('passed') is True and prov.get('boot_img_extents_match') is True
        assert before['container_sha256'] == prov['image_sha256'] == ext_doc['sha256']

    run_cmd([CFG.adb, '-s', SERIAL, 'reboot', 'bootloader'], timeout=30)
    fb_deadline = time.monotonic() + 60.0
    while time.monotonic() < fb_deadline:
        devs = run_cmd([CFG.fastboot, 'devices'], timeout=10, check=False).stdout.decode(errors='replace')
        if any(line.split()[0] == SERIAL for line in devs.splitlines() if line.split()):
            break
        time.sleep(1.0)
    else:
        raise TimeoutError('Phone did not enter fastboot mode')

    prod = run_cmd([CFG.fastboot, '-s', SERIAL, 'getvar', 'product'], timeout=15)
    assert 'G8141' in (prod.stdout + prod.stderr).decode(errors='replace')

    cdc = LinuxCdcConsole(cap_dir / 'cdc/cdc.bin')
    launch_t0 = time.monotonic()
    print(f'Dispatching temporary fastboot boot ({art_dir / "boot.img"})...', flush=True)
    fb_boot = run_cmd([CFG.fastboot, '-s', SERIAL, 'boot', str(art_dir / 'boot.img')], timeout=60)
    print((fb_boot.stdout + fb_boot.stderr).decode(errors='replace').strip(), flush=True)

    try:
        timing = cdc.wait_pong2(run_id, launch_t0, deadline_s=240.0)
        poll_cmd = (
            'cd /private/var; a=(containers/Bundle/Application/*/*.app); n=0; [ -e "$a" ] && n=${#a[@]}; '
            'm=0; [ -f mobile/Library/Preferences/com.apple.migration.plist ] && m=1; echo POLL apps=$n mig=$m'
        )
        hard_cap = BOOT1_HARD_CAP_S if args.mode == 'boot1' else BOOT2_HARD_CAP_S
        idx, last_apps, last_mig, stable, seen_gt0, first_poll, settle = 0, -1, 0, 0, False, None, {}
        while True:
            elapsed = time.monotonic() - launch_t0
            if elapsed >= hard_cap:
                settle = {'apps': max(0, last_apps), 'mig': last_mig, 'elapsed': round(elapsed, 1), 'capped': True}
                break
            idx += 1
            try:
                rc, body = cdc.run_control(f'poll-{idx}', poll_cmd, timeout_s=30.0)
            except TimeoutError as exc:
                print(f'[{elapsed:5.1f}s] poll timeout: {exc}', flush=True)
                time.sleep(POLL_INTERVAL_S)
                continue
            elapsed = time.monotonic() - launch_t0
            m = re.search(r'POLL apps=(\d+) mig=(\d+)', body)
            if m:
                apps, mig = map(int, m.groups())
                if first_poll is None:
                    first_poll = {'elapsed': round(elapsed, 1), 'apps': apps, 'mig': mig}
                print(f'[{elapsed:5.1f}s] rc={rc} apps={apps} mig={mig}', flush=True)
                if apps > 0:
                    seen_gt0 = True
                if args.mode == 'boot1':
                    stable = stable + 1 if apps == last_apps else 0
                    last_apps, last_mig = apps, mig
                    if mig == 1 and stable >= 2 and (apps >= 30 or elapsed >= 360.0):
                        settle = {'apps': apps, 'mig': mig, 'elapsed': round(elapsed, 1), 'stable_ticks': stable}
                        break
                else:
                    last_apps, last_mig = apps, mig
                    if elapsed >= BOOT2_WAIT_S and seen_gt0:
                        settle = {'apps': apps, 'mig': mig, 'elapsed': round(elapsed, 1), 'seen_apps_gt0': True}
                        break
            time.sleep(POLL_INTERVAL_S)

        audits: dict = {}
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
            's=(/private/var/staged_system_apps/*); sn=0; [ -e "$s" ] && sn=${#s[@]}; m=0; [ -f /private/var/mobile/Library/Preferences/com.apple.migration.plist ] && m=1; ic=0; [ -f /private/var/mobile/Library/SpringBoard/IconState.plist ] && ic=1; pf=0; [ -f /private/var/.xzpios-m2-persist-proof ] && pf=1; echo FS_STATE staged=$sn mig_plist=$m icon_state=$ic persist_proof=$pf',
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

        if args.mode == 'boot2':
            cdc_text = cdc.text()
            live_report = {
                'passed': True, 'mode': 'boot2-live', 'run_id': run_id,
                'boot_partition_written': False,
                'timestamp_utc': dt.datetime.now(dt.timezone.utc).isoformat(),
                'timing': timing, 'first_poll': first_poll,
                'before_android': before, 'settle': settle, 'audits': audits,
                'ephemeral_skip_init_hits': cdc_text.count('EPHEMERAL DATA VOLUME, SKIP INIT'),
                'note': 'Live desktop left running; loader_return_after=900 will auto-return cleanly.',
            }
            (cap_dir / 'boot2-live-audit.json').write_text(json.dumps(live_report, indent=2) + '\n', encoding='utf-8')
            print(json.dumps(live_report, indent=2), flush=True)
            return 0

        elapsed = time.monotonic() - launch_t0
        if elapsed < SAFE_EARLY_RETURN_MIN_ELAPSED_S:
            time.sleep(SAFE_EARLY_RETURN_MIN_ELAPSED_S - elapsed)
        try:
            cdc.run_control('controlled-return', '/usr/local/bin/sony-ui-control return', timeout_s=30.0)
        except TimeoutError:
            pass
        print('Clean return triggered; waiting for Android recovery...', flush=True)
        wait_android_ready(max_wait_s=240.0)
    finally:
        cdc_text_final = cdc.text()
        cdc.close()

    sys.path.insert(0, str(AUX_TOOLS))
    import m2_runtime_aux as aux
    pstore_diag: dict = {'captured': False, 'kernel_log_verified': False, 'png_verified': False}
    try:
        raw_pstore, pstore_files = capture_pstore_dict()
        (cap_dir / 'first-return-pstore.bin').write_bytes(raw_pstore)
        pstore_diag['captured'] = True
        pstore_diag['pstore_files'] = {k: len(v) for k, v in pstore_files.items()}
        decoded = aux.decode_runtime(pstore_files, bytes.fromhex(run_id), allow_partial=True)
        pstore_diag['errors'] = decoded.get('errors', [])
        if decoded.get('kernel_log') is not None:
            (cap_dir / 'kernel-log.txt').write_bytes(decoded['kernel_log'])
            pstore_diag['kernel_log_verified'] = bool(decoded.get('kernel_log_verified'))
            pstore_diag['kernel_log_bytes'] = len(decoded['kernel_log'])
            if pstore_diag['kernel_log_verified']:
                pstore_diag['kernel_storage_audit'] = assess_boot1_kernel_log(decoded['kernel_log'].decode(errors='replace'))
        if decoded.get('png') is not None:
            (cap_dir / 'return-frame.png').write_bytes(decoded['png'])
            pstore_diag['png_verified'] = bool(decoded.get('png_verified'))
            pstore_diag['png_bytes'] = len(decoded['png'])
    except Exception as exc:
        pstore_diag['capture_exception'] = str(exc)

    after = check_android_baseline(ext_doc, hash_container=True)
    assert after['boot_id'] != before['boot_id']
    assert after['container_sha256'] != before['container_sha256']

    report = {
        'passed': True, 'mode': 'boot1', 'run_id': run_id,
        'boot_partition_written': False,
        'timestamp_utc': dt.datetime.now(dt.timezone.utc).isoformat(),
        'panel_before': panel, 'before_android': before, 'after_android': after,
        'settle': settle, 'audits': audits, 'pstore_diagnostic': pstore_diag,
        'ephemeral_skip_init_hits': cdc_text_final.count('EPHEMERAL DATA VOLUME, SKIP INIT'),
    }
    (cap_dir / 'boot1-report.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(report, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
