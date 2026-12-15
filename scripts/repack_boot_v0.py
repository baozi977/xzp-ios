"""Repack a captured Android boot-v0 image with a new Image.gz-dtb.

Preserves the complete original header page, ramdisk and secondary payload;
updates only kernel size and the Android SHA-1 image ID. No device operations.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import zlib

def digest(components):
    h=hashlib.sha1()
    for data in components:
        h.update(data);h.update(struct.pack('<I',len(data)))
    return h.digest()+b'\0'*12

def repack(original,kernel):
    if len(original)<1632 or original[:8]!=b'ANDROID!':raise ValueError('Not an Android boot image')
    fields=struct.unpack_from('<10I',original,8)
    ks,ka,rs,ra,ss,sa,tags,page,version,os_version=fields
    if version!=0 or page not in [2048,4096,8192,16384]:raise ValueError('Only verified boot v0 layouts are accepted')
    align=lambda n:(n+page-1)//page*page
    ko=page;ro=ko+align(ks);so=ro+align(rs);end=so+align(ss)
    if end>len(original) or any(original[end:]):raise ValueError('Unexpected nonzero trailer or truncated image')
    old_kernel=original[ko:ko+ks];ramdisk=original[ro:ro+rs];second=original[so:so+ss]
    if original[576:608]!=digest([old_kernel,ramdisk,second]):raise ValueError('Original Android image ID is inconsistent')
    header=bytearray(original[:page])
    struct.pack_into('<I',header,8,len(kernel))
    header[576:608]=digest([kernel,ramdisk,second])
    result=bytearray(header)
    for part in [kernel,ramdisk,second]:
        result.extend(part);result.extend(b'\0'*(-len(part)%page))
    if len(result)>len(original):raise ValueError('New components exceed captured boot partition size')
    used=len(result);result.extend(b'\0'*(len(original)-len(result)))
    metadata={'header_version':0,'page_size':page,'partition_size':len(original),'used_bytes':used,
        'kernel_size':len(kernel),'kernel_sha256':hashlib.sha256(kernel).hexdigest(),
        'ramdisk_sha256':hashlib.sha256(ramdisk).hexdigest(),'ramdisk_preserved':True,
        'load_addresses_preserved':{'kernel':hex(ka),'ramdisk':hex(ra),'second':hex(sa),'tags':hex(tags)},
        'original_sha256':hashlib.sha256(original).hexdigest(),'boot_sha256':hashlib.sha256(result).hexdigest()}
    return bytes(result),metadata

def main():
    p=argparse.ArgumentParser();p.add_argument('--original',type=Path,required=True)
    p.add_argument('--kernel',type=Path);p.add_argument('--output',type=Path);p.add_argument('--selftest',action='store_true')
    args=p.parse_args();original=args.original.read_bytes()
    if args.selftest:
        ks=struct.unpack_from('<I',original,8)[0];page=struct.unpack_from('<I',original,36)[0]
        result,meta=repack(original,original[page:page+ks])
        if result!=original:raise ValueError('Captured image round trip is not byte-identical')
        print(json.dumps({'selftest':'byte-identical boot v0 round trip passed','sha256':meta['boot_sha256']}));return
    if not args.kernel or not args.output:raise SystemExit('--kernel and --output required')
    if args.output.exists():raise SystemExit('Refusing to overwrite an existing output')
    kernel=args.kernel.read_bytes();dec=zlib.decompressobj(16+zlib.MAX_WBITS)
    image=dec.decompress(kernel,256*1024*1024)
    if not dec.eof or image[56:60]!=b'ARMd':raise ValueError('Invalid gzip ARM64 Linux Image')
    if not dec.unused_data.startswith(b'\xd0\x0d\xfe\xed'):raise ValueError('Missing appended device tree')
    output,meta=repack(original,kernel)
    args.output.parent.mkdir(parents=True,exist_ok=True);args.output.write_bytes(output)
    args.output.with_suffix('.json').write_text(json.dumps(meta,indent=2))
    print(json.dumps(meta,indent=2))

if __name__=='__main__':main()
