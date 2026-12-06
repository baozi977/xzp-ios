"""Compute checked Sony loader contracts from exact native payload bytes."""
from __future__ import annotations
import struct
import zlib

SOURCE_BASE=0xec000000
SOURCE_CAPACITIES=(32<<20,64<<20)
# FD at a0000000, payload at a0200000, retained loader stack at a3fc0000.
INITIAL_PAYLOAD_LIMIT=0xa3fc0000-0xa0200000
XNU_BASE=0xa4000000
XNU_QEMU_BYTES=0x10000000
XNU_NATIVE_BYTES=0x44000000
UINT64_MAX=(1<<64)-1

def align(value:int,boundary:int)->int:
    if type(value)is not int or value<0 or value>UINT64_MAX or boundary<=0 or boundary&(boundary-1):
        raise ValueError('Invalid alignment input')
    result=(value+boundary-1)&~(boundary-1)
    if result>UINT64_MAX:raise ValueError('Alignment overflow')
    return result

def interval(base:int,size:int)->tuple[int,int]:
    if type(base)is not int or type(size)is not int or base<0 or size<=0 or base>UINT64_MAX or size>UINT64_MAX-base:
        raise ValueError('Invalid physical interval')
    return base,base+size

def validate_source_ram(capacity:int,banks:list[tuple[int,int]],reserved:list[tuple[int,int]])->None:
    if capacity not in SOURCE_CAPACITIES:raise ValueError('Unsupported source capacity')
    low,high=interval(SOURCE_BASE,capacity)
    memory=[interval(*v)for v in banks];blocked=[interval(*v)for v in reserved]
    if not any(a<=low and high<=b for a,b in memory):raise ValueError('Source window outside declared RAM')
    if any(a<high and low<b for a,b in blocked):raise ValueError('Source window overlaps retained reservation')
    # Keep loader, XNU, display, NVRAM, and retained evidence disjoint.
    owned=[(0xa0000000,0x04000000),(XNU_BASE,XNU_NATIVE_BYTES),
           (0xe8000000,0x01000000),(0xf1000000,0x00080000),(0xffb00000,0x00200000)]
    if any(a<high and low<b for a,b in map(lambda x:interval(*x),owned)):
        raise ValueError('Source window aliases another loader region')

def compute_contract(kernel:bytes,pid1:bytes,trust:bytes,capacity:int|None=None)->dict[str,int]:
    if not kernel or not pid1 or not trust:raise ValueError('Empty native payload')
    if len(kernel)<32:raise ValueError('Truncated Mach-O')
    magic,cpu,_,kind,count,command_bytes,_,_=struct.unpack_from('<8I',kernel)
    if (magic,cpu,kind)!=(0xfeedfacf,0x100000c,2):raise ValueError('Expected arm64 executable collection')
    if not 0<count<=4096 or command_bytes>len(kernel)-32:raise ValueError('Invalid command table')
    at=32;end=32+command_bytes;segments=[];entry=None
    for _ in range(count):
        if at>end-8:raise ValueError('Truncated load command')
        cmd,size=struct.unpack_from('<II',kernel,at)
        if size<8 or size&7 or size>end-at:raise ValueError('Invalid load command span')
        if cmd==0x19:
            if size<72:raise ValueError('Truncated segment')
            vm,span,offset,file_bytes=struct.unpack_from('<4Q',kernel,at+24)
            _,protection,sections,_=struct.unpack_from('<4I',kernel,at+56)
            if sections>(size-72)//80:raise ValueError('Segment section table outside command')
            if file_bytes>len(kernel) or offset>len(kernel)-file_bytes or file_bytes>span:
                raise ValueError('Segment file span outside collection')
            if not span:
                if file_bytes:raise ValueError('File-backed empty segment')
            else:
                _,top=interval(vm,span)
                if any(vm<v+n and v<top for v,n,_,_,_ in segments):raise ValueError('Overlapping VM segments')
                segments.append((vm,span,offset,file_bytes,protection))
        elif cmd==5:
            if entry is not None or size<16+272:raise ValueError('Invalid or duplicate thread entry')
            flavor,words=struct.unpack_from('<II',kernel,at+8)
            if flavor!=6 or words!=68:raise ValueError('Unexpected arm64 thread state')
            entry=struct.unpack_from('<Q',kernel,at+16+256)[0]
        at+=size
    if at!=end or not 0<len(segments)<=32 or entry is None:raise ValueError('Incomplete native layout')
    if not any(v<=entry<v+file_bytes and protection&4 for v,_,_,file_bytes,protection in segments):
        raise ValueError('Entry outside executable file-backed segment')
    virtual=min(v for v,_,_,_,_ in segments)&~0x1fffff
    segment_end=max(v+n for v,n,_,_,_ in segments)-virtual
    if segment_end>XNU_QEMU_BYTES:raise ValueError('Collection outside shared physical smoke-test window')
    payload=align(len(kernel)+len(pid1)+len(trust),16)
    if payload>INITIAL_PAYLOAD_LIMIT:raise ValueError('Initial payload overlaps retained loader stack')
    if capacity is None:
        capacity=next((n for n in SOURCE_CAPACITIES if payload<=n),None)
    if capacity not in SOURCE_CAPACITIES or payload>capacity:raise ValueError('Native payload exceeds source window')
    rd=align(XNU_BASE+segment_end,16384);rds=align(len(pid1),16384)
    dt=rd+rds;args=dt+81920;tca=align(args+1152,16384);tcs=align(len(trust),16384)
    if tca+tcs>XNU_BASE+XNU_QEMU_BYTES:raise ValueError('Staged metadata outside shared XNU window')
    return dict(XNU_VIRTUAL=virtual,SOURCE_BASE=SOURCE_BASE,SOURCE_CAPACITY=capacity,
        SOURCE_SIZE=len(kernel),SOURCE_CRC32=zlib.crc32(kernel),SOURCE_COPY_SIZE=payload,
        PID1_SIZE=len(pid1),PID1_CRC32=zlib.crc32(pid1),TRUSTCACHE_SIZE=len(trust),TRUSTCACHE_CRC32=zlib.crc32(trust),
        XNU_TRUSTCACHE=tca,XNU_TRUSTCACHE_SIZE=tcs,XNU_SEGMENT_COUNT=len(segments),XNU_RAMDISK=rd,
        XNU_RAMDISK_SIZE=rds,XNU_DT=dt,XNU_ARGS=args,XNU_TOP=tca+tcs,XNU_ENTRY=XNU_BASE+entry-virtual)

def contract_header(values:dict[str,int])->str:
    return '#pragma once\n'+''.join(f'#define {name} {hex(value)}ULL\n'for name,value in values.items())
