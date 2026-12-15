#!/usr/bin/env python3
"""Multi-core AArch64 GCC build wrapper for SonyProbe SEC/DXE firmware."""
from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import sys

from env_config import CFG


def parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--work', type=Path, required=True)
    ap.add_argument('--kernel', type=Path, required=True)
    ap.add_argument('--trustcache', type=Path, required=True)
    ap.add_argument('--pid1', type=Path, default=CFG.pid1_macho)
    ap.add_argument('--jobs', type=int, default=CFG.jobs)
    return ap.parse_args()


def main() -> int:
    args = parse_args()
    worker = CFG.repo_root / 'uefi/tools/build_worker.py'
    cmd = [
        CFG.python, '-u', str(worker),
        '--work', str(args.work),
        '--kernel', str(args.kernel),
        '--trustcache', str(args.trustcache),
        '--jobs', str(max(1, args.jobs)),
    ]
    if args.pid1 is not None:
        cmd.extend(['--pid1', str(args.pid1)])
    return subprocess.run(cmd, check=False).returncode


if __name__ == '__main__':
    raise SystemExit(main())
