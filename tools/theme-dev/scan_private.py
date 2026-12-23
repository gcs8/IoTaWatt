"""C5: targeted publication checks. Never print captured values or parser errors."""
import argparse
import io
import ipaddress
import json
from pathlib import Path
import re
import sys
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[2]
LIMIT = 8 << 20
NETWORKS = tuple(map(ipaddress.ip_network, (
    '10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16', '127.0.0.0/8',
    '169.254.0.0/16', '0.0.0.0/32', '255.255.255.255/32',
    '192.0.2.0/24', '198.51.100.0/24', '203.0.113.0/24')))
MAC = re.compile(r'(?i)(?<![a-f0-9])(?:[a-f0-9]{2}[:-]){5}[a-f0-9]{2}(?![a-f0-9])')
HA_ID = re.compile(r'(?i)(?<![a-f0-9])[a-f0-9]{12}(?=_)')
IPV6 = re.compile(r'(?i)(?<![\w.])(?:[a-f0-9]{1,4}:|::)[a-f0-9:.]*')
IP = re.compile(r'(?<!\d)(?:\d{1,3}\.){3}\d{1,3}(?!\d)')
AUTH_HEADER = re.compile(r'(?i)\b(?:Basic|Bearer)[ \t]+[\w+/=.~-]+|-{5}BEGIN\b|https?://[^/\s@]+:[^/\s@]+@')
PAIR = re.compile(r'(?i)(?:geo|coord|location|gps|map|\()[^\n\d-]{0,24}'
                  r'(-?\d{1,3}\.\d{4,})\s*[,; ]\s*(-?\d{1,3}\.\d{4,})')
FIELDS = {
    'credential': 'pwd userid orgid authorization oldadmin newadmin newuser bearer',
    'device-number': 'serial serialnumber serial_number sn chipid flashid',
    'location': 'latitude longitude lat lon lng long zip zipcode postal postalcode postal_code',
    'network': 'ssid', 'system': 'sysid systemid', 'identifier': 'mac id bssid',
    'uploader': 'user',
}
KINDS = {name: kind for kind, names in FIELDS.items() for name in names.split()}
CREDENTIAL = r'(?:token|key|pass|passwd|password|secret|auth)'
# Match the suffix directly, without repeatedly consuming long key prefixes.
FIELD_NAME = r'(?<![\w-])(?:cacheKey|hasPassword)|(?<!\w)(?:' + '|'.join(KINDS) + ')|' + CREDENTIAL
FIELD = re.compile(r"""(?ix)(""" + FIELD_NAME + r""")\b['"]?\s*[:=]\s*
                    (?:"([^"\n]*)"|'([^'\n]*)'|([^\s,;}&\]]+))""")
# A minifier hands out every short name, so a variable can be called sn or lat.
# Unquoted code after one, such as a call, is no serial number or place.
SHORT = {'sn', 'lat', 'lon', 'lng', 'zip'}
CODE = re.compile(r'(?![-\d])(?:[\w$]{0,3}\Z|[\w$]*[^\w$.:-]|[\w$.]+\()')
UPLOAD = re.compile(r'(?i)\b(?:influx\w*|uploaders?|emoncms|pvoutput)\b')


def forbidden(name, value, uploader):
    # Only short UI labels, never provider prefixes or opaque long values.
    if (name == 'cacheKey' and isinstance(value, str) and re.fullmatch('[a-zA-Z0-9_.-]{1,16}', value)
            and not re.search('ghp_|glpat-|xox|AKIA', value, re.I)):
        return
    if name == 'hasPassword' and type(value) is bool:
        return
    kind = KINDS.get(name.lower())
    if re.search(CREDENTIAL + r'\Z', name, re.I):
        kind = 'credential'
    if not kind or value in ('', '<redacted>'):
        return
    if kind == 'identifier':
        compact = re.sub('[:-]', '', str(value)).lower()
        if re.fullmatch('[a-f0-9]{12}', compact) and not compact.startswith('02005e'):
            return 'mac'
        return
    if kind == 'uploader' and (not uploader or type(value) is bool):
        return
    if (kind, value) not in [('network', 'HomeNet'), ('system', '00000')]:
        return kind


def matches(text):
    for match in MAC.finditer(text):
        if not match[0].replace('-', ':').lower().startswith('02:00:5e:'):
            yield 'mac', match[0]
    for match in HA_ID.finditer(text):
        if not match[0].lower().startswith('02005e'):
            yield 'mac', match[0]
    for match in IPV6.finditer(text):
        # A selector like a::before is not a partial address. Only
        # disregard complete pseudo-element names, never a bare ::hex.
        if re.match(r'(?i)(?:[a-f0-9]{1,4})?::(?:before|after|backdrop|cue|first-letter|first-line)\b',
                    text[match.start():match.end() + 16]):
            continue
        try:
            address = ipaddress.IPv6Address(match[0].rstrip('.'))
        except ValueError:
            continue
        if address.is_global and not address.is_multicast:
            yield 'public-ip', match[0]
    for match in IP.finditer(text):
        try:
            address = ipaddress.IPv4Address(bytes(map(int, match[0].split('.'))))
        except ValueError:
            continue
        if not any(address in net for net in NETWORKS):
            yield 'public-ip', match[0]
    for match in AUTH_HEADER.finditer(text):
        yield 'credential', match[0]
    for match in PAIR.finditer(text):
        if abs(float(match[1])) <= 90 and abs(float(match[2])) <= 180:
            yield 'location', match[0]


