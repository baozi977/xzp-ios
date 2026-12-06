"""Validate runtime aux streams against the independent retained-console manifest.

Partial results preserve individually valid streams; they never constitute an
accepted runtime or desktop. Physical/QEMU source remains explicit in PNG data.
"""
from __future__ import annotations
import re,zlib
from m2_aux_transport import MAGIC,PAYLOAD_BYTES,MAX_BYTES,decode_carriers,fnv
from m2_log_transport import decode_zlib
from m3_return_frame import decode_png

RAW_LOG_MAX=4*1024*1024

class RuntimeAuxError(ValueError):
    def __init__(self,result):
        self.result=result
        super().__init__('; '.join(result['errors']))

def _unique(pattern,console,label,prefix):
    found=list(re.finditer(pattern,console,re.M))
    if len(found)!=1 or len(re.findall(rb'^'+re.escape(prefix),console,re.M))!=1:
        raise ValueError('Missing/duplicate/malformed '+label)
    return found[0]

def _stream_files(files,run_id,stream):
    selected={}
    for name,raw in files.items():
        if not re.fullmatch(r'dmesg-ramoops-\d+',name):continue
        if raw.startswith(MAGIC) and raw[8:24]==run_id and len(raw)>=36:
            if int.from_bytes(raw[32:36],'little')==stream:selected[name]=raw
    return selected


def _completed_frame(console,run_id,origin,panel_hash,kernel_log):
    pattern=(rb'^S2_COMPLETED_FRAME_EXPORT run=([0-9a-f]{32}) epoch=(\d+) frame=(\d+) time_ns=(\d+)'
      rb' surface=(\d+) sequence=(\d+) intent=(\d+) generation=(\d+) pixel_fnv32=([0-9a-fA-F]{8})'
      rb' selection=last-nonblack-visible source=(sony-completed-frame|qemu-synthetic-selftest)\r?$')
    match=_unique(pattern,console,'completed-frame export',b'S2_COMPLETED_FRAME_EXPORT ')
    if match[1].decode()!=run_id.hex() or match[10].decode()!=origin:
        raise ValueError('Completed-frame run or source differs')
    values=[int(match[i]) for i in range(2,9)]
    epoch,frame,time_ns,surface,sequence,intent,generation=values
    checksum=int(match[9],16)
    if not 0<epoch<=0xffffffff or not 0<frame<=0xffffffffffffffff or not 0<time_ns<=0xffffffffffffffff:
        raise ValueError('Completed-frame epoch/frame/time outside bounds')
    if not 0<surface<=0xffffffff or not 0<sequence<=0xffffffff or intent not in (0,6) or not 0<generation<=0xfffffffe or generation&1:
        raise ValueError('Completed-frame native submit or publication is invalid')
    if checksum!=panel_hash:raise ValueError('Completed-frame pixel hash differs from exported PNG')
    row=dict(run_id=run_id.hex(),epoch=epoch,frame=frame,time_ns=time_ns,surface=surface,
      sequence=sequence,intent=intent,generation=generation,pixel_fnv32=checksum,
      selection='last-nonblack-visible',source=origin,native_producer_matched=False)
    if origin=='sony-completed-frame':
        if not kernel_log:raise ValueError('Completed-frame native producer log is unavailable')
        p=(rb'^SONY_COMPLETED_FRAME run=([0-9a-f]{32}) epoch=(\d+) frame=(\d+) time_ns=(\d+)'
          rb' surface=(\d+) sequence=(\d+) intent=(\d+) generation=(\d+) pixel_fnv32=([0-9a-fA-F]{8})'
          rb' source_row_bytes=(\d+) source_format=([0-9a-fA-F]+) selection=last-nonblack-visible\r?$')
        all_rows=list(re.finditer(p,kernel_log,re.M))
        selected=[m for m in all_rows if int(m[3])==frame]
        if len(selected)!=1:raise ValueError('Completed-frame native producer missing or duplicated')
        native=selected[0]
        if native[1].decode()!=run_id.hex() or [int(native[i]) for i in range(2,9)]!=values or int(native[9],16)!=checksum:
            raise ValueError('Completed-frame native producer disagrees with independent export')
        stride,fmt=int(native[10]),int(native[11],16)
        if not 4320<=stride<=65536 or stride&3 or fmt!=0x42475241:
            raise ValueError('Completed-frame original IOSurface format/stride differs')
        row.update(native_producer_matched=True,source_row_bytes=stride,source_pixel_format=fmt)
    return row

