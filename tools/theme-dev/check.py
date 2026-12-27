"""Validate theme sources and installed files with optional Acorn comment parsing."""
import argparse
import gzip
import hashlib
import html
from html.parser import HTMLParser
import json
from pathlib import Path
import posixpath
import re
import sys
import subprocess

sys.dont_write_bytecode = True
from scan_private import ROOT, inflate, scan
sys.path.insert(0, str(ROOT / 'Firmware/scripts'))
import recovery_page

THEMES = ROOT / 'themes'
SCHEMA = json.loads((THEMES / 'theme.schema.json').read_bytes())
PROPS = SCHEMA['properties']
PATH = PROPS['files']['items']['properties']['path']
TYPES = {'integer': int, 'boolean': bool, 'string': str, 'array': list, 'object': dict}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def validate(value, spec, where='manifest'):
    """Interpret only the keywords used in theme.schema.json. Fail on schema drift."""
    require(spec.keys() <= {'$schema', 'title', 'type', 'required', 'properties',
            'additionalProperties', 'items', 'minItems', 'uniqueItems', 'pattern',
            'minLength', 'const', 'enum', 'minimum'}, 'unsupported schema keyword')
    if 'const' in spec:
        require(value == spec['const'] and type(value) is type(spec['const']), where)
    if 'enum' in spec:
        require(value in spec['enum'], where)
    if 'type' not in spec:
        return
    require(type(value) is TYPES[spec['type']], where)
    if isinstance(value, dict):
        require(value.keys() >= set(spec['required']), where + ': missing field')
        require(spec['additionalProperties'] is False and value.keys() <= spec['properties'].keys(),
                where + ': unexpected field')
        for name, child in value.items():
            validate(child, spec['properties'][name], where + '.' + name)
    elif isinstance(value, list):
        require(len(value) >= spec['minItems'], where)
        for child in value:
            validate(child, spec['items'], where + '[]')
        if spec['uniqueItems']:
            require(len({json.dumps(v, sort_keys=True) for v in value}) == len(value), where)
    elif isinstance(value, str):
        require(len(value.strip()) >= spec['minLength'], where)
        if 'pattern' in spec:
            require(re.fullmatch(spec['pattern'], value), where)
    elif 'minimum' in spec:
        require(value >= spec['minimum'], where)


def unique(pairs):
    require(len(dict(pairs)) == len(pairs), 'duplicate manifest key')
    return dict(pairs)


def manifest(path, folder):
    data = json.loads(path.read_bytes(), object_pairs_hook=unique)
    schema = SCHEMA
    if folder == 'classic' and path.resolve() in (THEMES / 'classic/theme.json',
                                                   THEMES / 'classic/dist/theme.json'):
        schema = dict(SCHEMA, properties=dict(PROPS, id={'const': 'classic'}))
    validate(data, schema)
    require(data['id'] == ('template' if folder == '_template' else folder), 'id/folder mismatch')
    require(data['api']['min'] <= data['api']['max'], 'API range')
    if data['complete']:
        require(set(data['features']) == set(PROPS['features']['items']['enum']), 'missing features')
    for feature in data['features']:
        route = '#/' if feature == 'dashboard' else '#/' + feature.replace('.', '/')
        require(any(r == route or r.startswith(route + '/') for r in data['routes']),
                'missing route for ' + feature)
    return data


class Markup(HTMLParser):
    """Only actual HTML comments may hide text, not JS/CSS delimiters."""
    def __init__(self):
        super().__init__()
        self.parts = []

    def handle_starttag(self, tag, attrs):
        self.parts.append(self.get_starttag_text())

    def handle_data(self, data):
        self.parts.append(data)


BLOCK_COMMENTS = re.compile(r"""("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')|/\*.*?\*/""", re.S)
BLOCK = re.compile(r"""(?ix)
    https?\s*: | //(?=[a-z0-9_\[])
    | new\s+WebSocket\s*\( | \b(?:eval|Function)\s*\( | document\s*\.\s*write
    | \b(?:setTimeout|setInterval)\s*\(\s*['"`] | <meta\b[^>]*\bhttp-equiv\s*=\s*['"]?\s*refresh\b
    | navigator\s*\.\s*sendBeacon | <script\b(?![^>]*\ssrc\s*=\s*['"]?[^\s'">])
    | /(?:feed/(?:list|data)\.json|nullreq|metrics|DSTtest)\b
""")


