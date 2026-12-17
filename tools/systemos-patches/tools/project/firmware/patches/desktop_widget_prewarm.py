"""Defer eager widget-picker prewarm and force rectangular LegacyPhone status bar (no rdar:45025538 red bar)."""

from hashlib import sha256
import struct


def patch_widget_prewarm(image, resign_cache, block_size):
    path = '/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64.25'
    source_hash = 'fbdc942c9e85c423b7432426021dde77510731eda454f899d1741d8857889d98'
    original = image.read_file(path)
    assert sha256(original).hexdigest() == source_hash

    patches = [
        {
            'api': 'defer_widget_picker_prewarm',
            'address': 0x1d1e7f5d4,
            'offset': 0x52af5d4,
            'expected_window': (0x946cc2b8, 0xaa1303e0, 0x940d255b, 0xa9427bfd),
            'before': 0x940d255b,
            'after': 0xd503201f,
        },
        {
            'api': 'phone_statusbar_legacy_provider',
            'address': 0x1d1dc912c,
            'offset': 0x51f912c,
            'expected_window': (0x91127501, 0x946f96d7, 0x36000100, 0xaa1403e0),
            'before': 0x36000100,
            'after': 0x14000008,
        },
        {
            'api': 'statusbar_fallback_to_legacy_phone',
            'address': 0x1d1d5f11c,
            'offset': 0x518f11c,
            'expected_window': (0x94713ef4, 0xf00e1448, 0xf9434100, 0x94713ed0),
            'before': 0xf9434100,
            'after': 0xf9434500,
        },
    ]

    patched = bytearray(original)
    subpatches = []
    for entry in patches:
        off = entry['offset']
        window = struct.unpack_from('<4I', original, off - 8)
        assert window == entry['expected_window'], (entry['api'], [hex(x) for x in window])
        assert window[2] == entry['before']
        struct.pack_into('<I', patched, off, entry['after'])
        subpatches.append({
            'api': entry['api'],
            'address': hex(entry['address']),
            'offset': hex(off),
            'before': hex(entry['before']),
            'after': hex(entry['after']),
        })

    signature, cdhash = resign_cache(original, patched)
    signature_offset, = struct.unpack_from('<Q', original, 40)
    patched[signature_offset:] = signature
    for p in range(0, len(original), block_size):
        old, new = original[p:p + block_size], patched[p:p + block_size]
        if old != new:
            image.patch_file(path, p, old, new)
    updated = image.rehash_file(path)
    assert image.read_file(path) == patched
    assert resign_cache(bytes(patched), patched) == (signature, cdhash)
    cache = {
        'path': path,
        'source_sha256': source_hash,
        'derived_sha256': sha256(patched).hexdigest(),
        'cdhash': cdhash.hex(),
        'payload_bytes': 12,
    }
    hook = {
        'cache_path': path,
        'api': 'defer_widget_picker_prewarm_and_legacy_phone_statusbar',
        'address': hex(patches[0]['address']),
        'before': hex(patches[0]['before']),
        'after': hex(patches[0]['after']),
        'subpatches': subpatches,
    }
    return cache, hook, cdhash, updated
