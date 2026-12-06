"""Verify a complete lossless post-XNU Sony raster exported before menu repaint."""
from __future__ import annotations
import argparse,base64,binascii,hashlib,json,re,struct,zlib
from pathlib import Path

W,H,STRIDE=1080,1920,3240
RAW_BYTES=H*(STRIDE+1)
# Shared 192-slot binary channel budget; full native raster remains unchanged.
MAX_IMAGE_BYTES=192*3968
BEGIN=re.compile(rb'S2_PANEL_PNG_BEGIN width=1080 height=1920 stride=3240 bytes=(\d+) fnv32=([0-9a-fA-F]{8}) source_fnv32=([0-9a-fA-F]{8}) source=(sony-panel-return|qemu-synthetic-selftest) full_resolution=1 lossless=1\r?\n')

def fnv(data:bytes)->int:
    h=2166136261
    for b in data:h=((h^b)*16777619)&0xffffffff
    return h

def decode_png(png:bytes)->dict:
    if not 57<=len(png)<=MAX_IMAGE_BYTES or png[:8]!=b'\x89PNG\r\n\x1a\n':raise ValueError('Invalid PNG size/signature')
    at=8;chunks=[]
    while at<len(png):
        if at+12>len(png):raise ValueError('Truncated PNG chunk')
        n=struct.unpack_from('>I',png,at)[0]
        if n>len(png)-at-12:raise ValueError('PNG chunk length')
        kind=png[at+4:at+8];data=png[at+8:at+8+n]
        crc=struct.unpack_from('>I',png,at+8+n)[0]
        if binascii.crc32(kind+data)&0xffffffff!=crc:raise ValueError('PNG CRC mismatch')
        chunks.append((kind,data));at+=n+12
    if [k for k,_ in chunks]!=[b'IHDR',b'IDAT',b'IEND']:raise ValueError('Unexpected PNG structure')
    if chunks[0][1]!=struct.pack('>IIBBBBB',W,H,8,2,0,0,0) or chunks[2][1]:raise ValueError('Unexpected PNG canvas/type/end')
    decoder=zlib.decompressobj();raw=decoder.decompress(chunks[1][1],RAW_BYTES+1)
    if len(raw)!=RAW_BYTES or not decoder.eof or decoder.unused_data or decoder.unconsumed_tail:
        raise ValueError('PNG zlib size/termination mismatch')
    rgb=bytearray(W*H*3);hash_bgr=2166136261
    for y in range(H):
        source=y*(STRIDE+1);kind=raw[source];start=y*STRIDE
        if kind not in (0,1,2):raise ValueError('Unsupported PNG filter')
        for x in range(STRIDE):
            predictor=rgb[start+x-3] if kind==1 and x>=3 else rgb[start+x-STRIDE] if kind==2 and y else 0
            rgb[start+x]=(raw[source+1+x]+predictor)&255
        for x in range(0,STRIDE,3):
            for c in (2,1,0):hash_bgr=((hash_bgr^rgb[start+x+c])*16777619)&0xffffffff
    return {'source_bgr_fnv32':hash_bgr,'rgb_sha256':hashlib.sha256(rgb).hexdigest(),'full_resolution':[W,H],'every_pixel_decoded':True}

def extract(raw:bytes)->dict:
    if len(raw)>8*1024*1024:raise ValueError('Log exceeds extraction bound')
    starts=list(BEGIN.finditer(raw))
    if len(starts)!=1 or raw.count(b'S2_PANEL_PNG_BEGIN ')!=1 or raw.count(b'S2_PANEL_PNG_END ')!=1:
        raise ValueError('Missing/duplicate/malformed image framing')
    start=starts[0];count=int(start[1]);expected=int(start[2],16);source_hash=int(start[3],16)
    if not 57<=count<=MAX_IMAGE_BYTES:raise ValueError('Declared PNG size bound')
    ends=list(re.finditer(rb'S2_PANEL_PNG_END bytes=(\d+) fnv32=([0-9a-fA-F]{8})\r?\n',raw[start.end():]))
    if len(ends)!=1 or int(ends[0][1])!=count or int(ends[0][2],16)!=expected:raise ValueError('PNG framing identity mismatch')
    body=raw[start.end():start.end()+ends[0].start()].replace(b'\r\n',b'\n')
    lines=body.splitlines()
    if not lines or any(not 0<len(line)<=128 or len(line)%4 or re.fullmatch(rb'[A-Za-z0-9+/=]+',line) is None for line in lines):
        raise ValueError('Invalid PNG base64 lines')
    if any(len(line)!=128 for line in lines[:-1]):raise ValueError('Non-final PNG line length')
    png=base64.b64decode(b''.join(lines),validate=True)
    if len(png)!=count or fnv(png)!=expected:raise ValueError('PNG transport integrity mismatch')
    decoded=decode_png(png)
    if decoded['source_bgr_fnv32']!=source_hash:raise ValueError('Decoded pixels differ from complete source raster')
    native=list(re.finditer(rb'SONY_NATIVE_DISPLAY_FRAME frame=(\d+) time_ns=(\d+) fresh_pp=300 fnv32=([0-9a-fA-F]+) full_bytes=6220800 native_vbl=\d+ visible=1 surface=([1-9]\d*) sequence=(\d+) intent=0\r?\n',raw[:start.start()]))
    last=native[-1] if native else None;origin=start[4].decode();real=origin=='sony-panel-return'
    return {'data':png,'source':origin,'png_bytes':count,'png_sha256':hashlib.sha256(png).hexdigest(),
            'source_bgr_fnv32':f'{source_hash:08x}','rgb_sha256':decoded['rgb_sha256'],
            'full_resolution':[W,H],'lossless_source_pixels_verified':True,'synthetic_selftest':not real,
            'last_recorded_native_content_frame':int(last[1]) if last else None,
            'matches_last_recorded_native_content_hash':bool(real and last and int(last[3],16)==source_hash),
            'correct_18_7_10_desktop_verified':False,'owner_confirmation':'pending','optical_panel_observation':False,'M3_accepted':False,
            'scope':'All pixels of the retained raster after XNU return and before menu repaint; source identity and desktop require their own evidence'}

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('capture',type=Path);a=p.parse_args()
    result=extract((a.capture/'entry-log.txt').read_bytes());png=result.pop('data')
    name='return-frame.png' if not result['synthetic_selftest'] else 'return-frame.synthetic-selftest.png'
    (a.capture/name).write_bytes(png);result['image_file']=name
    (a.capture/'return-frame.json').write_text(json.dumps(result,indent=2)+'\n',encoding='utf-8')
    print(json.dumps(result,indent=2))