def structured(obj, uploader=False):
    if isinstance(obj, dict):
        uploader |= bool(UPLOAD.search(str(obj.get('type', ''))))
        for name, value in obj.items():
            kind = forbidden(name, value, uploader)
            if kind:
                yield kind, str(value)
            yield from structured(value, uploader or bool(UPLOAD.fullmatch(name)))
    elif isinstance(obj, list):
        for value in obj:
            yield from structured(value, uploader)
    elif isinstance(obj, str):
        yield from matches(obj)
        if obj.lstrip().startswith(('{', '[')):
            try:
                nested = json.loads(obj)
            except ValueError:
                pass
            else:
                yield from structured(nested, uploader)


def lines(text):
    # Also scan ordinary text, JS literals, headers and escaped JSON in logs.
    context = False
    for number, line in enumerate(text.splitlines(), 1):
        line = line.replace(r'\"', '"')
        context = context or bool(UPLOAD.search(line))
        for kind, value in matches(line):
            yield number, kind, value
        for m in FIELD.finditer(line):
            value = next(v for v in m.groups()[1:] if v is not None)
            if m[1] == 'hasPassword' and m[4] in ('true', 'false'):
                continue
            if m[1].lower() in SHORT and m[4] and (CODE.match(m[4]) or m[4] == '0'):
                continue
            kind = forbidden(m[1], value, context)
            if kind:
                yield number, kind, value
        if '}' in line:
            context = False


def inflate(data, bits):
    stream = zlib.decompressobj(bits)
    result = stream.decompress(data, LIMIT + 1)
    if len(result) > LIMIT or not stream.eof or stream.unused_data:
        raise ValueError
    return result


def contents(name, data, depth=0):
    if depth > 3 or len(data) > LIMIT:
        raise ValueError
    if name.endswith('.zip') or data.startswith(b'PK\x03\x04'):
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            entries = archive.infolist()
            if len(entries) > 256 or sum(e.file_size for e in entries) > LIMIT:
                raise ValueError
            yield '', archive.comment.decode('latin1')
            for entry in entries:
                if entry.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
                    raise ValueError
                yield '', entry.filename + '\n' + entry.comment.decode('latin1')
                yield from contents(entry.filename.lower(), archive.read(entry), depth + 1)
    elif name.endswith('.gz') or data.startswith(b'\x1f\x8b'):
        yield from contents(name.removesuffix('.gz'), inflate(data, 31), depth + 1)
    elif data.startswith(b'\x89PNG\r\n\x1a\n'):
        pos = 8
        while pos < len(data):
            size = int.from_bytes(data[pos:pos + 4], 'big')
            tag = data[pos + 4:pos + 8]
            chunk = data[pos + 8:pos + 8 + size]
            pos += size + 12
            if pos > len(data):
                raise ValueError
            if tag in (b'tEXt', b'zTXt', b'iTXt'):
                label, body = chunk.split(b'\0', 1)
                if tag == b'zTXt':
                    body = inflate(body[1:], 15)
                if tag == b'iTXt':
                    compressed = body[0]
                    body = body[2:].split(b'\0', 2)[2]
                    if compressed:
                        body = inflate(body, 15)
                yield '', (label + b':' + body).decode('latin1')
    else:
        yield name, data.decode('utf8', 'replace')


def datalog_bounds(row):
    # Only these status timestamps are non-credential *key fields.
    # Leave strings, other routes and unknown keys subject to both scans.
    if not row.startswith('{"method":"GET","path":"/status?'):
        return row
    record = json.loads(row, object_pairs_hook=unique_fields)
    if record['status'] != 200:
        return row
    body = record['body']
    stats = body.get('stats', {})
    if type(stats.get('last_durable_key')) is int and 0 <= stats['last_durable_key'] <= 0xffffffff:
        del stats['last_durable_key']
    if record['path'] == '/status?datalogs':
        for log in body['datalogs']:
            for field in ('firstkey', 'lastkey'):
                if type(log.get(field)) is int and 0 <= log[field] <= 0xffffffff:
                    del log[field]
    return json.dumps(record)


def unique_fields(pairs):
    if len(dict(pairs)) != len(pairs):
        raise ValueError
    return dict(pairs)


def findings(path):
    if path.is_symlink() or not path.is_file() or path.stat().st_size > LIMIT:
        raise ValueError
    remaining = 2 * LIMIT
    for name, text in contents(path.name.lower(), path.read_bytes()):
        remaining -= len(text)
        if remaining < 0:
            raise ValueError
        if name.endswith('.jsonl'):
            text = '\n'.join(datalog_bounds(row) for row in text.splitlines())
        yield from lines(text)
        if name.endswith(('.json', '.jsonl')):
            rows = text.splitlines() if name.endswith('.jsonl') else [text]
            for number, row in enumerate(rows, 1):
                for kind, value in structured(json.loads(row)):
                    yield number + row[:max(0, row.find(value))].count('\n'), kind, value


def scan(paths):
    failed = False
    count = 0
    for root in paths:
        for path in root.rglob('*') if root.is_dir() and not root.is_symlink() else [root]:
            if path.is_dir() and not path.is_symlink():
                continue
            count += 1
            try:
                for number, kind, _ in findings(path):
                    print(f'{ascii(str(path))}:{number}: {kind}')
                    failed = True
                    break
            except Exception:
                print(f'{ascii(str(path))}: scan incomplete')
                failed = True
    print(f'C5: checked {count} files')
    return failed or not count


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('paths', nargs='*', type=Path)
    defaults = [ROOT / 'themes', ROOT / 'tools/theme-dev']
    if (ROOT / 'recovery').exists():
        defaults.append(ROOT / 'recovery')
    sys.exit(scan(parser.parse_args().paths or defaults))
