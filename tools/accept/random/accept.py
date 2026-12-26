#!/usr/bin/env python3
"""accept.py COMMIT [--full] [--only TEXT] [--jobs N] [--base f645a3c6] [--old a73ca763] : see README.md"""
import argparse,collections,hashlib,os,re,shutil,subprocess,sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
a=argparse.ArgumentParser(description=__doc__); a.add_argument('commit'); a.add_argument('--full',action='store_true'); a.add_argument('--only',default=''); a.add_argument('--jobs',type=int,default=3)
a.add_argument('--base',default='f645a3c6'); a.add_argument('--old',default='a73ca763'); a.add_argument('--repo',default=str(Path.home()/'workspace/IoTaWatt')); a.add_argument('--work',default=str(Path.home()/'.hermes/cache/scratch/accept')); a.add_argument('--out',default=''); a.add_argument('--rebuild',action='store_true'); a.add_argument('--only-new',action='store_true',help='skip the two reference trees'); a.add_argument('--random',default='',help='FROM-TO: random seeds instead of the fixed cases'); a.add_argument('--asan',action='store_true'); a.add_argument('--tree',default='',help='a directory with Firmware/ to test instead of COMMIT (COMMIT is then the commit it is based on)'); a.add_argument('--show',type=int,default=12)
a.add_argument('--parts',default='',help='only these parts, for a pod'); o=a.parse_args(); HERE=Path(__file__).resolve().parent; W=Path(o.work); W.mkdir(parents=True,exist_ok=True); (W/'tmp').mkdir(exist_ok=True)
for v in ('PYTHONPATH','PYTHONHOME','ACCEPT_ONLY','ACCEPT_TRACE','ACCEPT_CASE'): os.environ.pop(v,None)
sha=lambda c: subprocess.run(['git','-C',o.repo,'rev-parse',c+'^{commit}'],check=True,capture_output=True,text=True).stdout.strip()
def tar(c,dst,*paths):
    dst.mkdir(parents=True,exist_ok=True); p=subprocess.Popen(['git','-C',o.repo,'archive',c,*paths],stdout=subprocess.PIPE); subprocess.run(['tar','x','-C',dst],stdin=p.stdout,check=True); assert p.wait()==0
def sub(p,old,new):
    s=p.read_text(); assert old in s,(str(p),old); p.write_text(s.replace(old,new,1))
