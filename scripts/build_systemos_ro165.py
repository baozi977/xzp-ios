#!/usr/bin/env python3
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

M2 = Path('/opt/xzpios-lab/ios18/m2-20261031')
LAB = M2.parent
PROJECT = Path('/opt/xzpios')
LLVM = LAB / 'm0-20261029/llvm18/root'
IPHONE = LAB.parent / 'stage3-20261027/toolchain/linux/iphone'

W = M2 / 'dualboot-24g-ro165-20261202'
REF_SRC = M2 / 'desktop-statusbar-policy-ro160/reference'
REF = W / 'reference'
INPUTS = M2 / 'dualboot-24g-ro163-20261201/inputs'

RAW_SYSOS = PROJECT / 'out/ios18-m2/decoded/094-33089-038.dmg'
RAW_SYSOS_SHA = '617c55c3c1b27944a976ae1be22a88068a1e62a157610ddc13d8c8a849e16192'
RAW_CACHE17_SHA = 'e364b2273a68dd28b9bb1e780c4caf2d587b0d32de0b610fc4bc24aea74481b4'

OUT_DIR = W / 'systemos-ro165'
OUT_DMG = OUT_DIR / 'SystemOS-ro165.dmg'
OUT_TC = OUT_DIR / 'desktop-trust-cache-ro165.bin'
OUT_MANIFEST = OUT_DIR / 'manifest.json'

# Pinned 22H374 PosterFoundation (.54)
POSTER_CACHE = '/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64.54'
POSTER_BASE = 0x2484cc000
POSTER_SHA = 'e0e2f52373086b612c923a414b9fdb2e81909bcdd1621d3914d78416cb45e278'
POSTER_ADDR = 0x249404eb8

# Pinned 22H374 OnBoardingKit (.09)
OB_CACHE = '/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64.09'
OB_BASE = 0x19add0000
OB_SHA = '6061adda538cef653e81e88d1e3c12ef855e008d2d209f2f8f87a3bd3bd94807'
OB_FRAMEWORK = 0x19b938000
OB_FRAMEWORK_UUID = 'c0c3892b9f1538c8baed7401cde5b767'
OB_HOOK = 0x19b94f4f4
OB_HOOK_BEFORE = bytes.fromhex('c08b26b0')
OB_CAVE = 0x19b993880
OB_PADDING_START = 0x19b993860
OB_PADDING_END = 0x19b994000
OB_SYMBOLS = {
    'ob_get_type': 0x19b9933c0,
    'ob_get_template': 0x19b992f40,
    'ob_template_for_width': 0x19b94f524,
    'ob_set_template': 0x19b9922e0,
    'ob_home_button_key': 0x1e8ac8648,
    'ob_initializer_resume': OB_HOOK + 4,
}


def sha_file(path: Path) -> str:
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def compile_ob_fallback(work_dir: Path, asm_src: Path) -> bytes:
    work_dir.mkdir(parents=True, exist_ok=True)
    linker = '\n'.join(f'{k} = {v:#x};' for k, v in OB_SYMBOLS.items())
    linker += (
        f'\nSECTIONS {{ . = {OB_CAVE:#x}; .text : {{ *(.text*) }} '
        '/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) } }\n'
    )
    (work_dir / 'fallback.ld').write_text(linker, encoding='utf-8')
    subprocess.run(['clang', '--target=aarch64-none-elf', '-march=armv8-a', '-c',
                    str(asm_src), '-o', str(work_dir / 'fallback.o')], check=True)
    subprocess.run(['ld.lld', '--no-relax', '-T', str(work_dir / 'fallback.ld'),
                    '-e', 'onboarding_template_fallback', str(work_dir / 'fallback.o'),
                    '-o', str(work_dir / 'fallback.elf')], check=True)
    undef = subprocess.check_output(['llvm-nm', '--undefined-only', str(work_dir / 'fallback.elf')]).strip()
    assert not undef, f'unresolved symbols: {undef!r}'
    subprocess.run(['llvm-objcopy', '-O', 'binary', '--only-section=.text',
                    str(work_dir / 'fallback.elf'), str(work_dir / 'fallback.bin')], check=True)
    blob = (work_dir / 'fallback.bin').read_bytes()
    assert 0 < len(blob) <= OB_PADDING_END - OB_CAVE
    return blob


