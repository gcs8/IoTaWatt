#!/usr/bin/env python3
"""podfarm.py COMMIT WORK [--random A-B] [--pods N] [accept.py options]: run accept.py's parts on k3s and put the results into WORK/cache.
Then run the unchanged accept.py with the same options and --work WORK: it reads them from there."""
import subprocess,sys,tempfile,argparse,shutil
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
a=argparse.ArgumentParser(); a.add_argument('commit'); a.add_argument('work',type=Path); a.add_argument('--random',default=''); a.add_argument('--pods',type=int,default=5); a.add_argument('--groups',type=int,default=0); a.add_argument('--only-parts',default='',help='comma list, one pod each'); o,rest=a.parse_known_args()
H=Path(__file__).resolve().parent; tool=subprocess.run(['git','-C',H,'rev-parse','HEAD'],capture_output=True,text=True,check=True).stdout.strip()
n=24 if o.random else 14; g=o.groups or o.pods; parts=[','.join(map(str,range(i,n,g))) for i in range(g)]; parts=o.only_parts.split(',') if o.only_parts else parts; d='tools/accept/random' if o.random else 'tools/accept'
(o.work/'cache').mkdir(parents=True,exist_ok=True)
def pod(p):
    for t in range(2):
        with tempfile.TemporaryDirectory() as b:
            r=subprocess.run(['/usr/bin/python3','/mnt/ai-agent-space/ops-tools/k3s-jobs/hermes/scripts/submit_hermes_job.py','--minutes','60','--wait','60','--result','tools/accept/res','--result-to',b,'gcs8/IoTaWatt',tool,'py312','--','bash','tools/accept/pod.sh',d,o.commit,p,*(['--random',o.random] if o.random else []),*rest],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,errors='replace')
            f=[x for x in Path(b).rglob('*.txt')]
            for x in f: shutil.copy(x,o.work/'cache')
        print(f'parts {p}: exit {r.returncode}, {len(f)} files\n{r.stdout[-700:]}',flush=True)
        if f: return True
    return False
with ThreadPoolExecutor(o.pods) as ex: ok=all(list(ex.map(pod,parts)))
print('ALL' if ok else 'INCOMPLETE'); sys.exit(not ok)
