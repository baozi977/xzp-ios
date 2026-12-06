"""Verify and expand complete retained LZ4/zlib kernel logs with bounded output."""
import base64,re,zlib

def decode_lz4(block,expected):
 if not 0<=expected<=4194304:raise ValueError('Kernel log length out of bounds')
 out=bytearray();pos=0
 def length(n):
  nonlocal pos
  if n==15:
   while True:
    if pos>=len(block):raise ValueError('Truncated LZ4 length')
    v=block[pos];pos+=1;n+=v
    if v!=255:break
  return n
 while pos<len(block):
  token=block[pos];pos+=1;n=length(token>>4)
  if pos+n>len(block) or len(out)+n>expected:raise ValueError('Invalid literal bounds')
  out.extend(block[pos:pos+n]);pos+=n
  if pos==len(block):break
  if pos+2>len(block):raise ValueError('Truncated offset')
  off=int.from_bytes(block[pos:pos+2],'little');pos+=2
  if off==0 or off>len(out):raise ValueError('Invalid match offset')
  n=length(token&15)+4
  if len(out)+n>expected:raise ValueError('Invalid match bounds')
  for _ in range(n):out.append(out[-off])
 if len(out)!=expected:raise ValueError('Kernel log length mismatch')
 return bytes(out)

def decode_zlib(block,expected):
 if not 0<=expected<=4194304:raise ValueError('Kernel log length out of bounds')
 decoder=zlib.decompressobj()
 try:out=decoder.decompress(block,expected+1)
 except zlib.error as exc:raise ValueError('Invalid zlib stream') from exc
 if len(out)!=expected or not decoder.eof or decoder.unused_data or decoder.unconsumed_tail:
  raise ValueError('Incomplete, trailing, or oversized zlib output')
 return out

def expand_log(raw):
 begin=re.compile(rb'S2_XNU_LOG_(LZ4|ZLIB)_BEGIN bytes=(\d+) packed=(\d+) fnv32=([0-9a-fA-F]{8})\r?\n')
 matches=list(begin.finditer(raw))
 markers=re.findall(rb'S2_XNU_LOG_([A-Z0-9]+)_(BEGIN|END)\b',raw)
 if not matches:
  if markers:raise ValueError('Malformed or unsupported kernel log frame')
  return raw
 if len(matches)!=1:raise ValueError('Ambiguous kernel log block')
 m=matches[0];codec=m[1];size,packed=int(m[2]),int(m[3]);h=int(m[4],16)
 if markers!=[(codec,b'BEGIN'),(codec,b'END')]:raise ValueError('Ambiguous kernel log framing')
 if not 0<packed<=0x28000:raise ValueError('Packed log length out of bounds')
 end=re.search(rb'S2_XNU_LOG_'+codec+rb'_END bytes=(\d+) fnv32=([0-9a-fA-F]{8})',raw[m.end():])
 if end is None or int(end[1])!=size or int(end[2],16)!=h:raise ValueError('Missing/mismatched kernel log end')
 encoded=raw[m.end():m.end()+end.start()]
 block=base64.b64decode(re.sub(rb'\s',b'',encoded),validate=True)
 if len(block)!=packed:raise ValueError('Packed log length mismatch')
 decoded=(decode_lz4 if codec==b'LZ4' else decode_zlib)(block,size);got=2166136261
 for b in decoded:got=((got^b)*16777619)&0xffffffff
 if got!=h:raise ValueError('Kernel log integrity mismatch')
 return raw[:m.end()]+decoded+raw[m.end()+end.start():]
