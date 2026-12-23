#!/usr/bin/env python3
"""validate.py [--seeds 1-600] [--only m2,m5] [--base f645a3c6] [mcheck options]: does the checker catch seeded faults?

Each mutants/*.patch starts with "Expect: CLASS ...". Without bad sectors the base and each mutant run the same
seeds. A mutant is caught when an expected class shows in seeds where the base doesn't have it.
Exit status 0: every mutant is caught."""
import argparse, collections, re, subprocess, sys, tempfile
from pathlib import Path
H = Path(__file__).resolve().parent
a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
a.add_argument('--seeds', default='1-600'); a.add_argument('--only', default=''); a.add_argument('--base', default='f645a3c64888d6a66e37f060075ec471b69d2d8a')
o, rest = a.parse_known_args()
EVENTS = 'cut,reset,clock,swap,pull,readonly,8MHz,nomem,readonce,refuseonce,lostack,junk,dirread'

def classes(tree):
    with tempfile.NamedTemporaryFile('r') as log:
        r = subprocess.run([sys.executable, H / 'mcheck.py', tree, '--seeds', o.seeds, '--events', EVENTS, '--no-shrink', '--plain', '--log', log.name, *rest], stdout=subprocess.PIPE, text=True)
        if r.returncode not in (0, 1): sys.exit(2)
        found = collections.defaultdict(set)
        for seed, name in re.findall(r'^FAIL seed=(\d+) ([A-Z]\S*):', log.read(), re.M): found[name].add(int(seed))
        return found

base = classes(o.base); missed = 0
print(f'{"tree":32} {"expected":36} found (seeds the base does not have)\n{o.base[:12]:32} {"":36} ' + ' '.join(f'{k}={len(v)}' for k, v in base.items()), flush=True)
for p in sorted((H / 'mutants').glob('*.patch')):
    if o.only and not any(p.name.startswith(x + '-') for x in o.only.split(',')): continue
    expect = p.read_text().split('\n')[0].removeprefix('Expect: ').split()
    new = {k: sorted(v - base.get(k, set())) for k, v in classes(f'{o.base}+{p}').items()}; new = {k: v for k, v in new.items() if v}
    ok = any(k in new for k in expect); missed += not ok
    print(f'{p.stem:32} {" ".join(expect):36} {"caught" if ok else "MISSED"}: ' + ', '.join(f'{k} {len(v)} (first {v[0]})' for k, v in sorted(new.items(), key=lambda x: -len(x[1]))), flush=True)
sys.exit(bool(missed))
