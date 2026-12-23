#!/usr/bin/env python3
"""defects.py [--seeds 1-1000] [--only d1,d2] [mcheck options]: which review findings on a84a2acf does the checker see?

Each defects/*.patch repairs one finding and names the runs that should show it. A finding is seen when seeds that fail on a84a2acf pass with only that
repair. Printed are those seeds and the classes that went away."""
import argparse, collections, re, subprocess, sys, tempfile
from pathlib import Path
H = Path(__file__).resolve().parent
a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
a.add_argument('--seeds', default='1-1000'); a.add_argument('--only', default=''); a.add_argument('--base', default='a84a2acf69b2b257e86a0922a15ce0aea783e942')
o, rest = a.parse_known_args()

def failures(tree, options):
    with tempfile.NamedTemporaryFile('r') as log:
        r = subprocess.run([sys.executable, H / 'mcheck.py', tree, '--seeds', o.seeds, '--no-shrink', '--plain', '--log', log.name, *options, *rest], stdout=subprocess.PIPE, text=True)
        if r.returncode not in (0, 1): sys.exit(2)
        found = collections.defaultdict(set)
        for seed, name in re.findall(r'^FAIL seed=(\d+) ([A-Z]\S*):', log.read(), re.M): found[int(seed)].add(name)
        return found

known = {}
for p in sorted((H / 'defects').glob('*.patch')):
    if o.only and not any(p.name.startswith(x + '-') for x in o.only.split(',')): continue
    for run in re.findall(r'^Run: (.*)$', p.read_text(), re.M):
        if run not in known: known[run] = failures(o.base, run.split())
        base, now = known[run], failures(f'{o.base}+{p}', run.split())
        gone = {s: v - now.get(s, set()) for s, v in base.items() if v - now.get(s, set())}; clean = sorted(s for s in gone if s not in now)
        went = collections.Counter(k for v in gone.values() for k in v); new = sorted(s for s in now if s not in base)
        print(f'{p.stem} {run}: {len(base)} seeds fail, {len(clean)} of them pass with this repair ({" ".join(map(str, clean[:6]))}); classes gone: ' + (' '.join(f'{k}={n}' for k, n in went.most_common()) or 'none') + f'; {len(new)} fail only with it {new[:4]}', flush=True)
