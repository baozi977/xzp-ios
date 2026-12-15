#!/usr/bin/env python3
"""Parameterizable GCC AArch64 build worker for SonyProbe SEC/DXE firmware."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import time


def parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--work', type=Path, required=True)
    ap.add_argument('--kernel', type=Path, required=True)
    ap.add_argument('--trustcache', type=Path, required=True)
    ap.add_argument('--pid1', type=Path, default=None)
    ap.add_argument('--jobs', type=int, default=int(os.environ.get('XZPIOS_JOBS', os.cpu_count() or 4)))
    return ap.parse_args()


def main() -> int:
    args = parse_args()
    work = args.work.resolve()
    src = work / 'source'
    edk2 = Path(os.environ['XZPIOS_EDK2_DIR']).resolve()
    edk2_msm = Path(os.environ.get('XZPIOS_EDK2_MSM8998_DIR', str(src))).resolve()
    basetools = Path(os.environ.get('XZPIOS_EDK_TOOLS_PATH', str(edk2 / 'BaseTools'))).resolve()
    gcc_prefix = os.environ.get('XZPIOS_AARCH64_GCC_PREFIX', 'aarch64-linux-gnu-')
    py_cmd = os.environ.get('XZPIOS_PYTHON', sys.executable)
    pid1_path = args.pid1 or Path(os.environ['XZPIOS_PID1_MACHO'])

    env = os.environ.copy()
    packages_path = ':'.join(dict.fromkeys([str(edk2), str(src), str(edk2_msm)]))
    env.update(
        BUILD_CC=os.environ.get('BUILD_CC', 'gcc -std=gnu17'),
        EDK_TOOLS_PATH=str(basetools),
        WORKSPACE=str(work / 'workspace'),
        PACKAGES_PATH=packages_path,
        GCC5_AARCH64_PREFIX=gcc_prefix,
        PYTHON_COMMAND=py_cmd,
    )
    (work / 'workspace').mkdir(parents=True, exist_ok=True)
    started = time.time()
    events: list[dict] = []

    def run(cmd: list[str]) -> None:
        with (work / 'build.log').open('ab') as out:
            out.write(('\nCOMMAND ' + repr(cmd) + '\n').encode('utf-8'))
            out.flush()
            p = subprocess.run(cmd, cwd=str(src), env=env, stdout=out, stderr=subprocess.STDOUT, timeout=780)
        events.append({'command': cmd, 'returncode': p.returncode})
        if p.returncode:
            raise RuntimeError('Build command failed: ' + repr(cmd))

    try:
        inc = src / 'SonyProbe/SonyCommon.dsc.inc'
        lines, omitted = [], []
        for line in inc.read_text(encoding='utf-8').splitlines():
            if '|' in line and '.inf' in line:
                name = line.split('|', 1)[1].strip()
                if not any((p / name).is_file() for p in (src, edk2, edk2_msm)):
                    omitted.append(line)
                    continue
            lines.append(line)
        inc.write_text('\n'.join(lines) + '\n', encoding='utf-8')
        (work / 'omitted-unused-library-mappings.json').write_text(json.dumps(omitted, indent=2) + '\n', encoding='utf-8')

        c_tools = basetools / 'Source/C'
        if c_tools.is_dir():
            run(['make', '-C', str(c_tools), f'-j{max(1, args.jobs)}'])
        fork_script = Path(__file__).with_name('edk-metadata-fork.py')
        local_fork = work / 'edk-metadata-fork.py'
        if not local_fork.exists() and fork_script.is_file():
            shutil.copy2(fork_script, local_fork)
        run([
            '/bin/bash', '-c',
            f'source "{edk2 / "edksetup.sh"}" BaseTools && '
            f'"{py_cmd}" "{local_fork}" -n {max(1, args.jobs)} -a AARCH64 -t GCC5 -b DEBUG -p SonyProbe/Sony.dsc',
        ])

        fd = work / 'workspace/Build/SonyResidentProbe/DEBUG_GCC5/FV/MSM8998PKG_UEFI.fd'
        data = bytearray(fd.read_bytes())
        if len(data) != 0x200000 or data[56:60] != b'ARMd':
            raise ValueError('Unexpected FD layout')
        kernel = args.kernel.resolve().read_bytes()
        pid1 = pid1_path.resolve().read_bytes()
        trust = args.trustcache.resolve().read_bytes()
        payload = kernel + pid1 + trust
        payload = payload.ljust((len(payload) + 15) & ~15, b'\x00')
        struct.pack_into('<Q', data, 16, len(data) + len(payload))
        fd.write_bytes(bytes(data))
        image = work / 'Image'
        image.write_bytes(bytes(data) + payload)
        result = {
            'status': 'complete',
            'image_path': str(image),
            'image_sha256': hashlib.sha256(image.read_bytes()).hexdigest(),
            'image_bytes': image.stat().st_size,
            'fd_path': str(fd),
            'fd_sha256': hashlib.sha256(data).hexdigest(),
            'fd_bytes': len(data),
        }
    except Exception as exc:
        result = {'status': 'failed', 'error': repr(exc)}
    result.update(elapsed_seconds=time.time() - started, events=events)
    (work / 'build-result.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(result), flush=True)
    return 0 if result['status'] == 'complete' else 1


if __name__ == '__main__':
    raise SystemExit(main())