LAB=W/'lab'/'tools/storage-model-check'
if not LAB.is_dir(): tar(sha('origin/lab/storage-model-check'),W/'lab','tools/storage-model-check')
def build(c,tree=''):
    full=sha(c); d=W/((('tree-'+re.sub(r'\W','_',tree)[-40:]) if tree else full[:12])+('-asan' if o.asan else '')); exe=d/'accept'; src=[HERE/'accept.inc',HERE/'accept_main.inc']
    if exe.exists() and not tree and not o.rebuild and all(exe.stat().st_mtime>s.stat().st_mtime for s in src): return exe
    if not (d/'ready').exists() or o.rebuild or tree:
        shutil.rmtree(d,ignore_errors=True); shutil.copytree(Path(tree)/'Firmware',d/'Firmware') if tree else tar(full,d,'Firmware'); t=d/'Firmware'
        # the generated web UI and the libraries come from the model checker's own build of this commit
        e=dict(os.environ,MC_WORK=str(W/'mc')); (W/'mc').mkdir(exist_ok=True)
        r=subprocess.run([sys.executable,'mcheck.py',full[:12],'--repo',o.repo,'--seeds','1','--plain','--no-shrink'],cwd=LAB,env=e,capture_output=True,text=True)
        if not (W/'mc'/f'{full[:12]}-80-plain/gen').is_dir(): sys.exit(r.stdout+r.stderr)
        if 'struct Meter' not in (t/'test/test_sdfat_diff/recovery_image.h').read_text(): shutil.rmtree(t/'test'); tar(sha(o.old),d,'Firmware/test')
        h=t/'IotaWatt/IotaLog.h'; s=h.read_text()
        if 'bool closed() const' not in s:   # f645a3c6: calls that only later versions have
            x='    int write (IotaLogRecord* /* pointer to record to be written*/);\n'; sub(h,x,x+'    bool closed() const { return !IotaFile; }\n    bool waiting() const { return false; }\n    int write(IotaLogRecord* r, const IotaLogRecord*){ return write(r); }\n    int begin(const char* p, bool* q, bool){ return begin(p,q); }\n')
        m=t/'IotaWatt/sdMedia.h'
        if 'bool healthy()' not in m.read_text(): sub(m,'inline bool begin(){\n  if(phase != Offline)','inline bool healthy(){ return canWrite(); }\ninline bool begin(){\n  if(phase != Offline)')
        q=t/'test/test_sdfat_diff'; s=(q/'test_main.cpp').read_text(); (q/'accept_main.cpp').write_text(s[:s.index('struct Diff {')]+'#endif\n#include "accept_main.inc"\n')
        f=q/'real_sdfat.cpp'; x='    if(card->gate && !card->gate(false)) return false;\n'; sub(f,x,x+'    if(::reviewBad && ::reviewBad(s)){ card->trace.push_back({\'E\', s}); return false; }\n')
        x='    if(card->gate && !card->gate(true)) return false;\n'; sub(f,x,x+'    if(::reviewWrite){ const int w = ::reviewWrite(s,src); if(w == 1) return true; if(w == 2){ card->trace.push_back({\'X\', s}); if(card->rejected) card->rejected(); return false; } }\n')
        f.write_text('#include <cstdint>\nextern bool (*reviewBad)(uint32_t);\nextern int (*reviewWrite)(uint32_t, const uint8_t*);\n'+f.read_text())
        (d/'ready').touch()
    t=d/'Firmware'; q=t/'test/test_sdfat_diff'; [shutil.copy(s,q) for s in src]; g=W/'mc'/f'{full[:12]}-80-plain/gen'; D=LAB/'deps'; L=next((W/'mc').glob('libs-*'))
    inc=[t/'IotaWatt',t/'test/shim',q,g,g/'generated/webui',g/'http',D/'Unity',D/'ArduinoJson',D/'Crypto',D/'Crypto/src',D/'ESP8266SdFat/src',D/'ESP8266SdFat/src/FatLib',D/'ESP8266SdFat/src/SdCard']
    F='-std=gnu++17 -g -O1 -w -Uunix -Ulinux -DF_CPU=80000000L -DARDUINOJSON_ENABLE_COMMENTS=1 -DARDUINOJSON_ENABLE_ARDUINO_STRING=1 -DIOTAWATT_HOST_TEST -DIOTAWATT_EMBED_WEBUI -DUNITY_INCLUDE_DOUBLE -DIOTA_TEST_SDFAT'.split()+(['-fsanitize=address,undefined'] if o.asan else [])
    objs=[]
    for f in ('accept_main','real_sdfat','scripted_spi'):
        objs.append(d/(f+'.o')); r=subprocess.run(['g++',*F,*['-I'+str(i) for i in inc],'-include','sys/mman.h','-c',q/(f+'.cpp'),'-o',objs[-1]],capture_output=True,text=True)
        if r.returncode: sys.exit('\n'.join(l for l in r.stderr.splitlines() if 'error' in l)[:3000])
    r=subprocess.run(['g++',*F,*objs,*L.glob('*.o'),'-lz','-o',exe],capture_output=True,text=True)
    if r.returncode: sys.exit(r.stderr[-3000:])
    return exe
NEW='tree' if o.tree else o.commit
out=Path(o.out) if o.out else HERE/'accept'/(re.sub(r'\W','_',o.tree)[-40:] if o.tree else sha(o.commit)[:12]); out.mkdir(parents=True,exist_ok=True)
names=[o.base,o.old]+([NEW] if o.tree or sha(o.commit) not in (sha(o.base),sha(o.old)) else []); names=names[-1:] if o.only_new else names; exes={n:build(o.commit,o.tree) if n=='tree' else build(n) for n in names}; SHAPES=re.findall(r'\{"([^"]+)",(?:IOTA|"/iota)',(HERE/'accept.inc').read_text()); PARTS=len(SHAPES)   # one shape per part
if o.random: LO,HI=map(int,o.random.split('-')); SHAPES=['']*24; PARTS=24; CH=(HI-LO+PARTS)//PARTS
KEY=hashlib.sha256((HERE/'accept.inc').read_bytes()+(HERE/'accept_main.inc').read_bytes()+f'{o.full}|{o.asan}|{o.random}'.encode()).hexdigest()[:16]
def run(x):
    n,p=x; c=W/'cache'/f'{sha(n)[:12]}-{KEY}-{p}.txt' if n!='tree' else None      # a commit's results don't change; the reference trees take longest
    if c and c.exists() and not o.rebuild: return n,p,c.read_text(),0
    r=subprocess.run([str(exes[n]),'random',str(LO+p*CH),str(min(HI+1,LO+p*CH+CH)),'0'] if o.random else [str(exes[n]),str(p),str(PARTS),str(int(o.full))],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,errors='replace',env=dict(os.environ,TMPDIR=str(W/'tmp')))
    if c and not r.returncode: c.parent.mkdir(exist_ok=True); c.write_text(r.stdout)
    return n,p,r.stdout,r.returncode
