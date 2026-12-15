#!/usr/bin/env python3
"""Run EDK II BaseTools build.py with XZPIOS workspace paths from environment."""
from __future__ import annotations

import os
from pathlib import Path
import sys


def main() -> int:
    edk2_dir = Path(os.environ.get('XZPIOS_EDK2_DIR', 'edk2'))
    build_py = edk2_dir / 'BaseTools/Source/Python/build/build.py'
    if not build_py.is_file():
        raise FileNotFoundError(f'EDK2 build.py not found at {build_py}; set XZPIOS_EDK2_DIR')
    base_python = build_py.parents[2]
    sys.path.insert(0, str(base_python))
    src = build_py.read_text(encoding='utf-8').replace('import Main', 'Main')
    code = compile(src, str(build_py), 'exec')
    ns = {'__name__': '__main__', '__file__': str(build_py)}
    exec(code, ns)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
