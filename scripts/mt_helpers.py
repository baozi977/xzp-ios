"""4-core multi-threaded helpers for Precision 5510 xzpios builds & verification."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
import struct
import subprocess

CPU_COUNT = os.cpu_count() or 4


def _hash_slice(args: tuple[memoryview, int, int, int]) -> bytes:
    mv, start_page, end_page, limit, page_size = args[0], args[1], args[2], args[3], args[4]
    sha256 = hashlib.sha256
    out = bytearray((end_page - start_page) * 32)
    idx = 0
    for page_idx in range(start_page, end_page):
        off = page_idx * page_size
        end = min(off + page_size, limit)
        out[idx:idx + 32] = sha256(mv[off:end]).digest()
        idx += 32
    return bytes(out)


def sha256_pages_mt(buf: bytes | bytearray | memoryview, limit: int, page_size: int, workers: int = CPU_COUNT) -> bytes:
    """Compute concatenated SHA-256 digests of page-sized slices across multiple threads."""
    total_pages = (limit + page_size - 1) // page_size
    if total_pages == 0:
        return b''
    workers = max(1, min(workers, total_pages))
    mv = memoryview(buf)
    if workers == 1:
        return _hash_slice((mv, 0, total_pages, limit, page_size))
    chunk = (total_pages + workers - 1) // workers
    ranges = [
        (mv, p, min(p + chunk, total_pages), limit, page_size)
        for p in range(0, total_pages, chunk)
    ]
    with ThreadPoolExecutor(max_workers=workers) as pool:
        parts = list(pool.map(_hash_slice, ranges))
    return b''.join(parts)


def resign_cache_mt(original: bytes | bytearray, modified: bytes | bytearray, workers: int = CPU_COUNT) -> tuple[bytes, bytes]:
    """Multi-threaded drop-in equivalent of project.firmware.patches.keybag.resign_cache."""
    off, capacity = struct.unpack_from('<QQ', original, 40)
    if len(original) != len(modified) or off + capacity != len(original):
        raise ValueError('cache signature bounds')
    sig = bytearray(original[off:])
    magic, length, count = struct.unpack_from('>3I', sig)
    if magic != 0xfade0cc0 or length > capacity or count != 3:
        raise ValueError('unsupported cache signature')
    slots = dict(struct.unpack_from('>II', sig, 12 + 8 * i) for i in range(count))
    if set(slots) != {0, 2, 65536}:
        raise ValueError('unsupported cache signing slots')
    at = slots[0]
    cdlen = struct.unpack_from('>I', sig, at + 4)[0]
    cd = bytearray(sig[at:at + cdlen])
    magic, _, version, flags, hashes, ident, special, count, limit = struct.unpack_from('>9I', cd)
    if (magic, version, flags, special, limit) != (0xfade0c02, 0x20400, 2, 2, off):
        raise ValueError('expected native ad-hoc shared-cache CodeDirectory')
    hs, ht, platform, page = struct.unpack_from('4B', cd, 36)
    if (hs, ht, platform, page) != (32, 2, 0, 14) or hashes + count * hs != cdlen:
        raise ValueError('unsupported cache hashing format')
    page_size = 1 << page
    if count != (limit + page_size - 1) >> page:
        raise ValueError('cache code slot count mismatch')
    req = slots[2]
    reqsize = struct.unpack_from('>I', sig, req + 4)[0]
    if (hashlib.sha256(sig[req:req + reqsize]).digest() != cd[hashes - 64:hashes - 32]
            or cd[hashes - 32:hashes] != bytes(32)):
        raise ValueError('cache special-slot mismatch')
    if sig[slots[65536]:slots[65536] + 8] != struct.pack('>II', 0xfade0b01, 8):
        raise ValueError('refuse to retain a nonempty CMS identity')

    old = sha256_pages_mt(original, limit, page_size, workers=workers)
    if cd[hashes:] != old:
        raise ValueError('original cache code-page mismatch')
    name = b'org.darwin.development.shared-cache\0'
    if len(name) > hashes - special * hs - ident:
        raise ValueError('development signing identifier too long')
    cd[ident:hashes - special * hs] = name.ljust(hashes - special * hs - ident, b'\0')
    cd[hashes:] = sha256_pages_mt(modified, limit, page_size, workers=workers)
    sig[at:at + cdlen] = cd
    return bytes(sig), hashlib.sha256(cd).digest()[:20]


def compress_image_gzip_mt(image_bytes: bytes, workers: int = CPU_COUNT) -> bytes:
    """Compress UEFI+kernel Image using all cores via pigz -9 -n, matching repack_boot_v0 header contract."""
    workers = max(1, int(workers))
    proc = subprocess.run(
        ['/usr/bin/pigz', '-9', '-n', '-c', '-p', str(workers)],
        input=image_bytes,
        capture_output=True,
        check=True,
        timeout=180,
    )
    gz = bytearray(proc.stdout)
    if bytes(gz[:4]) != b'\x1f\x8b\x08\x00':
        raise ValueError(f'Unexpected gzip header: {bytes(gz[:4]).hex()}')
    gz[4:8] = bytes(4)
    return bytes(gz)


def run_parallel_tasks(named_callables: dict[str, callable], max_workers: int = CPU_COUNT) -> dict:
    """Execute independent build/verification callables concurrently across CPU cores."""
    workers = max(1, min(max_workers, len(named_callables)))
    with ThreadPoolExecutor(max_workers=workers) as pool:
        futs = {name: pool.submit(fn) for name, fn in named_callables.items()}
        return {name: fut.result() for name, fut in futs.items()}
