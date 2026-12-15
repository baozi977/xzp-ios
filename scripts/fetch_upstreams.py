#!/usr/bin/env python3
"""Fetch and verify pinned upstream sources and build tarballs from upstreams.lock.json."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import urllib.request

from env_config import CFG


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def git_head(repo: Path) -> str:
    return subprocess.check_output(['git', '-C', str(repo), 'rev-parse', 'HEAD'], text=True).strip()


def fetch_tarball(name: str, entry: dict, dest_dir: Path, mirror: Path | None, verify_only: bool, dry_run: bool) -> dict:
    url = entry.get('archive_url') or entry['url']
    fname = entry['archive']
    expected_sha = entry.get('sha256')
    target = dest_dir / fname
    if not target.is_file() and mirror is not None:
        cand = mirror / fname
        if cand.is_file():
            if dry_run:
                return {'name': name, 'action': f'copy-mirror {cand} -> {target}'}
            dest_dir.mkdir(parents=True, exist_ok=True)
            shutil.copy2(cand, target)
    if not target.is_file():
        if verify_only:
            return {'name': name, 'ok': False, 'error': f'missing {target}'}
        if dry_run:
            return {'name': name, 'action': f'download {url} -> {target}'}
        dest_dir.mkdir(parents=True, exist_ok=True)
        print(f'[fetch] downloading {url} -> {target}', flush=True)
        urllib.request.urlretrieve(url, target)
    actual_sha = sha256_file(target) if target.is_file() else ''
    if expected_sha and actual_sha != expected_sha:
        return {'name': name, 'ok': False, 'error': f'sha256 mismatch: {actual_sha} != {expected_sha}'}
    return {'name': name, 'ok': True, 'path': str(target), 'sha256': actual_sha}


def fetch_git(name: str, entry: dict, dest_dir: Path, mirror: Path | None, verify_only: bool, dry_run: bool) -> dict:
    url = entry['url']
    commit = entry.get('commit') or entry.get('tag')
    target = dest_dir / name
    if not (target / '.git').exists():
        if mirror is not None and (mirror / name / '.git').exists():
            if dry_run:
                return {'name': name, 'action': f'clone-local {mirror / name} -> {target}'}
            subprocess.run(['git', 'clone', str(mirror / name), str(target)], check=True)
        elif verify_only:
            return {'name': name, 'ok': False, 'error': f'missing git repo {target}'}
        elif dry_run:
            return {'name': name, 'action': f'git clone {url} @ {commit} -> {target}'}
        else:
            dest_dir.mkdir(parents=True, exist_ok=True)
            subprocess.run(['git', 'clone', url, str(target)], check=True)
            if commit:
                subprocess.run(['git', '-C', str(target), 'checkout', commit], check=True)
    if verify_only or (target / '.git').exists():
        head = git_head(target)
        expected = entry.get('commit')
        if expected and head != expected:
            return {'name': name, 'ok': False, 'error': f'commit mismatch: {head} != {expected}'}
        return {'name': name, 'ok': True, 'path': str(target), 'commit': head}
    return {'name': name, 'ok': True}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--lock', type=Path, default=CFG.repo_root / 'upstreams.lock.json')
    ap.add_argument('--out', type=Path, default=CFG.upstreams)
    ap.add_argument('--component', action='append', default=[], help='Limit to specific component keys')
    ap.add_argument('--use-local-mirror', type=Path, default=None, help='Local cache directory of tarballs/repos')
    ap.add_argument('--verify-only', action='store_true')
    ap.add_argument('--dry-run', action='store_true')
    args = ap.parse_args()

    lock = json.loads(args.lock.read_text(encoding='utf-8'))
    wanted = set(args.component)
    results = []

    if not wanted or 'go_apfs_v2' in wanted:
        vendored = CFG.repo_root / lock['upstreams']['go_apfs_v2']['vendored_path']
        results.append({
            'name': 'go_apfs_v2',
            'ok': vendored.is_dir() and (vendored / 'go.mod').is_file(),
            'vendored': str(vendored),
            'note': lock['upstreams']['go_apfs_v2']['upstream_status'],
        })

    git_items = {
        k: v for k, v in lock['upstreams'].items()
        if isinstance(v, dict) and 'url' in v and k not in ('go_apfs_v2', 'apple_xnu')
    }
    git_items.update(lock['upstreams'].get('edk2_msm8998_submodules', {}))

    tar_items = {'apple_xnu': lock['upstreams']['apple_xnu']}
    for k, v in lock['upstreams'].items():
        if isinstance(v, dict) and 'archive' in v and k != 'apple_xnu':
            tar_items[k] = v
    tar_items.update(lock.get('build_tarballs', {}))

    for name, entry in sorted(tar_items.items()):
        if wanted and name not in wanted:
            continue
        results.append(fetch_tarball(name, entry, args.out / 'tarballs', args.use_local_mirror, args.verify_only, args.dry_run))

    for name, entry in sorted(git_items.items()):
        if wanted and name not in wanted:
            continue
        results.append(fetch_git(name, entry, args.out / 'git', args.use_local_mirror, args.verify_only, args.dry_run))

    print(json.dumps(results, indent=2), flush=True)
    failed = [r for r in results if not r.get('ok', True)]
    if failed:
        print(f'ERROR: {len(failed)} upstream check(s) failed', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
