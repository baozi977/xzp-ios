"""Decode KCData from this exact QEMU AUX run, never a frozen prior payload."""
from pathlib import Path
import argparse,hashlib,json,re,subprocess,sys
from m2_runtime_aux import decode_runtime
from m2_stackshots import extract_stackshots
from test_m2_aux_transport import linux_pstore_files

def decode(firmware,output,decoder,run_id):
 assert re.fullmatch(r'[0-9a-f]{32}',run_id)
 assert hashlib.sha256(decoder.read_bytes()).hexdigest()=='895ba81c6d3f65249dc362fb5ae8db3f9ed917a736ea315f5fc0b7d586518ba1','Native decoder changed'
 aux=(firmware/'qemu-aux.bin').read_bytes();console=(firmware/'qemu-console-retained.txt').read_bytes()
 runtime=decode_runtime(linux_pstore_files(aux),bytes.fromhex(run_id),console=console,required_streams=(1,2))
 assert runtime['passed'] and runtime['kernel_log_verified']
 log=runtime['kernel_log'];assert log==(firmware/'qemu-runtime-log.bin').read_bytes(),'QEMU log file does not match this AUX run'
 snapshots=extract_stackshots(log);assert snapshots and any(x['complete']and x['pid']==1 for x in snapshots)
 output.mkdir(parents=True,exist_ok=True);records=[]
 def save(p,data):
  if p.exists():assert p.read_bytes()==data,'Immutable QEMU evidence differs: '+str(p)
  else:p.write_bytes(data)
 for row in snapshots:
  raw=row.pop('data',None)
  if raw is None:records.append(row);continue
  p=output/('stackshot-'+str(row['id'])+'-pid'+str(row['pid'])+'.kcdata');save(p,raw)
  r=subprocess.run([sys.executable,str(decoder),str(p)],capture_output=True,timeout=45,check=True)
  obj=json.loads(r.stdout);native=obj['kcdata_stackshot']
  pids=[t['task_snapshot']['ts_pid']for t in native['task_snapshots'].values()]
  assert pids==[row['pid']],('Actual native snapshot PID differs',pids,row['pid'])
  # This pinned producer writes stackshot_flags into the field named in_pid.
  # Verify task identity above; retain the malformed header as evidence.
  header_bug=native['stackshot_in_pid']!=row['pid']
  if header_bug:
   producer=decoder.parents[2]/'osfmk/kern/kern_stackshot.c'
   assert hashlib.sha256(producer.read_bytes()).hexdigest()=='19a14dabdec2e916b1d9d403a1535151927e502a036022f832b5c725fbaa0597'
   assert native['stackshot_in_pid']==row['flags']&0xffffffff,'Unexpected native in_pid field'
  save(p.with_suffix('.json'),r.stdout)
  records.append({**row,'file':p.name,'decoded_task_pids':pids,'requested_pid_verified':True,'incomplete_data_accepted':False,
   'native_in_pid_field':native['stackshot_in_pid'],'native_in_pid_flags_producer_bug':header_bug})
 result={'passed':True,'status':'complete','qemu_run_id':run_id,'actual_QEMU_AUX_source':True,
  'aux_sha256':hashlib.sha256(aux).hexdigest(),'console_sha256':hashlib.sha256(console).hexdigest(),
  'kernel_log_sha256':hashlib.sha256(log).hexdigest(),'decoder_sha256':hashlib.sha256(decoder.read_bytes()).hexdigest(),'records':records}
 save(output/'result.json',(json.dumps(result,indent=2)+'\n').encode())
 return result

if __name__=='__main__':
 p=argparse.ArgumentParser();p.add_argument('--firmware',required=True,type=Path);p.add_argument('--output',required=True,type=Path);p.add_argument('--decoder',required=True,type=Path);p.add_argument('--run-id',required=True);a=p.parse_args()
 r=decode(a.firmware,a.output,a.decoder,a.run_id);print(json.dumps({'passed':r['passed'],'qemu_run_id':r['qemu_run_id'],'actual_QEMU_AUX_source':True,'records':len(r['records'])}))