# Setup shows or stores these. They are never requested: a default server, two
# examples in empty fields and the address that Prometheus asks for. Allowed only in
# the two files that need it and in the bundle they are built into. This is a lint
# against mistakes, not a sandbox: the device's CSP is what stops requests to other addresses.
SHOWS = re.compile(r'setup-uploads(?:-model)?\.js|setup-[0-9a-z]{8}\.js')
SHOWN = re.compile(r"""(?x)\burl\s*:\s*(['"])http://emoncms\.org\1(?=,\s*apikey\b)
    |\bplaceholder\s*:\s*(['"])http://192\.168\.1\.\d+:\d+\2|(?<==)\s*`\$\{location\.origin\}/metrics`""")


def lint(name, content, recovery=False):
    if name.endswith(('.png', '.webp', '.woff2', '.jpg', '.ico')):
        signatures = {'.png': b'\x89PNG', '.webp': b'RIFF', '.woff2': b'wOF2',
                      '.jpg': b'\xff\xd8', '.ico': b'\0\0\1\0'}
        require(content.startswith(signatures[Path(name).suffix]), 'invalid binary asset')
        return
    text = content.decode()
    if name.endswith(('.js', '.mjs')):
        parser = Path(__file__).with_name('comments.mjs')
        if (ROOT / 'tools/node_modules/acorn').is_dir():
            parsed = subprocess.run(['node', parser], input=content, stdout=subprocess.PIPE,
                                    stderr=subprocess.DEVNULL, timeout=10)
            require(parsed.returncode == 0, 'C4: invalid JavaScript module')
            text = parsed.stdout.decode()
        else:
            # Without the locked parser, stay conservative: // inside a
            # template and /* inside a regexp need not start comments.
            text = re.sub(r'\A(?:\s*(?://[^\r\n\u2028\u2029]*|/\*.*?\*/))+', '', text, flags=re.S)
    elif name.endswith(('.htm', '.html', '.svg')):
        markup = Markup()
        markup.feed(text)
        markup.close()
        text = '\n'.join(markup.parts)
    elif name.endswith('.css'):
        text = BLOCK_COMMENTS.sub(lambda m: m[1] or '', text)
    text = html.unescape(text).replace('http://${peer}/api/v1/summary', '')
    if SHOWS.fullmatch(name):
        text = SHOWN.sub('', text)
    if recovery:
        text = text.replace('https://gcs8.github.io/IoTaWatt/themes/catalog.json', '')
    sources = [text]
    if name.endswith(('.js', '.mjs')):
        # Also catch calls split by block comments, e.g. eval/**/(...).
        sources.append(BLOCK_COMMENTS.sub(lambda m: m[1] or '', text))
    for source in sources:
        require(not BLOCK.search(source.replace(r'\/', '/')),
                'C4: external URL, unsafe code or excluded route')


def previous_size(folder, base):
    # Read blobs, never run code from the comparison tree. The PR merge
    # commit's first parent is the base checked out by Actions.
    prefix = folder.resolve().relative_to(ROOT).as_posix() + '/'
    def git(*args):
        return subprocess.check_output(['git', *args], cwd=ROOT)
    total = 0
    for path in git('ls-tree', '-rz', '--name-only', base, '--', prefix).decode().split('\0'):
        if not path or path[len(prefix):].startswith(('README.md', 'screenshots/')):
            continue
        data = git('show', base + ':' + path)
        total += len(data if path.endswith('.gz') else gzip.compress(data, mtime=0))
    return total


