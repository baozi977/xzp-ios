"""C writer -> Linux 4.4 persistent-RAM model -> strict Python reassembly.

Compile aux_writer_test.c on the local Linux VM and pass --writer. No fake
Python encoder substitutes for the C producer. The model follows pinned
ram_core.c persistent_ram_save_old and ram.c ramoops_pstore_read (ECC disabled).
Physical Android compatibility is a separate real-device gate.
"""
from __future__ import annotations
import argparse,copy,hashlib,json,random,re,struct,subprocess,tempfile,zlib
from pathlib import Path
from m2_aux_transport import decode_carriers,fnv,MAX_BYTES,PAYLOAD_BYTES,MAX_BANKS

RUN_ID=bytes.fromhex('102132435465768798a9bacbdcedfe0f')
BANK_BYTES=4096
REGION_BYTES=MAX_BANKS*BANK_BYTES

def linux_pstore_files(region: bytes) -> dict[str,bytes]:
    """Model native ring readback and removal of the valid uncompressed kmsg header."""
    if len(region)!=REGION_BYTES:raise ValueError('Wrong model region size')
    files={}
    for index in range(MAX_BANKS):
        bank=region[index*BANK_BYTES:(index+1)*BANK_BYTES]
        signature,start,size=struct.unpack_from('<III',bank)
        if signature!=0x43474244 or not size or size>BANK_BYTES-12 or start>size:continue
        data=bank[12:12+size]
        old=data[start:]+data[:start]
        header=re.match(rb'====([0-9]+)\.([0-9]+)-([A-Za-z])\n',old)
        if header is None or header[3]==b'C':continue
        files[f'dmesg-ramoops-{index}']=old[header.end():]
    return files

def fixture(size: int,seed: int) -> bytes:
    # Python's independently produced bytes, not the C producer's generation.
    return random.Random(seed).randbytes(size)

def expected_for(data: dict[int,bytes],*,use_fnv=False) -> dict:
    return {stream:{'bytes':len(body),'fnv32' if use_fnv else 'sha256':
                   f'{fnv(body):08x}' if use_fnv else hashlib.sha256(body).hexdigest()}
            for stream,body in data.items()}