def decode_runtime(files,run_id,*,console=None,required_streams=(1,2),allow_partial=False):
    """Return streams/data, kernel_log, PNG and metadata; strict failure carries result.

    console is the separate raw console stream, never a carrier-supplied field.
    Consumers which need remaining evidence can pass allow_partial=True or read
    RuntimeAuxError.result and save each individually validated stream.
    """
    required_streams=tuple(required_streams)
    if set(required_streams)!={1,2} or len(required_streams)!=2:raise ValueError('Runtime requires kernel-log and PNG streams')
    if not isinstance(run_id,bytes) or len(run_id)!=16 or not any(run_id):raise ValueError('Invalid runtime run ID')
    if console is None:console=b'\n'.join(v for n,v in files.items() if n.startswith('console-ramoops-'))
    result={'passed':False,'status':'unknown','errors':[],'streams':{},'kernel_log':None,'png':None,
            'image':None,'metadata':{},'kernel_log_verified':False,'png_verified':False,'M2_complete':False,'M3_complete':False}
    errors=result['errors'];metadata=result['metadata']
    if not isinstance(console,bytes) or len(console)>262144:
        errors.append('Independent console outside verified bound')
        if not allow_partial:raise RuntimeAuxError(result)
        return result
    try:
        match=_unique(rb'^S2_AUX_RUN run_id=([0-9a-f]{32})\r?$',console,'runtime run ID',b'S2_AUX_RUN ')
        if match[1].decode()!=run_id.hex():raise ValueError('Independent console run ID differs')
    except ValueError as exc:
        errors.append(str(exc))
        if not allow_partial:raise RuntimeAuxError(result)
        return result
    specs={}
    if len(re.findall(rb'^S2_AUX_STREAM ',console,re.M))!=2:
        errors.append('Missing/duplicate/malformed runtime stream metadata')
    for stream in (1,2):
        try:
            prefix=b'S2_AUX_STREAM stream='+str(stream).encode()+b' '
            match=_unique(rb'^'+prefix+rb'bytes=(\d+) fnv32=([0-9a-fA-F]{8}) slots=(\d+)\r?$',console,'stream'+str(stream)+' metadata',prefix)
            size,checksum,slots=int(match[1]),int(match[2],16),int(match[3])
            if size>MAX_BYTES or slots!=max(1,(size+PAYLOAD_BYTES-1)//PAYLOAD_BYTES):raise ValueError('Independent stream size/slot budget differs')
            specs[stream]={'bytes':size,'fnv32':checksum};metadata['stream'+str(stream)]={'bytes':size,'fnv32':checksum,'slots':slots}
        except ValueError as exc:errors.append('stream'+str(stream)+': '+str(exc))
    if len(specs)==2 and sum(v['slots'] for k,v in metadata.items() if k.startswith('stream'))>192:
        errors.append('Combined runtime streams exceed reserved bank budget')
    for stream,spec in specs.items():
        try:
            rows=decode_carriers(_stream_files(files,run_id,stream),run_id,required_streams=[stream],expected={stream:spec})
            result['streams'][stream]=rows[stream]
        except ValueError as exc:errors.append('stream'+str(stream)+': '+str(exc))
    if set(result['streams'])=={1,2}:
        try:decode_carriers(files,run_id,required_streams=(1,2),expected=specs)
        except ValueError as exc:errors.append('combined runtime streams: '+str(exc))
    try:
        match=_unique(rb'^S2_XNU_LOG_AUX bytes=(\d+) packed=(\d+) fnv32=([0-9a-fA-F]{8}) codec=zlib\r?$',console,'raw kernel metadata',b'S2_XNU_LOG_AUX ')
        raw_bytes,packed_bytes,raw_hash=int(match[1]),int(match[2]),int(match[3],16)
        if not 0<raw_bytes<=RAW_LOG_MAX:raise ValueError('Raw kernel log length outside4MiB')
        metadata['kernel_log']={'bytes':raw_bytes,'packed':packed_bytes,'fnv32':raw_hash}
        if 1 in result['streams']:
            packed=result['streams'][1]['data']
            if len(packed)!=packed_bytes:raise ValueError('Raw kernel packed length differs')
            raw=decode_zlib(packed,raw_bytes)
            if fnv(raw)!=raw_hash:raise ValueError('Raw kernel FNV32 differs')
            result['kernel_log']=raw
            accounting=_unique(rb'^XZPIOS_LOG_ACCOUNTING capacity=(\d+) total=(\d+) dropped=(\d+)\r?$',raw,'kernel log accounting',b'XZPIOS_LOG_ACCOUNTING ')
            metadata['accounting']={'capacity':int(accounting[1]),'total':int(accounting[2]),'dropped':int(accounting[3])}
            if int(accounting[1])!=RAW_LOG_MAX or int(accounting[3])!=0:raise ValueError('Kernel log capacity/dropped gate failed')
            result['kernel_log_verified']=True
    except ValueError as exc:errors.append('kernel log: '+str(exc))
    try:
        match=_unique(rb'^S2_PANEL_PNG_AUX width=1080 height=1920 stride=3240 bytes=(\d+) fnv32=([0-9a-fA-F]{8}) source_fnv32=([0-9a-fA-F]{8}) source=(sony-panel-return|sony-completed-frame|qemu-synthetic-selftest) full_resolution=1 lossless=1\r?$',console,'PNG metadata',b'S2_PANEL_PNG_AUX ')
        png_bytes,png_hash,panel_hash=int(match[1]),int(match[2],16),int(match[3],16)
        origin=match[4].decode();metadata['png']={'bytes':png_bytes,'fnv32':png_hash,'source_bgr_fnv32':panel_hash,'source':origin}
        if 2 in result['streams']:
            png=result['streams'][2]['data']
            if len(png)!=png_bytes or fnv(png)!=png_hash:raise ValueError('Independent PNG length/hash differs')
            image=decode_png(png)
            if image['source_bgr_fnv32']!=panel_hash:raise ValueError('Every decoded pixel does not match source BGR hash')
            if origin=='sony-completed-frame' or b'S2_COMPLETED_FRAME_EXPORT ' in console:
                metadata['completed_frame']=_completed_frame(console,run_id,origin,panel_hash,result['kernel_log'])
            result['png']=png;result['image']={**image,'source':origin,'synthetic_selftest':origin=='qemu-synthetic-selftest','correct_18_7_10_desktop_verified':False,'owner_confirmation':'pending'}
            result['png_verified']=True
    except (ValueError,zlib.error) as exc:errors.append('PNG: '+str(exc))
    if result['kernel_log'] is None:errors.append('Required complete kernel log unavailable')
    if result['png'] is None:errors.append('Required complete PNG unavailable')
    result['passed']=not errors;result['status']='complete' if not errors else 'unknown'
    if errors and not allow_partial:raise RuntimeAuxError(result)
    return result


def require_physical_runtime_image(decoded, run_id, epoch=None):
    image = decoded.get('image') or {}
    if image.get('synthetic_selftest') is not False:
        raise ValueError('Physical runtime requires Sony panel evidence')
    if image.get('source') == 'sony-panel-return':
        return True
    if image.get('source') != 'sony-completed-frame':
        raise ValueError('Physical runtime requires Sony panel evidence')
    cf = decoded.get('metadata', {}).get('completed_frame', {})
    if cf.get('native_producer_matched') is not True or cf.get('run_id') != run_id:
        raise ValueError('Physical completed frame lacks matching native producer')
    if type(epoch) is not int or cf.get('epoch') != epoch:
        raise ValueError('Physical completed frame epoch differs from this run')
    if cf.get('source') != 'sony-completed-frame' or cf.get('pixel_fnv32') != image.get('source_bgr_fnv32'):
        raise ValueError('Physical completed frame image binding differs')
    return True