def main() -> int:
    st = shutil.disk_usage(M2)
    print(f'DISK FREE on {M2}: {st.free / (1024**3):.2f} GiB (total {st.total / (1024**3):.2f} GiB)', flush=True)

    assert sha_file(RAW_SYSOS) == RAW_SYSOS_SHA, 'raw SystemOS.dmg SHA mismatch'

    # Prepare isolated reference copy (never mutate desktop-statusbar-policy-ro160/reference)
    if REF.exists():
        shutil.rmtree(REF)
    shutil.copytree(REF_SRC, REF)
    (REF / 'tools/displayctl').mkdir(parents=True, exist_ok=True)
    shutil.copy2(INPUTS / 'onboarding_template_fallback.S', REF / 'tools/displayctl/onboarding_template_fallback.S')

    os.environ['PATH'] = ':'.join(str(p) for p in (LLVM / 'usr/lib/llvm-18/bin', IPHONE / 'bin')) + ':' + os.environ['PATH']
    os.environ['LD_LIBRARY_PATH'] = ':'.join(str(p) for p in (
        LLVM / 'usr/lib/x86_64-linux-gnu', LLVM / 'lib/x86_64-linux-gnu', IPHONE / 'lib',
        LAB.parent / 'stage3-20261027/host-tools/usr/lib/x86_64-linux-gnu',
        PROJECT / 'tools/kext-compat-noble/root/usr/lib/x86_64-linux-gnu',
    ))

    # Drop legacy .17 desktop_persona_policy patch while keeping SonyAksLockState (.40), MKB (.15),
    # widget prewarm + LegacyPhone statusbar (.25), poster-store (.54), and onboarding-template (.09).
    keybag_py = REF / 'tools/project/firmware/patches/keybag.py'
    ktxt = keybag_py.read_text(encoding='utf-8')
    assert 'device_lock_state' in ktxt, 'expected SonyAksLockState already in ro160 reference'
    assert 'patch_widget_prewarm' in ktxt, 'expected widget_prewarm (.25) already in ro160 reference'
    persona_block = (
        "        from .desktop_persona_policy import patch_persona_policy\n"
        "        cache, hook, cdhash, updated = patch_persona_policy(image, resign_cache, BLOCK)\n"
        "        cache_records.append(cache)\n"
        "        hooks.append(hook)\n"
        "        cdhashes.append(cdhash)\n"
        "        changed_hashes += updated\n"
        "        inputs['desktop_persona_policy.py'] = digest(Path(patch_persona_policy.__code__.co_filename).read_bytes()).hex()\n"
    )
    assert ktxt.count(persona_block) == 1, 'expected exact 1 match for persona_block in keybag.py'
    ktxt = ktxt.replace(persona_block, '', 1)
    assert 'desktop_persona_policy' not in ktxt and 'patch_persona_policy' not in ktxt
    persona_file = REF / 'tools/project/firmware/patches/desktop_persona_policy.py'
    if persona_file.exists():
        persona_file.unlink()

    ob_build = W / 'ob-fallback-build'
    if ob_build.exists():
        shutil.rmtree(ob_build)
    ob_blob = compile_ob_fallback(ob_build, INPUTS / 'onboarding_template_fallback.S')
    print(f'Compiled onboarding_template_fallback.S -> {len(ob_blob)} bytes, sha256={sha_bytes(ob_blob)}', flush=True)

    extra_py = REF / 'tools/project/firmware/patches/ro163_poster_and_ob.py'
    extra_py.write_text(f'''from hashlib import sha256
import struct

POSTER_CACHE = {POSTER_CACHE!r}
POSTER_BASE = {POSTER_BASE:#x}
POSTER_SHA = {POSTER_SHA!r}
POSTER_ADDR = {POSTER_ADDR:#x}

OB_CACHE = {OB_CACHE!r}
OB_BASE = {OB_BASE:#x}
OB_SHA = {OB_SHA!r}
OB_FRAMEWORK = {OB_FRAMEWORK:#x}
OB_FRAMEWORK_UUID = {OB_FRAMEWORK_UUID!r}
OB_HOOK = {OB_HOOK:#x}
OB_HOOK_BEFORE = bytes.fromhex({OB_HOOK_BEFORE.hex()!r})
OB_CAVE = {OB_CAVE:#x}
OB_PADDING_START = {OB_PADDING_START:#x}
OB_PADDING_END = {OB_PADDING_END:#x}
OB_BLOB = bytes.fromhex({ob_blob.hex()!r})

def _branch(origin, destination):
    d = destination - origin
    assert d % 4 == 0 and -(1 << 27) <= d < (1 << 27)
    return struct.pack('<I', 0x14000000 | ((d >> 2) & 0x3ffffff))

def patch_poster_store(image, resign_cache, block_size):
    original = image.read_file(POSTER_CACHE)
    assert sha256(original).hexdigest() == POSTER_SHA, 'poster cache sha mismatch'
    offset = POSTER_ADDR - POSTER_BASE
    assert original[offset:offset+4] == bytes.fromhex('44008052'), 'expected MOV W4,#2'
    patched = bytearray(original)
    patched[offset:offset+4] = bytes.fromhex('24008052')  # MOV W4,#1
    signature, cdhash = resign_cache(original, patched)
    sigoff = struct.unpack_from('<Q', original, 40)[0]
    patched[sigoff:] = signature
    for at in range(0, len(original), block_size):
        if original[at:at+block_size] != patched[at:at+block_size]:
            image.patch_file(POSTER_CACHE, at, original[at:at+block_size], patched[at:at+block_size])
    updated = image.rehash_file(POSTER_CACHE)
    assert image.read_file(POSTER_CACHE) == patched
    assert resign_cache(bytes(patched), patched) == (signature, cdhash)
    cache = {{
        'path': POSTER_CACHE,
        'source_sha256': POSTER_SHA,
        'derived_sha256': sha256(patched).hexdigest(),
        'cdhash': cdhash.hex(),
        'payload_bytes': 4,
    }}
    hook = {{
        'cache_path': POSTER_CACHE,
        'api': 'PFFileProtectionNoneResourceValues',
        'address': hex(POSTER_ADDR),
        'before': '44008052',
        'after': '24008052',
    }}
    return cache, hook, cdhash, updated

def patch_onboarding_template(image, resign_cache, block_size):
    original = image.read_file(OB_CACHE)
    assert sha256(original).hexdigest() == OB_SHA, 'ob cache sha mismatch'
    start = OB_FRAMEWORK - OB_BASE
    h = original[start:start+32]
    assert struct.unpack_from('<II', h) == (0xfeedfacf, 0x100000c)
    pos, count, fw_uuid, text_end = start + 32, struct.unpack_from('<I', h, 16)[0], None, None
    for _ in range(count):
        command, size = struct.unpack_from('<II', original, pos)
        if command == 0x1b:
            fw_uuid = original[pos+8:pos+24].hex()
        if command == 0x19 and original[pos+8:pos+24].rstrip(b'\\0') == b'__TEXT':
            base, length = struct.unpack_from('<QQ', original, pos+24)
            text_end = base + length
        pos += size
    assert fw_uuid == OB_FRAMEWORK_UUID and text_end == OB_PADDING_START
    assert original[OB_HOOK-OB_BASE:OB_HOOK-OB_BASE+4] == OB_HOOK_BEFORE
    assert original[OB_PADDING_START-OB_BASE:OB_PADDING_END-OB_BASE] == bytes(OB_PADDING_END - OB_PADDING_START)
    patched = bytearray(original)
    patched[OB_CAVE-OB_BASE:OB_CAVE-OB_BASE+len(OB_BLOB)] = OB_BLOB
    hook_after = _branch(OB_HOOK, OB_CAVE)
    patched[OB_HOOK-OB_BASE:OB_HOOK-OB_BASE+4] = hook_after
    af_va = 0x19c74cc20
    af_off = af_va - OB_BASE
    assert patched[af_off:af_off+8] == bytes.fromhex('ff0301d1fd7b03a9'), patched[af_off:af_off+8].hex()
    patched[af_off:af_off+4] = bytes.fromhex('c0035fd6')
    signature, cdhash = resign_cache(original, patched)
    sigoff = struct.unpack_from('<Q', original, 40)[0]
    patched[sigoff:] = signature
    for at in range(0, len(original), block_size):
        if original[at:at+block_size] != patched[at:at+block_size]:
            image.patch_file(OB_CACHE, at, original[at:at+block_size], patched[at:at+block_size])
    updated = image.rehash_file(OB_CACHE)
    assert image.read_file(OB_CACHE) == patched
    assert resign_cache(bytes(patched), patched) == (signature, cdhash)
    cache = {{
        'path': OB_CACHE,
        'source_sha256': OB_SHA,
        'derived_sha256': sha256(patched).hexdigest(),
        'cdhash': cdhash.hex(),
        'payload_bytes': len(OB_BLOB),
    }}
    hook = {{
        'cache_path': OB_CACHE,
        'api': 'OBDevice_onboarding_template_fallback',
        'address': hex(OB_HOOK),
        'before': OB_HOOK_BEFORE.hex(),
        'after': hook_after.hex(),
        'dictation_ret_va': hex(af_va),
        'dictation_after': 'c0035fd6',
    }}
    return cache, hook, cdhash, updated
''', encoding='utf-8')

    anchor = '        root_hash = image.reseal()'
    assert ktxt.count(anchor) == 1
    addition = '''        from .ro163_poster_and_ob import patch_poster_store, patch_onboarding_template
        for _fn in (patch_poster_store, patch_onboarding_template):
            cache, hook, cdhash, updated = _fn(image, resign_cache, BLOCK)
            cache_records.append(cache)
            hooks.append(hook)
            cdhashes.append(cdhash)
            changed_hashes += updated
        inputs['ro163_poster_and_ob.py'] = digest(Path(patch_poster_store.__code__.co_filename).read_bytes()).hex()
'''
    ktxt = ktxt.replace(anchor, addition + anchor, 1)
    compile(ktxt, str(keybag_py), 'exec')
    keybag_py.write_text(ktxt, encoding='utf-8')

    if OUT_DIR.exists():
        shutil.rmtree(OUT_DIR)
    OUT_DIR.mkdir(parents=True)

    sys.path.insert(0, str(REF / 'tools'))
    from project.firmware.patches.keybag import prepare as prepare_sealed
    from project.firmware.sealed import SealedImage, BLOCK
    from project.firmware.trustcache import module_info

    sealed_dir = OUT_DIR / 'sealed'
    print('Running 5-cache sealed SystemOS preparation (.09, .15, .25, .40, .54; .17 UNTOUCHED)...', flush=True)
    manifest = prepare_sealed(RAW_SYSOS, sealed_dir)

    assert manifest['source_sha256'] == RAW_SYSOS_SHA
    assert len(manifest['caches']) == 5, len(manifest['caches'])
    suffixes = sorted(c['path'].rsplit('.', 1)[-1] for c in manifest['caches'])
    assert suffixes == ['09', '15', '25', '40', '54'], suffixes

    print('Materializing SystemOS-ro165.dmg from raw SystemOS + sealed delta...', flush=True)
    tmp_dmg = OUT_DIR / 'SystemOS-ro165.dmg.tmp'
    shutil.copyfile(RAW_SYSOS, tmp_dmg)
    delta_path = sealed_dir / 'sealed-blocks.bin'
    raw_delta = delta_path.read_bytes()
    magic, length, count = struct.unpack_from('<8sQQ', raw_delta, 0)
    assert magic == b'APFSPAT1' and length == tmp_dmg.stat().st_size and len(raw_delta) == 24 + count * 8200
    with tmp_dmg.open('r+b') as f:
        pos = 24
        for _ in range(count):
            blk = struct.unpack_from('<Q', raw_delta, pos)[0]
            before = raw_delta[pos + 8:pos + 4104]
            after = raw_delta[pos + 4104:pos + 8200]
            f.seek(blk * BLOCK)
            cur = f.read(BLOCK)
            assert cur == before, f'preimage mismatch at block {blk}'
            f.seek(blk * BLOCK)
            f.write(after)
            pos += 8200
        f.flush()
        os.fsync(f.fileno())
    tmp_dmg.replace(OUT_DMG)

    dmg_sha = sha_file(OUT_DMG)
    assert dmg_sha == manifest['derived_sha256'], (dmg_sha, manifest['derived_sha256'])

    chk = SealedImage(OUT_DMG)
    try:
        chk.verify_seal()
        cryptex_uuid = chk.volume_uuid
        for c in manifest['caches']:
            actual = sha_bytes(chk.read_file(c['path']))
            assert actual == c['derived_sha256'], (c['path'], actual, c['derived_sha256'])
        # Explicitly verify .17 is byte-identical to raw original
        cache17_sha = sha_bytes(chk.read_file('/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64.17'))
        assert cache17_sha == RAW_CACHE17_SHA, f'Unexpected modification to .17: {cache17_sha}'
    finally:
        chk.close()

    tc_bytes = (sealed_dir / 'trust-cache.bin').read_bytes()
    tc_info = module_info(tc_bytes)
    assert tc_info['version'] == 1 and tc_info['entries'] == 5, tc_info
    OUT_TC.write_bytes(tc_bytes)

    summary = {
        'passed': True,
        'source_sha256': RAW_SYSOS_SHA,
        'derived_sha256': dmg_sha,
        'cache17_untouched_sha256': cache17_sha,
        'systemos_dmg': str(OUT_DMG),
        'systemos_bytes': OUT_DMG.stat().st_size,
        'cryptex_volume_uuid': cryptex_uuid,
        'trustcache_path': str(OUT_TC),
        'trustcache_sha256': sha_bytes(tc_bytes),
        'trustcache_entries': tc_info['entries'],
        'changed_blocks': count,
        'cache_suffixes': suffixes,
        'caches': manifest['caches'],
        'hooks': manifest['hooks'],
        'source_root_hash': manifest['source_root_hash'],
        'derived_root_hash': manifest['derived_root_hash'],
    }
    OUT_MANIFEST.write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    print(json.dumps({k: summary[k] for k in (
        'passed', 'derived_sha256', 'cache17_untouched_sha256',
        'trustcache_sha256', 'trustcache_entries', 'changed_blocks',
        'cache_suffixes', 'cryptex_volume_uuid'
    )}, indent=2), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
