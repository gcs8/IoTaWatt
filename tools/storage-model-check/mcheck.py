#!/usr/bin/env python3
"""Randomized model check of the IoTaWatt SD logs. README.md has the rules and the limits.

  mcheck.py TREE [--seeds 1-2000] [--ordinary | --events a,b] [--family F] [--shapes 0,1,..] [--compare TREE]
  mcheck.py TREE --replay SEED [--mask HEX] [-v [-v]]

TREE is a commit of --repo or a folder that has Firmware/ and SD/. Add "+FILE.patch" (more than once if needed)
to test it with a patch, e.g. f645a3c6+mutants/m3.patch.
Exit status 0: no FAIL. 1: at least one FAIL; each class is shrunk to a minimal sequence. 2: could not build or run."""
import argparse, collections, hashlib, os, re, shutil, subprocess, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
H = Path(__file__).resolve().parent
W = Path(os.environ.get('MC_WORK') or Path(tempfile.gettempdir()) / 'iotawatt-mcheck')
D = Path(os.environ.get('MC_DEPS') or H / 'deps')
ENV = {k: v for k, v in os.environ.items() if k not in ('PYTHONPATH', 'PYTHONHOME', 'MASK') and not k.startswith('MC_')}
ORDINARY = 'cut,reset,clock,swap,pull,readonly,8MHz,nomem,readonce,refuseonce,lostack,dirread'   # everything but bad sectors and junk
CXX = os.environ.get('CXX', 'g++')

def die(text): print(text, file=sys.stderr, flush=True); sys.exit(2)
def run(*argv, **k): return subprocess.run([str(a) for a in argv], env=ENV, stderr=subprocess.PIPE, **k)
def compile_all(sources, out, flags):
    """Compile next to each other; any error ends the program."""
    def one(f):
        o = out / (f.name + '.o'); r = run(CXX if f.suffix == '.cpp' else 'gcc', *flags, '-c', f, '-o', o)
        if r.returncode: print(r.stderr.decode(errors='replace')[:4000], file=sys.stderr, flush=True); os._exit(2)
        return o
    with ThreadPoolExecutor(3) as p: return list(p.map(one, sources))

def libraries(shim):
    """Unity and Crypto as objects, built once per version of the tree's Arduino shim."""
    files = sorted([*(D / 'Crypto').rglob('*.cpp'), D / 'Unity/unity.c'])
    h = hashlib.sha256(b''.join(f.read_bytes() for f in [*files, *sorted(shim.glob('*.h'))]) + run(CXX, '--version', stdout=subprocess.PIPE).stdout).hexdigest()[:16]
    out = W / f'libs-{h}'
    if not (out / 'done').exists():
        out.mkdir(parents=True, exist_ok=True); inc = ['-O1', '-w', '-DUNITY_INCLUDE_DOUBLE', f'-I{D}/Crypto/src', f'-I{D}/Unity', f'-I{shim}']
        compile_all(files, out, inc); (out / 'done').touch()
    return sorted(out.glob('*.o'))

def fetch(repo, commit, into):
    """Firmware/ and SD/ of a commit; a full SHA that is missing locally comes from origin."""
    top = run('git', '-C', repo, 'rev-parse', '--show-toplevel', stdout=subprocess.PIPE)
    if top.returncode: die(f'{commit} is no folder with Firmware/, and {repo} is no git checkout: use --repo')
    repo = top.stdout.decode().strip()
    if run('git', '-C', repo, 'cat-file', '-e', commit + '^{commit}').returncode:
        r = run('git', '-C', repo, 'fetch', '-q', '--depth=1', '--no-tags', 'origin', commit)
        if r.returncode: die(f'{commit}: neither a folder with Firmware/ nor a commit of {repo}: {r.stderr.decode(errors="replace")}')
    extra = run('git', '-C', repo, 'ls-tree', '--name-only', commit, 'recovery', stdout=subprocess.PIPE).stdout.decode().split()    # main's fallback page
    tar = run('git', '-C', repo, 'archive', commit, 'Firmware', 'SD', *extra, stdout=subprocess.PIPE)
    if tar.returncode or run('tar', 'x', '-C', into, input=tar.stdout).returncode: die(f'cannot unpack {commit}: {tar.stderr.decode(errors="replace")}')

