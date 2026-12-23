#!/usr/bin/env python3
"""farm.py TREE [--seeds 1-10000] [--pods 4] [any mcheck.py option]: run mcheck.py on k3s, seeds split over hermes-jobs pods.

TREE is a commit that is pushed to GitHub, also with +mutants/x.patch or +defects/x.patch of this folder. This folder
itself runs at --tool, a pushed commit (default: HEAD of the checkout this file is in).
Every pod runs its part with 4 processes. The merged classes, the shrunk sequences and the exit status are as from
mcheck.py; 2 also when a pod didn't finish. Runs without the memory checks (--plain) unless --checked is given."""
import argparse, collections, hashlib, os, re, subprocess, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
H = Path(__file__).resolve().parent
a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
a.add_argument('tree'); a.add_argument('--seeds', default='1-10000'); a.add_argument('--pods', type=int, default=4, help='at most 6 exist, and others use them too')
a.add_argument('--tool', default='', help='pushed commit that has this folder'); a.add_argument('--repo', default='gcs8/IoTaWatt'); a.add_argument('--checked', action='store_true')
a.add_argument('--minutes', type=int, default=55); a.add_argument('--no-shrink', action='store_true'); a.add_argument('--log', type=Path); a.add_argument('--allow', default=''); a.add_argument('--compare', default='', help='second tree, run on the same seeds')
a.add_argument('--submit', default=os.environ.get('MC_SUBMIT', '/mnt/ai-agent-space/ops-tools/k3s-jobs/hermes/scripts/submit_hermes_job.py'), help='submit_hermes_job.py of the deployed GitOps revision')
o, rest = a.parse_known_args()
def git(*v): return subprocess.run(['git', '-C', str(H), *v], stdout=subprocess.PIPE, text=True, check=True).stdout.strip()
tool = git('rev-parse', o.tool or 'HEAD'); folder = git('rev-parse', '--show-prefix').rstrip('/')
if not git('branch', '-r', '--contains', tool): sys.exit(f'{tool} is not pushed')
if git('status', '--porcelain', '.') and not o.tool: print('note: changes in this folder that are not committed do not run on k3s', file=sys.stderr)
def full(what):                    # a pod can only fetch full hashes
    name, *patches = what.split('+')
    return '+'.join([git('rev-parse', name + '^{commit}'), *(str(Path(p).resolve().relative_to(H)) if Path(p).exists() else p for p in patches)])
tree = full(o.tree); other = full(o.compare) if o.compare else ''
ENV = {k: v for k, v in os.environ.items() if k not in ('PYTHONPATH', 'PYTHONHOME')}
plain = [] if o.checked else ['--plain']

def pod(argv, result=''):
    """Run mcheck.py in one pod; try again when Kubernetes, not the checker, ended it."""
    for attempt in range(3):
        with tempfile.TemporaryDirectory() as d:
            back = ['--result', f'{folder}/{result}', '--result-to', d] if result else []
            r = subprocess.run(['/usr/bin/python3', o.submit, '--minutes', str(o.minutes), '--wait', '60', *back, o.repo, tool, 'py312', '--', 'sh', '-c', 'cd "$0" && exec python mcheck.py "$@"', folder, tree, '--jobs', '4', *plain, *argv],
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', env=ENV)
            text = ''.join(f.read_text() for f in Path(d).rglob('*') if f.is_file())
        if r.returncode in (0, 1) and (text or not result): return r.stdout, text
        print(f'pod for {" ".join(argv)}: exit {r.returncode}\n{r.stdout[-1500:]}', file=sys.stderr, flush=True)
        if r.returncode not in (0, 1, 125): break
    return None

lo, _, hi = o.seeds.partition('-'); lo, hi = int(lo), int(hi or lo); n = min(o.pods, 6, hi - lo + 1); size = -(-(hi - lo + 1)//n)
parts = [f'{s}-{min(hi, s + size - 1)}' for s in range(lo, hi + 1, size)]
begun = time.monotonic()
with ThreadPoolExecutor(n) as p: got = list(p.map(lambda s: pod(['--seeds', s, '--no-shrink', '--log', 'seeds.log', *(['--compare', other] if other else []), *rest], 'seeds.log'), parts))
if None in got: sys.exit(2)
took = time.monotonic() - begun; log = ''.join(t for _, t in got); total = collections.Counter(); found = collections.defaultdict(list)
if o.log: o.log.write_text(log)
for out, _ in got:
    for k, v in re.findall(r' (\w+)=(\d+)(?= |$)', re.search(r'^== .*$', out, re.M)[0]): total[k] += int(v)
for seed, k in re.findall(r'^FAIL seed=(\d+) (\S+): ', log, re.M): found[k].append(int(seed))
base = collections.Counter()
for out, _ in got:
    for k, v in re.findall(r'^(?:FAIL|note|    ) (\S+) +\d+ seeds, (\d+) on ', out, re.M): base[k] += int(v)
allow = o.allow.split(','); fails = sorted((k for k in found if k[0].isupper() and k not in allow), key=lambda k: -len(found[k]))
print(f'== {tree} on k3s, seeds {o.seeds} {" ".join(rest)}: ' + ' '.join(f'{k}={v}' for k, v in total.items()))
print(f'   {(hi - lo + 1)/took*60:.0f} seeds per minute in {len(parts)} pods, all waiting and building included; digest of all seed lines {hashlib.sha256(log.rstrip(chr(10)).encode()).hexdigest()[:16]}', flush=True)
for k in fails + sorted(set(found) - set(fails)): print(f'{"FAIL" if k in fails else "note"} {k:20} {len(found[k]):5} seeds' + (f', {base[k]} on {o.compare[:12]}' if other else '') + ': ' + ' '.join(map(str, found[k][:12])), flush=True)
for k in sorted(set(base) - set(found)): print(f'     {k:20}     0 seeds, {base[k]} on {o.compare[:12]}')
if fails and not o.no_shrink:
    r = pod(['--shrink', ','.join(f'{k}:{s}' for k in fails for s in found[k][:2]), *rest]); print(r[0][r[0].find('Minimal'):r[0].rfind('RESULT')] if r else 'shrinking did not finish')
print('RESULT: ' + ('FAIL' if fails else 'PASS')); sys.exit(bool(fails))
