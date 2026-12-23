#!/usr/bin/env python3
"""defects.py [--seeds 1-1500] [--only d1,d2] [mcheck options]: which review findings on a84a2acf does the checker see?

Each defects/*.patch repairs one finding. A finding is seen when seeds that fail on a84a2acf pass with only that
repair. Printed are those seeds and the classes that went away."""
import argparse, collections, re, subprocess, sys, tempfile
from pathlib import Path
H = Path(__file__).resolve().parent
a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
a.add_argument('--seeds', default='1-1500'); a.add_argument('--only', default=''); a.add_argument('--base', default='a84a2acf69b2b257e86a0922a15ce0aea783e942')
o, rest = a.parse_known_args()

def failures(tree):
    with tempfile.NamedTemporaryFile('r') as log:
        r = subprocess.run([sys.executable, H / 'mcheck.py', tree, '--seeds', o.seeds, '--no-shrink', '--plain', '--log', log.name, *rest], stdout=subprocess.PIPE, text=True)
        if r.returncode not in (0, 1): sys.exit(2)
        found = collections.defaultdict(set)
        for seed, name in re.findall(r'^FAIL seed=(\d+) ([A-Z]\S*):', log.read(), re.M): found[int(seed)].add(name)
        return found

base = failures(o.base); classes = collections.Counter(k for v in base.values() for k in v)
print(f'{o.base[:12]}: {len(base)} seeds fail: ' + ' '.join(f'{k}={n}' for k, n in classes.most_common()), flush=True)
for p in sorted((H / 'defects').glob('*.patch')):
    if o.only and not any(p.name.startswith(x + '-') for x in o.only.split(',')): continue
    now = failures(f'{o.base}+{p}')
    gone = {s: v - now.get(s, set()) for s, v in base.items() if v - now.get(s, set())}; clean = [s for s in gone if s not in now]
    went = collections.Counter(k for v in gone.values() for k in v); new = sorted(s for s in now if s not in base)
    print(f'{p.stem:36} {"seen" if clean else "NOT SEEN"}: {len(clean)} seeds pass with this repair (first {sorted(clean)[:6]}); gone ' + (' '.join(f'{k}={n}' for k, n in went.most_common()) or 'nothing') + f'; {len(new)} new failures {new[:4]}', flush=True)
