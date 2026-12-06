"""Strictly reassemble project binary carriers exposed by native Linux pstore."""
from __future__ import annotations
import hashlib,re,struct
from collections.abc import Iterable,Mapping

MAGIC=b'XZPAUX1\0'
PAYLOAD_BYTES=3968
MAX_BANKS=192
MAX_BYTES=PAYLOAD_BYTES*MAX_BANKS

def fnv(data: bytes) -> int:
    value=2166136261
    for byte in data:value=((value^byte)*16777619)&0xffffffff
    return value

def _expectations(required_streams: Iterable[int],expected: Mapping[int,Mapping]) -> tuple[set[int],dict]:
    required=list(required_streams)
    if not required or any(type(i) is not int or i not in (1,2,3) for i in required) or len(set(required))!=len(required):
        raise ValueError('Invalid required streams')
    if not isinstance(expected,Mapping) or not set(required)<=set(expected):
        raise ValueError('Missing independent stream expectation')
    checked={}
    for stream,spec in expected.items():
        if type(stream) is not int or stream not in (1,2,3) or not isinstance(spec,Mapping):raise ValueError('Invalid stream expectation')
        size=spec.get('bytes')
        if type(size) is not int or not 0<=size<=MAX_BYTES:raise ValueError('Invalid expected stream length')
        item={'bytes':size}
        if 'sha256' in spec:
            value=spec['sha256']
            if not isinstance(value,str) or re.fullmatch('[0-9a-fA-F]{64}',value) is None:raise ValueError('Invalid expected SHA256')
            item['sha256']=value.lower()
        if 'fnv32' in spec:
            value=spec['fnv32']
            if isinstance(value,str) and re.fullmatch('[0-9a-fA-F]{8}',value):value=int(value,16)
            if type(value) is not int or not 0<=value<=0xffffffff:raise ValueError('Invalid expected FNV32')
            item['fnv32']=value
        if not ({'sha256','fnv32'}&item.keys()):raise ValueError('Missing independent expected digest')
        checked[stream]=item
    return set(required),checked

def decode_carriers(files: Mapping[str,bytes],run_id: bytes,*,
                    required_streams: Iterable[int],expected: Mapping[int,Mapping]) -> dict[int,dict]:
    """Require complete streams matching metadata obtained outside carrier headers.

    Selftests provide independently generated SHA256 values. Runtime callers may
    provide the original byte count and FNV32 from the separately retained
    console manifest. Unknown/missing payloads never imply a passed test.
    """
    if len(run_id)!=16 or not any(run_id):raise ValueError('Invalid expected run ID')
    required,expectations=_expectations(required_streams,expected)
    streams={};used_banks=set()
    for name,raw in files.items():
        match=re.fullmatch(r'dmesg-ramoops-(\d+)',name)
        if not match:continue
        bank=int(match[1])
        if not 0<=bank<MAX_BANKS:raise ValueError('Bank outside verified layout')
        if not raw.startswith(MAGIC):continue
        if len(raw)<64:raise ValueError('Truncated carrier header')
        if raw[8:24]!=run_id:continue
        version,header,stream,index,count,offset,size,total,whole,part=struct.unpack_from('<10I',raw,24)
        if version!=1 or header!=64 or stream not in (1,2,3):raise ValueError('Unsupported carrier')
        if stream not in expectations:raise ValueError('Unexpected stream for this test profile')
        if not 1<=count<=MAX_BANKS or index>=count or total>MAX_BYTES:raise ValueError('Carrier bound')
        expected_count=max(1,(total+PAYLOAD_BYTES-1)//PAYLOAD_BYTES)
        if count!=expected_count or offset!=index*PAYLOAD_BYTES:raise ValueError('Carrier offset/count')
        expected_size=min(PAYLOAD_BYTES,total-offset)
        if expected_size<0 or size!=expected_size or len(raw)!=64+size:raise ValueError('Carrier size')
        payload=raw[64:]
        if fnv(payload)!=part:raise ValueError('Carrier checksum')
        if bank in used_banks:raise ValueError('Duplicate physical bank')
        used_banks.add(bank)
        value=streams.setdefault(stream,{'count':count,'bytes':total,'fnv32':whole,'parts':{},'banks':{}})
        if (count,total,whole)!=(value['count'],value['bytes'],value['fnv32']):raise ValueError('Inconsistent stream metadata')
        if index in value['parts']:raise ValueError('Duplicate stream chunk')
        value['parts'][index]=payload;value['banks'][index]=bank
    if not required<=streams.keys():raise ValueError('Missing required stream')
    for value in streams.values():
        if set(value['parts'])!=set(range(value['count'])):raise ValueError('Missing stream chunk')
        data=b''.join(value['parts'][i] for i in range(value['count']))
        if len(data)!=value['bytes'] or fnv(data)!=value['fnv32']:raise ValueError('Complete stream checksum')
        value['data']=data;value['sha256']=hashlib.sha256(data).hexdigest();del value['parts']
    for stream,value in streams.items():
        independent=expectations[stream]
        if value['bytes']!=independent['bytes']:raise ValueError('Independent stream length mismatch')
        for digest in ('sha256','fnv32'):
            if digest in independent and value[digest]!=independent[digest]:raise ValueError('Independent stream digest mismatch')
        value['independent_expectation_verified']=True
    return streams