def measure(folder, package, base):
    files = {}
    for p in folder.rglob('*'):
        require(not p.is_symlink(), 'symlink')
        if not p.is_file():
            continue
        rel = p.relative_to(folder).as_posix()
        if not package and (rel == 'README.md' or rel.startswith('screenshots/')):
            continue
        validate(rel, PATH, 'unsafe SD path')
        name = rel.removesuffix('.gz')
        validate(name, PATH, 'unsafe base path')
        require(name not in files, 'duplicate asset')
        require(p.stat().st_size <= 512 * 1024, 'file too large')
        stored = p.read_bytes()
        compressed = rel != name
        raw = inflate(stored, 31) if compressed else stored
        require(len(raw) <= 256 * 1024, 'C3: raw file >256 KiB')
        lint(name, raw)
        cost = len(stored) if compressed else len(gzip.compress(raw, mtime=0))
        files[name] = raw, cost, compressed, stored
    require(len(files) <= 40, 'C3: more than 40 files')
    require('index.htm' in files and files['index.htm'][1] <= 4096, 'C3: missing or large entry')
    require(re.search(rb"""(?i)<a\b[^>]*\shref\s*=\s*['"]/recovery['"]""", files['index.htm'][0]),
            'missing recovery link')
    # Count static dependencies recursively. Dynamic imports belong to later routes.
    pending = ['index.htm']
    seen = set()
    while pending:
        name = pending.pop()
        if name in seen:
            continue
        require(name in files, 'missing dashboard asset')
        seen.add(name)
        if not name.endswith(('.htm', '.js', '.mjs', '.css')):
            continue
        for ref in re.findall(r"""(?:\b(?:src|href)\s*=|\bfrom\s*|@?import\s*|url\()\s*['"]?([^'"\s)>{]+)""", files[name][0].decode()):
            ref = re.split('[?#]', ref)[0]
            if not ref or ref.startswith(('/', 'data:', '(')):
                continue
            if ref.endswith(('.css', '.js', '.mjs', '.woff2', '.svg', '.webp', '.png')):
                pending.append(posixpath.normpath(posixpath.join(posixpath.dirname(name), ref)))
    dashboard = sum(files[n][1] for n in seen)
    total = sum(len(v[0]) for v in files.values())
    zipped = sum(v[1] for v in files.values())
    require(dashboard <= 60 * 1024, 'C3: dashboard >60 KiB gzip')
    require(total <= 512 * 1024 and zipped <= 150 * 1024, 'C3: theme budget')
    delta = f' ({zipped - previous_size(folder, base):+d})' if base else ''
    print(f'{folder.parent.name}/{folder.name}: {len(files)} files, raw {total}, gzip {zipped}{delta}, dashboard gzip {dashboard}')
    return files


def check(folder, base=None):
    require(not folder.is_symlink(), 'symlink')
    source = manifest(folder / 'theme.json', folder.name)
    dist = folder / 'dist'
    if dist.exists():
        require(not dist.is_symlink(), 'symlink')
        built = manifest(dist / 'theme.json', folder.name)
        require({k: v for k, v in built.items() if k not in ('size', 'files')} == source,
                'stale dist manifest')
        for file in folder.rglob('*'):
            if file.is_file() and dist not in file.parents and file.suffix != '.md':
                lint(file.name, file.read_bytes())
        files = measure(dist, True, base)
    else:
        built = source
        files = measure(folder, False, base)
    if dist.exists() or 'files' in built or 'size' in built:
        files.pop('theme.json')
        require(len(files) == len(built['files']), 'file count mismatch')
        raw_size = gz_size = 0
        for item in built['files']:
            raw, cost, compressed, stored = files.pop(item['path'])
            require(item['gz'] == compressed and item['size'] == len(stored)
                    and item['sha256'] == hashlib.sha256(stored).hexdigest(), 'file mismatch')
            raw_size += len(raw)
            gz_size += cost
        require(built['size'] == dict(raw=raw_size, gz=gz_size), 'size mismatch')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('themes', type=Path, nargs='*')
    parser.add_argument('--compare', choices=['HEAD^'], help='show compressed byte deltas')
    args = parser.parse_args()
    recovery = ROOT / 'recovery'
    roots = args.themes or [THEMES, ROOT / 'tools/theme-dev']
    if not args.themes and recovery.exists():
        roots.append(recovery)
    if scan(roots):
        return 1
    folders = args.themes or [p for p in THEMES.iterdir() if p.is_dir()
                             and p.name not in ('_fixtures', '_build', '_kit')]
    require(folders, 'no themes')
    for folder in folders:
        check(folder, args.compare)
    if not args.themes:
        for file in (THEMES / '_kit').rglob('*'):
            if file.is_file() and file.suffix != '.md':
                lint(file.name, file.read_bytes())
    if not args.themes and recovery.exists():
        for p in recovery.rglob('*'):
            if p.is_file():
                lint(p.name, p.read_bytes(), True)
        # As embedded: one document, not its sources.
        for name, data, limit in [('recovery', recovery_page.page()[0], 16),
                                  (recovery_page.LIBRARY, recovery_page.library(), 4)]:
            size = len(gzip.compress(data, mtime=0))
            print(f'{name}: raw {len(data)}, gzip {size} of {limit * 1024}')
            require(size <= limit * 1024, 'C3: embedded asset too large')
    print('C1/C3/C4 passed')


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, KeyError, ValueError, UnicodeError, RecursionError) as exc:
        sys.exit(str(exc) if type(exc) is ValueError else 'Invalid theme files')
