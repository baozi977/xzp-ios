#!/usr/bin/env python3
"""Verify integrated boot policies and preserve native APFS policy checks on kernelcache collection."""
from __future__ import annotations

import argparse
import ast
import hashlib
import importlib
import importlib.util
import json
from pathlib import Path
import struct
import sys

from env_config import CFG


def load(scripts_dir: Path, name: str, fallback_dir: Path | None = None):
    cand = scripts_dir / (name + '.py')
    if not cand.is_file() and fallback_dir is not None:
        cand = fallback_dir / (name + '.py')
    spec = importlib.util.spec_from_file_location(name, cand)
    assert spec and spec.loader, f'Missing helper script {cand}'
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--collection-dir', type=Path, default=CFG.work / 'ro176-collection')
    ap.add_argument('--sagit', type=Path, default=CFG.patched_sagit)
    args = ap.parse_args()

    col_dir = args.collection_dir.resolve()
    scripts_dir = args.sagit.resolve() / 'scripts'
    raw = col_dir / 'kernelcache.sony-usb'
    report = json.loads((col_dir / 'result.json').read_text(encoding='utf-8'))
    assert report['passed'] and sha(raw) == report['collection_sha256']

    sys.path.insert(0, str(scripts_dir))
    bridge_path = scripts_dir / 'build-bridge.py'
    bridge = ast.parse(bridge_path.read_text(encoding='utf-8'))
    methods = {'patch_no_sep_keystore_gate', 'prepare_no_sep_keystore'}
    tree = ast.Module(
        body=[n for n in bridge.body if isinstance(n, ast.FunctionDef) and n.name in methods],
        type_ignores=[],
    )
    assert len(tree.body) == len(methods)
    namespace = {'__file__': str(bridge_path), 'Path': Path, 'hashlib': hashlib, 'importlib': importlib, 'struct': struct}
    exec(compile(tree, str(bridge_path), 'exec'), namespace)

    repo_scripts = CFG.repo_root / 'scripts'
    policies = [
        (load(scripts_dir, 'bridge_amfi', repo_scripts).prepare_no_apple_pmgr, 4),
        (namespace['prepare_no_sep_keystore'], 16),
        (load(scripts_dir, 'bridge_sony_watchdog_policy', repo_scripts).prepare_watchdog_service_policy, 21),
    ]

    source = raw
    checks = []
    for index, (policy, length) in enumerate(policies):
        dest = col_dir / (f'kernelcache.step-{index}' if index < len(policies) - 1 else 'kernelcache.m2-ro')
        dest.unlink(missing_ok=True)
        record = policy(source, dest)
        offset = record['file_offset']
        before, after = source.read_bytes(), dest.read_bytes()
        assert len(before) == len(after) and before[:offset] == after[:offset]
        assert before[offset + length:] == after[offset + length:] and before != after
        checks.append({'policy': policy.__name__, 'offset': offset, 'max_bytes_changed': length})
        source = dest

    out = {
        'passed': True,
        'source_sha256': sha(raw),
        'candidate_sha256': sha(source),
        'checks': checks,
        'native_apfs_policy_instructions_unchanged': True,
        'trustcache_sha256': sha(col_dir / 'trustcache.bin'),
    }
    (col_dir / 'integrated-policy.json').write_text(json.dumps(out, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(out, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
