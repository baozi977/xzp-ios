"""Apply the existing Sony boot policies to the integrated USB collection."""

import ast
import hashlib
import importlib.util
import json
from pathlib import Path
import struct
import sys


R = Path('/opt/xzpios-lab/ios18/m2-20261031')
S = R.parent / 'm0-20261029/source/scripts'
D = R / 'usb-20261202-dual-ro165'
raw = D / 'kernelcache.sony-usb'


def load(name):
    spec = importlib.util.spec_from_file_location(name, S / (name + '.py'))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


sys.path.insert(0, str(S))
report = json.loads((D / 'result.json').read_text())
assert report['passed'] and sha(raw) == report['collection_sha256']
baseline = R / 'ro83'
bridge_path = S / 'build-bridge.py'
bridge = ast.parse(bridge_path.read_text())
methods = {'patch_no_sep_keystore_gate', 'prepare_no_sep_keystore'}
tree = ast.Module(body=[node for node in bridge.body
                        if isinstance(node, ast.FunctionDef) and node.name in methods], type_ignores=[])
assert len(tree.body) == len(methods)
namespace = {'__file__': str(bridge_path), 'Path': Path, 'hashlib': hashlib,
             'importlib': importlib, 'struct': struct}
exec(compile(tree, str(bridge_path), 'exec'), namespace)
policies = [
    (load('bridge_amfi').prepare_no_apple_pmgr, 4),
    (namespace['prepare_no_sep_keystore'], 16),
    (load('bridge_sony_watchdog_policy').prepare_watchdog_service_policy, 21),
]

source = raw
checks = []
for index, (policy, length) in enumerate(policies):
    dest = D / (f'kernelcache.step-{index}' if index < len(policies) - 1 else 'kernelcache.m2-ro')
    assert not dest.exists()
    record = policy(source, dest)
    offset = record['file_offset']
    before, after = source.read_bytes(), dest.read_bytes()
    assert len(before) == len(after) and before[:offset] == after[:offset]
    assert before[offset + length:] == after[offset + length:] and before != after
    checks.append({'policy': policy.__name__, 'offset': offset, 'max_bytes_changed': length})
    source = dest

apfs_check = (baseline / 'verify_apfs_guard.py').read_text()
for old, new in (
    ("for label in ['ro09', 'ro83']:", f"for label in ['ro09', '{D.name}']:"),
    ("images['ro83']", f"images['{D.name}']"),
    ("R/'ro83/apfs-guard-preserved.json'", f"R/'{D.name}/apfs-guard-preserved.json'"),
):
    assert apfs_check.count(old) == 1
    apfs_check = apfs_check.replace(old, new)
exec(compile(apfs_check, str(baseline / 'verify_apfs_guard.py'), 'exec'), {})
apfs = json.loads((D / 'apfs-guard-preserved.json').read_text())
assert apfs['passed'] and apfs['native_apfs_policy_instructions_unchanged']
(D / 'integrated-policy.json').write_text(json.dumps({
    'passed': True, 'source_sha256': sha(raw), 'candidate_sha256': sha(source),
    'checks': checks, 'native_apfs_policy_instructions_unchanged': True,
    'trustcache_sha256': sha(D / 'trustcache.bin'),
    'cdc_enabled_in_boot_device_tree': False, 'physical_usb_tested': False,
}, indent=2) + '\n')
