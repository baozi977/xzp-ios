"""Reassemble complete native KCData snapshots from the retained log."""
import base64,re,struct,hashlib

def extract_stackshots(log):
 records=[]
 for m in re.finditer(rb'M2C_STACKSHOT_BEGIN id=(\d+) pid=(\d+) tick=(\d+) capacity=(\d+) flags=([0-9a-f]+)\r?\n',log):
  ident,pid,tick,capacity=(int(m[i]) for i in (1,2,3,4));assert capacity==262144
  end=re.search(rb'M2C_STACKSHOT_END id='+str(ident).encode()+rb' pid=(\d+) error=(\d+) bytes=(\d+) fnv32=([0-9a-f]+)\r?\n',log[m.end():])
  if not end:raise ValueError('Missing stackshot end')
  if int(end[1])!=pid:raise ValueError('Stackshot PID mismatch')
  error,size=int(end[2]),int(end[3]);body=log[m.end():m.end()+end.start()]
  row={'id':ident,'pid':pid,'tick':tick,'capacity':capacity,'flags':int(m[5],16),'error':error,'declared_bytes':size}
  if error:
   row['complete']=False;records.append(row);continue
  data=bytearray()
  for c in re.finditer(rb'M2C_STACKSHOT_DATA id='+str(ident).encode()+rb' offset=(\d+) bytes=(\d+) b64=([A-Za-z0-9+/=]+)\r?\n',body):
   off,count=int(c[1]),int(c[2]);chunk=base64.b64decode(c[3],validate=True)
   if off!=len(data) or len(chunk)!=count or count>96:raise ValueError('Missing/duplicate/invalid stackshot chunk')
   data.extend(chunk)
   if len(data)>capacity:raise ValueError('Stackshot over capacity')
  if not size or size>capacity or len(data)!=size:raise ValueError('Stackshot byte count mismatch')
  h=2166136261
  for b in data:h=((h^b)*16777619)&0xffffffff
  if h!=int(end[4],16):raise ValueError('Stackshot integrity mismatch')
  if len(data)<16 or struct.unpack_from('<I',data)[0]!=0x59a25807:raise ValueError('Not native stackshot KCData')
  row.update(complete=True,sha256=hashlib.sha256(data).hexdigest(),data=bytes(data));records.append(row)
 return records

if __name__ == '__main__':
 import argparse,json
 from pathlib import Path
 p=argparse.ArgumentParser();p.add_argument('capture',type=Path);a=p.parse_args()
 records=extract_stackshots((a.capture/'entry-log.txt').read_bytes());assert records
 for row in records:
  data=row.pop('data',None)
  if data is not None:
   dest=a.capture/f"stackshot-{row['id']}-pid{row['pid']}.kcdata";dest.write_bytes(data);row['file']=dest.name
 (a.capture/'stackshots.json').write_text(json.dumps(records,indent=2))
 print(json.dumps(records,indent=2))
