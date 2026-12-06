import multiprocessing as mp,runpy,sys
from pathlib import Path
p=Path('/opt/xzpios-lab/sony-uefi-20261027/source/Common/edk2/BaseTools/Source/Python/build/build.py')
original=mp.set_start_method
def linux_start(method,*a,**kw):
 assert method=="spawn"
 return original("fork",force=True)
mp.set_start_method=linux_start
sys.path[:0]=[str(p.parent.parent),str(p.parent)];sys.argv=[str(p)]+sys.argv[1:]
runpy.run_path(str(p),run_name="__main__")