R={n:{} for n in names}; bad=0
with ThreadPoolExecutor(o.jobs) as ex:
    text=collections.defaultdict(list)
    for n,p,t,rc in ex.map(run,[(n,p) for n in names for p in range(PARTS) if o.only in SHAPES[p] and (not o.parts or str(p) in o.parts.split(','))]): text[n].append(t); bad+=rc!=0
for n in names:
    t=''.join(text[n]); (out/f'{"tree" if n=="tree" else sha(n)[:12]}.txt').write_text(t)
    for m in re.finditer(r'^A\|([^|]*\|[^|]*\|[^|]*\|[^|]*\|cut=\S+?)\|(over=.*?)\|(.*)$',t,re.M): R[n][m[1]]={k:float(v) for k,v in re.findall(r'(\w+)=(-?[\d.]+)',m[2])}|{'note':m[3]}
LOSS=75  # Wh at 1 Wh per second, beyond what was only in RAM when the power failed and what given-up rows held at a restart
def fails(k,v):
    f=[]; lied='reverts later' in k   # the card took back what it had confirmed: no firmware can always see that
    if v['over']: f.append('OVERWRITTEN')
    if v['high'] or v['low']: f.append('card lied' if lied else 'WRONG_NEWEST')
    if v['early'] and not lied: f.append('GIVEN_UP_EARLY')
    if v['readable']: f.append('ASIDE_READABLE')
    elif v['aside']: f.append('aside')
    if v['stuck']: f.append('waits (L4)' if k.startswith('History') and '|script|' in k and not re.search(r'\|(heals|reverts later)\|',k) else 'NO_ROWS')   # accepted: a dead History sector
    if v['crash']: f.append('CRASH')
    if k.startswith('Current') and '|script|' in k and 'reverts' not in k and v['short']>v['ram']+LOSS: f.append('ENERGY_SHORT')
    if '|script|' in k and v['short']<-LOSS-5*v['gave']: f.append('ENERGY_TWICE')
    return f
lines=[]; say=lines.append; keys=set.intersection(*(set(r) for r in R.values())); say(f'{len(R[names[-1]])} cases on {names[-1]}, {len(keys)} of them on every tree (power cuts end where a tree makes fewer writes)')
C=['OVERWRITTEN','WRONG_NEWEST','GIVEN_UP_EARLY','NO_ROWS','CRASH','ENERGY_SHORT','ENERGY_TWICE','ASIDE_READABLE','aside','card lied','waits (L4)']; say(f'{"class":16}'+''.join(f'{n:>16}' for n in names)+'   (all cases of each tree)')
for c in C: say(f'{c:16}'+''.join(f'{sum(c in fails(k,v) for k,v in R[n].items()):>16}' for n in names))
say('cases'.ljust(16)+''.join(f'{len(R[n]):>16}' for n in names)); h=names[-1]
for c in C:
    x=[k for k,v in R[h].items() if c in fails(k,v)]
    if not x or c in('aside','card lied','waits (L4)'): continue
    groups=collections.OrderedDict()
    for k in x:
        p=k.split('|'); groups.setdefault((c,p[2],p[3]),[]).append(k)
    say(f'\n== {c} on {h}: {len(x)} cases, {len(groups)} groups (scenario, card)')
    for (_,s,w),ks in list(groups.items())[:o.show]:
        k=min(ks,key=lambda k:('cut=-1' not in k,k)); v=R[h][k]; say(f'  {s} | {w}: {len(ks)} x, e.g. {k.split("|")[0]} {k.split("|")[4]} over={v["over"]:.0f} short={v["short"]:.0f} ram={v["ram"]:.0f} {v["note"]} | '+' '.join(f'{n}: {",".join(fails(k,R[n][k])) or "ok"} (over {R[n][k]["over"]:.0f})' if k in R[n] else f'{n}: no such cut' for n in names[:-1]))
if bad: say(f'\n{bad} runs ended with an error')
HARD={'OVERWRITTEN','WRONG_NEWEST','GIVEN_UP_EARLY','CRASH','ENERGY_SHORT','ENERGY_TWICE','NO_ROWS'}
ref=R.get(o.base,{}) if h!=o.base else {}   # an image fails only if the base survives it: what an older firmware left can be beyond repair
hard=[k for k,v in R[h].items() if (set(fails(k,v))&HARD)-(set(fails(k,ref[k])) if '|image|' in k and k in ref else set())]
if hard: say('\nfailing: '+'; '.join(hard[:6]))
say(f'\nRESULT for {o.tree or sha(h)}: '+('PASS' if not hard and not bad else f'FAIL, {len(hard)} cases')+' (readable logs set aside are listed, not failed)'); (out/'summary.txt').write_text('\n'.join(lines)+'\n'); print('\n'.join(lines)); print('files:',out); sys.exit(bool(hard or bad))