class Suite:
    def __init__(self,writer: Path,out: Path):
        self.writer=writer;self.out=out;self.cases=[];self.sequence=0;self.manifests=[]
        out.mkdir(parents=True,exist_ok=True)
    def checked(self,name):self.cases.append(name)
    def reject(self,name,files,expected,required=(1,),run_id=RUN_ID):
        try:decode_carriers(files,run_id,required_streams=required,expected=expected)
        except ValueError:self.checked(name);return
        raise AssertionError('Accepted '+name)
    def write(self,data: list[tuple[int,bytes]],*,start=0,epoch=1793625000):
        self.sequence+=1;prefix=self.out/f'case-{self.sequence:02}'
        args=[str(self.writer),str(prefix.with_suffix('.ram')),str(start),RUN_ID.hex(),str(epoch)]
        for i,(stream,body) in enumerate(data):
            p=prefix.with_suffix(f'.stream{i}.bin');p.write_bytes(body);args.append(f'{stream}:{p}')
        result=subprocess.run(args,capture_output=True,timeout=30)
        assert result.returncode==0,(args,result.returncode,result.stderr.decode(errors='replace'))
        meta=json.loads(result.stdout);self.manifests.append(meta)
        raw=prefix.with_suffix('.ram').read_bytes();assert len(raw)==REGION_BYTES
        return raw,linux_pstore_files(raw),meta
    def roundtrip(self,name,data,*,start=0,epoch=1793625000,use_fnv=False):
        raw,files,meta=self.write(list(data.items()),start=start,epoch=epoch)
        assert all(row['slots']>0 for row in meta['writes']),meta
        decoded=decode_carriers(files,RUN_ID,required_streams=list(data),expected=expected_for(data,use_fnv=use_fnv))
        assert set(decoded)==set(data)
        for stream,body in data.items():
            assert decoded[stream]['data']==body
            assert decoded[stream]['sha256']==hashlib.sha256(body).hexdigest()
            assert decoded[stream]['independent_expectation_verified']
        self.checked(name);return raw,files,meta
    def run(self):
        r=subprocess.run([str(self.writer),'--selftest'],capture_output=True,timeout=30)
        assert r.returncode==0,r.stderr.decode(errors='replace')
        c_negative=json.loads(r.stdout);assert c_negative['passed'] and c_negative['rejection_cases']>=27
        self.checked('C aligned/alias/overflow/capacity rejection leaves all region/input/counter/guards unchanged')
        for size in [0,1,13,3967,3968,3969,7935,7936,7937,163840,196608,216045,524288,MAX_BYTES]:
            self.roundtrip(f'C roundtrip {size} bytes',{1:fixture(size,size+7)},epoch=0xffffffff)
        self.roundtrip('full shared 192-bank budget',{1:fixture(PAYLOAD_BYTES*100,21),2:fixture(PAYLOAD_BYTES*92,22)},use_fnv=True)
        self.roundtrip('empty required stream consumes its own slot',{1:b'',2:fixture(45,23)})
        self.roundtrip('nonzero starting bank',{3:fixture(7980,24)},start=17)
        self.roundtrip('last physical bank',{3:fixture(PAYLOAD_BYTES,25)},start=191)
        raw_log=(b'Full four-MiB original-byte compression fixture\n'+bytes(range(256)))
        raw_log=(raw_log*((4*1024*1024+len(raw_log)-1)//len(raw_log)))[:4*1024*1024]
        packed=zlib.compress(raw_log,9)
        _,_,_=self.roundtrip('four-MiB source compressed payload',{1:packed,2:fixture(196608,31)})
        assert zlib.decompress(packed)==raw_log
        # Capacity is slot based: padding/empty streams cannot bypass it.
        raw,files,meta=self.write([(1,b''),(2,fixture(MAX_BYTES,32))])
        assert meta['writes'][1]['slots']==0 and meta['next_slot']==1
        decode_carriers(files,RUN_ID,required_streams=[1],expected=expected_for({1:b''}))
        self.reject('shared capacity rejects missing second stream',files,expected_for({1:b'',2:fixture(MAX_BYTES,32)}),required=(1,2))
        raw,files,meta=self.write([(1,fixture(PAYLOAD_BYTES*191+1,33)),(2,b'')])
        assert meta['writes'][1]['slots']==0 and meta['next_slot']==192
        self.reject('byte budget cannot bypass empty-slot cost',files,expected_for({1:fixture(PAYLOAD_BYTES*191+1,33),2:b''}),required=(1,2))
        body=fixture(2*PAYLOAD_BYTES+19,41)
        raw,files,_=self.roundtrip('mutation base',{1:body})
        expected=expected_for({1:body});names=list(files)
        missing=dict(files);missing.pop(names[1]);self.reject('missing middle chunk',missing,expected)
        self.reject('no target stream',{},expected)
        unrelated={'console-ramoops-0':b'normal firmware log','dmesg-ramoops-10':b'ordinary kernel record'}
        self.reject('ordinary records are not transport success',unrelated,expected)
        duplicate=dict(files);duplicate['dmesg-ramoops-4']=files[names[0]];self.reject('duplicate chunk in another bank',duplicate,expected)
        duplicate=dict(files);duplicate['dmesg-ramoops-00']=files[names[0]];self.reject('duplicate physical bank alias',duplicate,expected)
        wrong=dict(files);wrong['dmesg-ramoops-192']=wrong.pop(names[0]);self.reject('bank outside actual DT region',wrong,expected)
        foreign=bytearray(files[names[0]]);foreign[8:24]=bytes(range(16))
        mixed=dict(files);mixed[names[0]]=bytes(foreign);self.reject('foreign nonce cannot replace missing current chunk',mixed,expected)
        mixed=dict(files);mixed['dmesg-ramoops-190']=bytes(foreign)
        decoded=decode_carriers(mixed,RUN_ID,required_streams=[1],expected=expected);assert decoded[1]['data']==body
        self.checked('complete stale foreign run ignored')
        mutations={'version':(24,2),'header bytes':(28,63),'unsupported stream':(32,4),'unexpected stream':(32,3),
                   'chunk index':(36,4),'chunk count':(40,0),'offset':(44,1),'payload bound':(48,PAYLOAD_BYTES+1),
                   'total bound':(52,MAX_BYTES+1),'whole hash':(56,0),'chunk hash':(60,0)}
        for name,(offset,value) in mutations.items():
            changed=dict(files);packet=bytearray(changed[names[0]]);struct.pack_into('<I',packet,offset,value);changed[names[0]]=bytes(packet)
            self.reject(name+' corruption',changed,expected)
        for name,packet in [('truncated header',files[names[0]][:63]),('truncated payload',files[names[0]][:-1]),('trailing bytes',files[names[0]]+b'x')]:
            changed=dict(files);changed[names[0]]=packet;self.reject(name,changed,expected)
        changed=dict(files);packet=bytearray(changed[names[0]]);packet[-1]^=1;changed[names[0]]=bytes(packet)
        self.reject('payload corruption',changed,expected)
        # Corrupt payload plus both in-band hashes: independent expectation must still reject it.
        small=fixture(99,51);_,single,_=self.write([(1,small)]);key=next(iter(single));packet=bytearray(single[key]);packet[-1]^=1
        struct.pack_into('<I',packet,56,fnv(packet[64:]));struct.pack_into('<I',packet,60,fnv(packet[64:]));single[key]=bytes(packet)
        self.reject('valid in-band hashes cannot replace independent SHA256',single,expected_for({1:small}))
        self.reject('valid in-band hashes cannot replace independent FNV32',single,expected_for({1:small},use_fnv=True))
        for name,requirements,wanted in [
            ('empty required list',[],expected),('missing independent metadata',[1],{}),
            ('missing independent digest',[1],{1:{'bytes':len(body)}}),
            ('bad expected SHA256',[1],{1:{'bytes':len(body),'sha256':'x'*64}}),
            ('wrong expected length',[1],{1:{'bytes':len(body)+1,'sha256':hashlib.sha256(body).hexdigest()}}),
            ('wrong expected digest',[1],{1:{'bytes':len(body),'sha256':'0'*64}}),
            ('boolean expected size',[1],{1:{'bytes':True,'sha256':'0'*64}}),
            ('duplicate required stream',[1,1],expected),('invalid required stream',[0],expected),
            ('invalid expected digest integer',[1],{1:{'bytes':len(body),'fnv32':True}})]:
            self.reject(name,files,wanted,required=requirements)
        # Exercise native persistent_ram_save_old ring ordering rather than assuming start==size.
        rotated=bytearray(raw)
        for bank in range(MAX_BANKS):
            at=bank*BANK_BYTES;sig,start,size=struct.unpack_from('<III',rotated,at)
            if sig!=0x43474244:continue
            logical=rotated[at+12:at+12+size];split=min(7,size)
            rotated[at+12:at+12+size]=logical[-split:]+logical[:-split]
            struct.pack_into('<I',rotated,at+4,split)
        decoded=decode_carriers(linux_pstore_files(bytes(rotated)),RUN_ID,required_streams=[1],expected=expected)
        assert decoded[1]['data']==body;self.checked('Linux persistent RAM ring rotation')
        for name,offset,value in [('invalid persistent sig',0,0),('invalid persistent size',8,4085),('invalid persistent start',4,4096)]:
            changed=bytearray(raw);struct.pack_into('<I',changed,offset,value)
            self.reject(name,linux_pstore_files(bytes(changed)),expected)
        changed=bytearray(raw);changed[12]=ord('!');self.reject('Linux rejects invalid timestamp framing',linux_pstore_files(bytes(changed)),expected)
        result={'passed':True,'full_gate_passed':True,'C_writer_exercised':True,'sanitizers':['address','undefined'],
                'Linux_readback':'pinned Linux4.4.302 persistent_ram_save_old/ramoops_pstore_read model, ECC=0',
                'physical_Android_pstore_tested':False,'cases':self.cases,'case_count':len(self.cases),'C_rejection_gate':c_negative,
                'bank_bytes':BANK_BYTES,'banks':MAX_BANKS,'shared_max_payload_bytes':MAX_BYTES,
                'source_4MiB_fixture_sha256':hashlib.sha256(raw_log).hexdigest(),
                'scope':'portable C writer and host decoder interchange/bounds only; no hardware or M2/M3 acceptance'}
        (self.out/'result.json').write_text(json.dumps(result,indent=2)+'\n',encoding='utf-8')
        return result

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--writer',required=True,type=Path);p.add_argument('--out',required=True,type=Path);a=p.parse_args()
    result=Suite(a.writer.resolve(),a.out.resolve()).run();print(json.dumps(result,indent=2))
