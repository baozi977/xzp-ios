from hashlib import sha256
import struct

POSTER_CACHE = '/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64.54'
POSTER_BASE = 0x2484cc000
POSTER_SHA = 'e0e2f52373086b612c923a414b9fdb2e81909bcdd1621d3914d78416cb45e278'
POSTER_ADDR = 0x249404eb8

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


def _compile_ob_blob():
    import tempfile
    from pathlib import Path
    from project.firmware.patches.system_ui import compile_fallback

    with tempfile.TemporaryDirectory(prefix='ob-fallback-') as tmp:
        return compile_fallback(Path(tmp))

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
    cache = {
        'path': POSTER_CACHE,
        'source_sha256': POSTER_SHA,
        'derived_sha256': sha256(patched).hexdigest(),
        'cdhash': cdhash.hex(),
        'payload_bytes': 4,
    }
    hook = {
        'cache_path': POSTER_CACHE,
        'api': 'PFFileProtectionNoneResourceValues',
        'address': hex(POSTER_ADDR),
        'before': '44008052',
        'after': '24008052',
    }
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
        if command == 0x19 and original[pos+8:pos+24].rstrip(b'\0') == b'__TEXT':
            base, length = struct.unpack_from('<QQ', original, pos+24)
            text_end = base + length
        pos += size
    assert fw_uuid == OB_FRAMEWORK_UUID and text_end == OB_PADDING_START
    assert original[OB_HOOK-OB_BASE:OB_HOOK-OB_BASE+4] == OB_HOOK_BEFORE
    assert original[OB_PADDING_START-OB_BASE:OB_PADDING_END-OB_BASE] == bytes(OB_PADDING_END - OB_PADDING_START)
    ob_blob = _compile_ob_blob()
    patched = bytearray(original)
    patched[OB_CAVE-OB_BASE:OB_CAVE-OB_BASE+len(ob_blob)] = ob_blob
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
    cache = {
        'path': OB_CACHE,
        'source_sha256': OB_SHA,
        'derived_sha256': sha256(patched).hexdigest(),
        'cdhash': cdhash.hex(),
        'payload_bytes': len(ob_blob),
    }
    hook = {
        'cache_path': OB_CACHE,
        'api': 'OBDevice_onboarding_template_fallback',
        'address': hex(OB_HOOK),
        'before': OB_HOOK_BEFORE.hex(),
        'after': hook_after.hex(),
        'dictation_ret_va': hex(af_va),
        'dictation_after': 'c0035fd6',
    }
    return cache, hook, cdhash, updated