def build(what, repo, mhz, plain):
    """Return the checker built for this tree; built again only when a source changed."""
    name, *patches = what.split('+'); src = Path(name); stamp = hashlib.sha256(f'{mhz} {plain}'.encode())
    (W / 'tmp').mkdir(parents=True, exist_ok=True)
    tag = re.sub(r'\W+', '_', what)[-80:]; out = W / f'{tag}-{mhz}{"-plain" if plain else ""}'; tmp = W / (out.name + '.src')
    shutil.rmtree(tmp, ignore_errors=True); tmp.mkdir()
    if (src / 'Firmware').is_dir():
        for d in ('Firmware', 'SD', *(['recovery'] if (src / 'recovery').is_dir() else [])): shutil.copytree(src / d, tmp / d, ignore=shutil.ignore_patterns('.pio', '.git', 'node_modules', '__pycache__'))
    else: fetch(repo, name, tmp)
    for p in patches:
        r = run('patch', '-p1', '-s', '-d', tmp, '-i', Path(p).resolve(), stdout=subprocess.PIPE)
        if r.returncode: die(f'{p} does not apply: {r.stdout.decode()}{r.stderr.decode()}')
    fw = tmp / 'Firmware'
    for f in sorted([*(fw / 'IotaWatt').rglob('*.*'), *(fw / 'test/shim').rglob('*.*'), *(fw / 'test/test_sdfat_diff').glob('*'), *(fw / 'scripts').glob('*.py'), H / 'mc.inc', H / 'setup.py']):
        if f.is_file(): stamp.update(f.name.encode() + f.read_bytes())
    exe = out / 'mc'
    if exe.exists() and (out / 'stamp').exists() and (out / 'stamp').read_text() == stamp.hexdigest(): shutil.rmtree(tmp); return exe
    r = subprocess.run([sys.executable, '-I', H / 'setup.py', fw, out], env=dict(ENV, MC_SDFAT=str(D / 'ESP8266SdFat/src')), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode: die(r.stdout)
    shutil.rmtree(tmp)
    T, G = out / 'Firmware', out / 'gen'
    inc = [T / 'IotaWatt', T / 'test/shim', T / 'test/mc', G, G / 'generated/webui', G / 'http', D / 'Unity', D / 'ArduinoJson', D / 'Crypto', D / 'Crypto/src', D / 'ESP8266SdFat/src', D / 'ESP8266SdFat/src/FatLib', D / 'ESP8266SdFat/src/SdCard']
    checks = [] if plain else ['-fsanitize=address,undefined,float-cast-overflow', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer']
    flags = ['-std=gnu++17', '-g', '-O2' if plain else '-O1', '-w', '-Uunix', '-Ulinux', f'-DF_CPU={mhz}000000L', '-DARDUINOJSON_ENABLE_COMMENTS=1', '-DARDUINOJSON_ENABLE_ARDUINO_STRING=1',
             '-DIOTAWATT_HOST_TEST', '-DIOTAWATT_EMBED_WEBUI', '-DUNITY_INCLUDE_DOUBLE', '-DIOTA_TEST_SDFAT', *checks, *[f'-I{i}' for i in inc]]
    objects = compile_all(sorted((T / 'test/mc').glob('*.cpp')), out, flags)
    r = run(CXX, *([] if plain else ['-fsanitize=address,undefined']), *objects, *libraries(T / 'test/shim'), '-lz', '-o', exe)
    if r.returncode: die(r.stderr.decode(errors='replace')[:4000])
    (out / 'stamp').write_text(stamp.hexdigest()); return exe

def sweep(exe, seeds, env, jobs, log):
    """Run all seeds; return {class: [(seed, text)]} and the summed counters."""
    found = collections.defaultdict(list); total = collections.Counter(); done = set(); lines = []
    def part(a): return subprocess.run([exe, str(a[0]), str(len(a))], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', env=env).stdout
    with ThreadPoolExecutor(jobs) as p:
        for out in p.map(part, [seeds[i:i+10] for i in range(0, len(seeds), 10)]):
            ended = {int(x) for x in re.findall(r'^SEED (\d+) ', out, re.M)}; done |= ended
            lines += re.findall(r'^(?:FAIL seed=|SEED ).*$', out, re.M)
            if '\nTOTAL ' not in out: print(f'ERROR: the checker itself stopped after seed {max(ended, default=0)}:\n' + out[-1500:], file=sys.stderr)
            for m in re.finditer(r'^FAIL seed=(\d+) (\S+): (.*)$', out, re.M): found[m[2]].append((int(m[1]), m[3]))
            for m in re.finditer(r'^TOTAL (.*)$', out, re.M):
                for k, v in re.findall(r'(\S+)=(\d+)(?= |$)', m[1]): total[k] += int(v)
    if len(done) != len(seeds): die(f'ERROR: {len(seeds)-len(done)} of {len(seeds)} seeds did not finish')
    if log: log.write(''.join(x + '\n' for x in lines))
    return found, total, hashlib.sha256('\n'.join(lines).encode()).hexdigest()[:16]

def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('tree'); a.add_argument('--seeds', default='1-2000'); a.add_argument('--shapes', default='', help='Current file: 0 none 1 linear 2 ring 3 padded ring 4 stock year 5 year before its first wrap 6 one hour')
    a.add_argument('--family', default='', help='none random hidden dead heal oldback rebuild lostack edge fresh dirread'); a.add_argument('--events', default='', help='keep only these kinds, e.g. cut,reset')
    a.add_argument('--ordinary', action='store_true', help='no bad sectors: ' + ORDINARY)
    a.add_argument('--jobs', type=int, default=0, help='processes (default: the CPUs this process may use, at most 3 on a shared machine)'); a.add_argument('--mhz', type=int, default=80)
    a.add_argument('--repo', default=str(H), help='git checkout that has the commits (default: the one this file is in)'); a.add_argument('--compare', default='', help='second tree, run on the same seeds')
    a.add_argument('--max-loss', default='75', help='Wh (= seconds) that may be missing from the totals after a power-up'); a.add_argument('--int-loss', default='75', help='Wh the integration may lose each time Current is set aside'); a.add_argument('--max-stop', default='3660', help='seconds until rows return on a healthy card')
    a.add_argument('--dead-minutes', default='75,120', help='with bad sectors that stay: minutes until Current goes on, and until History and the integration do')
    a.add_argument('--wait', default='600,2100,64', help='seconds, seconds, rows: a row may be given up when nobody could read it that long; the first limit needs a tail of at most that many unreadable rows')
    a.add_argument('--allow', default='', help='classes that are reported but do not fail, e.g. HALFMADE_DIR')
    a.add_argument('--plain', action='store_true', help='without address and undefined-behaviour checks: faster'); a.add_argument('--log', type=Path, help='write one line per seed here')
    a.add_argument('--no-shrink', action='store_true'); a.add_argument('--shrink', default='', help='only shrink these, e.g. LOST:51,OVERWRITE:58'); a.add_argument('--replay', type=int); a.add_argument('--mask', default=''); a.add_argument('-v', action='count', default=0)
    o = a.parse_args(); jobs = o.jobs or min(3, len(os.sched_getaffinity(0)))
    env = dict(ENV, TMPDIR=str(W / 'tmp'), MC_MAXLOSS=o.max_loss, MC_MAXSTOP=o.max_stop, MC_WAIT=o.wait, MC_DEAD=o.dead_minutes, MC_INTLOSS=o.int_loss)
    if o.ordinary: o.events = ORDINARY
    if o.family: env['MC_FAMILY'] = o.family
    if o.events: env['MC_ONLY'] = o.events
    if o.mask: env['MASK'] = o.mask
    exe = build(o.tree, o.repo, o.mhz, o.plain)
    shapes = [s for s in o.shapes.split(',') if s] or ['']
    if len(shapes) == 1 and shapes[0]: env['MC_SHAPE'] = shapes[0]
    if o.replay is not None:
        if o.v: env['VV'] = '1'
        return subprocess.run([exe, '-r', str(o.replay)], env=env).returncode
    def shrink(k, seeds, e):    # the shortest
        r = [subprocess.run([exe, '-s', str(s), k], stdout=subprocess.PIPE, text=True, errors='replace', env=e).stdout for s in seeds]
        return min((x for x in r if x.startswith('MIN')), key=lambda x: x.count('\n'), default=f'MIN {k}: not reproduced\n')
    if o.shrink:
        want = collections.defaultdict(list)
        for x in o.shrink.split(','): want[x.split(':')[0]].append(x.split(':')[1])
        with ThreadPoolExecutor(jobs) as p: print('Minimal sequences:\n' + '\n'.join(p.map(lambda k: shrink(k, want[k], env), want)))
        print('RESULT: only shrunk'); return 0
    lo, _, hi = o.seeds.partition('-'); seeds = list(range(int(lo), int(hi or lo) + 1)); bad = 0
    log = o.log.open('w') if o.log else None
    for shape in shapes:
        e = dict(env, MC_SHAPE=shape) if shape else env
        begun = time.monotonic(); found, total, digest = sweep(exe, seeds, e, jobs, log); took = time.monotonic() - begun
        base = sweep(build(o.compare, o.repo, o.mhz, o.plain), seeds, e, jobs, None)[0] if o.compare else {}
        print(f'== {o.tree}{" shape " + shape if shape else ""} seeds {o.seeds}{" events " + o.events if o.events else ""}{" family " + o.family if o.family else ""}: ' + ' '.join(f'{k}={v}' for k, v in total.items()))
        print(f'   {len(seeds)/took*60:.0f} seeds per minute with {jobs} processes; digest of all seed lines {digest}', flush=True)
        fails = sorted((k for k in found if k[0].isupper() and k not in o.allow.split(',')), key=lambda k: -len(found[k]))
        for k in fails + sorted(set(found) - set(fails)):
            print(f'{"FAIL" if k in fails else "note"} {k:20} {len(found[k]):5} seeds' + (f', {len(base.get(k, []))} on {o.compare}' if o.compare else '') + ': ' + ' '.join(str(s) for s, _ in found[k][:12]))
        for k in sorted(set(base) - set(found)): print(f'     {k:20}     0 seeds, {len(base[k])} on {o.compare}')
        sys.stdout.flush()
        if fails and not o.no_shrink:
            with ThreadPoolExecutor(jobs) as p: print('\nMinimal sequences:\n' + '\n'.join(p.map(lambda k: shrink(k, [s for s, _ in found[k][:2]], e), fails)))
        bad |= bool(fails)
    print('RESULT: ' + ('FAIL' if bad else 'PASS')); return int(bad)
sys.exit(main())
