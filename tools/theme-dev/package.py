"""C2: build a deterministic theme archive, or reproduce all archives and committed dist trees."""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import zlib
from tempfile import TemporaryDirectory
from zipfile import ZipFile, ZipInfo

sys.dont_write_bytecode = True
from check import PATH, THEMES, manifest, measure, require, validate
from scan_private import scan

OFFICIAL = {'board', 'instrument', 'home', 'loadcenter'}
ESBUILD = Path(__file__).resolve().parents[1] / 'node_modules/.bin/esbuild'
RESERVED = Path(__file__).with_name('reserved.js')


def build(folder, target):
    require(not scan([folder]), 'C5: refusing unsafe source')
    source = manifest(folder / 'theme.json', folder.name)
    raw = {}
    if folder.name in OFFICIAL:
        # Shared components can be imported from _kit. Only the entry bundle
        # and explicit public assets ship, never the kit or build scripts.
        public = folder / 'public'
        raw = {p.relative_to(public).as_posix(): p.read_bytes()
               for p in public.rglob('*') if p.is_file()}
        require('app.js' not in raw and 'theme.json' not in raw, 'reserved output name')
        # A view reached through import('./name.js') becomes its own file, and
        # modules both need become a shared chunk. Hashes are uppercase
        # base32, which the SD path rules exclude.
        with TemporaryDirectory() as out:
            subprocess.run([
                ESBUILD, 'src/app.js', '--bundle', '--format=esm', '--target=es2020', '--minify',
                '--splitting', '--chunk-names=[name]-[hash]', '--loader:.css=text',
                f'--inject:{RESERVED}', '--log-level=warning', '--outdir=' + out,
            ], cwd=folder, check=True)
            built = {p.name: p.read_text() for p in Path(out).iterdir()}
        for name in [n for n in raw if n.endswith('.css')]:
            raw[name] = subprocess.run([ESBUILD, '--loader=css', '--minify', '--target=es2020'],
                                       input=raw[name], stdout=subprocess.PIPE, check=True).stdout
        for name, code in built.items():
            for other in built:
                code = code.replace('./' + other, './' + other.lower())
            require(name.lower() not in raw, 'reserved output name')
            raw[name.lower()] = code.encode()
    else:
        assets = measure(folder, False, None)
        assets.pop('theme.json')
        raw = {name: file[0] for name, file in assets.items()}
    entries = {}
    files = []
    for name, data in sorted(raw.items()):
        validate(name, PATH, 'unsafe package path')
        stored = gzip.compress(data, compresslevel=9, mtime=0)
        entries[name + '.gz'] = stored
        files.append(dict(path=name, gz=True, size=len(stored), sha256=hashlib.sha256(stored).hexdigest()))
    source.update(files=files, size=dict(raw=sum(map(len, raw.values())), gz=sum(map(len, entries.values()))))
    entries['theme.json'] = (json.dumps(source, sort_keys=True, indent=2) + '\n').encode()
    with ZipFile(target, 'x') as archive:
        for name, data in sorted(entries.items()):
            info = ZipInfo(name)  # 1980-01-01, stored, independent of filesystem metadata
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            archive.writestr(info, data)
    require(not scan([target]), 'C5: invalid archive')


def reproduce(folder):
    with TemporaryDirectory() as tmp:
        a, b = [Path(tmp) / f'{n}.zip' for n in (1, 2)]
        for target in (a, b):
            subprocess.run([sys.executable, '-B', __file__, folder, target], check=True)
        require(a.read_bytes() == b.read_bytes(), f'C2: non-reproducible zip for {folder.name}')
        dist = folder / 'dist'
        built = Path(tmp) / 'built'
        with ZipFile(a) as archive:
            archive.extractall(built)
        measure(built, True, None)
        if folder.name in OFFICIAL or dist.exists():
            # Do not overwrite contributor files. Compare the complete tree,
            # including missing and extra paths a tracked-only diff could miss.
            actual = {p.relative_to(dist).as_posix(): p.read_bytes() for p in dist.rglob('*') if p.is_file()}
            with ZipFile(a) as archive:
                require(actual == {n: archive.read(n) for n in archive.namelist()},
                        f'C2: stale or missing dist for {folder.name}')
            subprocess.run(['git', 'diff', '--exit-code', 'HEAD', '--', dist], check=True)
        print(f'C2: {folder.name} {hashlib.sha256(a.read_bytes()).hexdigest()}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('theme', type=Path, nargs='?')
    parser.add_argument('output', type=Path, nargs='?')
    args = parser.parse_args()
    # mtime=0 alone does not fix deflate output or gzip's OS byte.
    compressor = (sys.implementation.name, sys.version_info[:3], sys.platform, zlib.ZLIB_RUNTIME_VERSION)
    expected = ('cpython', (3, 12, 3), 'linux', '1.3')
    if compressor != expected:
        sys.exit(f'C2: compressor mismatch: {compressor}, expected {expected}')
    print(f'C2: compressor {compressor}', flush=True)
    if args.output:
        build(args.theme.resolve(), args.output)
    else:
        folders = [args.theme] if args.theme else sorted(p.parent for p in THEMES.glob('*/theme.json'))
        require(folders, 'no themes')
        for theme in folders:
            reproduce(theme.resolve())
