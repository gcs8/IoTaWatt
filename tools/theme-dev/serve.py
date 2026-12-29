"""Loopback-only theme preview. Device traffic requires explicit --device."""
import argparse
import base64
import hashlib
import hmac
import http.client
from http.cookies import SimpleCookie
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from email.parser import BytesParser
from email.policy import default
import ipaddress
import json
import mimetypes
from pathlib import Path
import re
import secrets
import socket
import sys
from threading import BoundedSemaphore, Lock, Timer
from typing import Any
import time
from urllib.parse import parse_qs, quote, unquote, urlsplit
from urllib.request import parse_http_list, parse_keqv_list

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'Firmware/scripts'))
sys.dont_write_bytecode = True
import recovery_page  # the same join the firmware build embeds
from access import Access
from firmware_mock import FILES, Firmware, create, guard, stamp
from history import History
from wifi_mock import LOG, Radio, files, tail
from integrators import CONFIG as SUMS, Integrators

SCENARIOS = ROOT / 'themes/_fixtures/scenarios'
ID = re.compile('[a-z][a-z0-9-]{1,22}')
CSP = ("default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
       "img-src 'self' data:; font-src 'self'; connect-src 'self' http:; "
       "frame-ancestors 'none'; base-uri 'self'; form-action 'self'")
CONFIG = '/config+1.txt'
BURDEN = '/esp_spiffs/config/device/burden.txt'
GONE = ('<!doctype html><html lang=en><meta charset=utf-8><meta name=color-scheme content="light dark">'
        '<title>Theme not found</title><h1>Theme not found</h1><p><a href=/>Open the current theme</a>'
        '<p><a href=/recovery>Recovery</a></html>')
# What a meter short of memory answers to /status?stats, from the Home Assistant capture.
LOW_MEMORY = next(row['body'] for row in map(json.loads, (ROOT / 'Firmware/test/ha/golden.jsonl').read_text().splitlines())
                  if row['url'] == '/status?stats=yes' and row['body'].startswith('{"stats":{"pressure_degraded"'))
# Invented uploaders in good and bad states.
UPLOADS = json.loads((ROOT / 'themes/_fixtures/uploaders.json').read_bytes())
for section in (s for state in UPLOADS.values() for s in state['config'].values() if isinstance(s, dict)):
    # Stored as pairs, because the private data check reads such names as credentials.
    section.update(section.pop('more', []))
    if 'tagset' in section:
        section['tagset'] = [dict(zip(('key', 'value'), tag)) for tag in section['tagset']]
# Fields current firmware adds to the upstream status captures.
HEALTH = dict(sd_ok=True, sd_readonly=False, storage_state=1, log_failed=False, min_heap=14200, reset_reason=4)
# What the built-in UI loads. Its pages come from SD/, as in a firmware build.
CLASSIC = ('iotanav.js', 'cnfstyle.css', 'bootstrap.min.css', 'bootstrap.min.js', 'edit.htm')
MAX = 1 << 20
REQUEST_SECONDS = 20
WORKERS = 8


def request_json(data):
    value = json.loads(data)
    pending = [(value, 0)]
    while pending:
        node, depth = pending.pop()
        if depth > 32:
            raise ValueError
        if isinstance(node, (dict, list)):
            children = node.values() if isinstance(node, dict) else node
            pending.extend((child, depth + 1) for child in children)
    return value


def encode(value):
    if isinstance(value, bytes):
        return value
    if not isinstance(value, str):
        value = json.dumps(value, separators=(',', ':'), allow_nan=False)
    return value.encode()


def digest(body):
    return base64.urlsafe_b64encode(hashlib.sha256(body).digest()).decode()


def valid_id(name, folder=None):
    if name == 'classic':
        return folder is not None and folder.is_dir() and folder.resolve() == ROOT / 'themes/classic'
    return ID.fullmatch(name) and name not in ('api', 'lib', 'recovery')


def asset(folder, name):
    if not re.fullmatch(r'[a-z0-9._-]+(?:/[a-z0-9._-]+)?', name) or '..' in name:
        return None
    path = folder / name
    if path.is_file() and path.resolve().is_relative_to(folder.resolve()):
        return path


def phase_tag(item):
    return item.get('phase_tag')


def resolve_phase(service, item, inputs):
    """Refresh mock metadata when the editor changes a reference or a tag."""
    if not service:
        return 'none', 'unknown'
    if item.get('type') == 'VT' and service == 'single':
        return 'A', 'inferred'
    if phase_tag(item):
        return phase_tag(item), 'explicit'
    if service == 'split' and item.get('double'):
        return 'AB', 'inferred'
    vt = inputs.get(item.get('vchan', 0), {})
    ref = 'A' if service == 'single' else phase_tag(vt)
    lines = {'single': 'A', 'split': 'AB', 'three': 'ABC'}.get(service, '')
    unknown = ('unknown', 'unknown')
    if not ref or ref not in list(lines) or vt.get('type') != 'VT':
        return unknown
    offset = lines.index(ref)
    shift = item.get('vphase', 0) % 360
    angle = round(shift / 30) * 30
    if abs(shift - angle) > 12:
        return unknown
    angle %= 360
    scale = item.get('vmult', 1) * (2 if item.get('double') else 1)
    if abs(scale - 1) <= .02:
        if len(lines) < 3 and angle in (0, 180):
            return lines[(offset + angle // 180) % len(lines)], 'inferred'
        steps = (0, 120, 240, 180, 300, 60)
        if len(lines) == 3 and angle in steps:
            return lines[(offset + steps.index(angle)) % 3], 'inferred'
    if len(lines) == 3 and abs(scale - 1.732) <= .02 and angle in (330, 90, 210):
        return ('AB', 'BC', 'CA')[(offset + (330, 90, 210).index(angle)) % 3], 'inferred'
    return unknown


def metadata(template, config):
    info = config.get('device', {})
    service = info.get('service')
    result = dict(template, name=info.get('name', template['name']), svc=service,
                  ph_labels=info.get('phase_labels', []))
    inputs = {i: x for i, x in enumerate(config.get('inputs', [])) if x}
    result['in'] = []
    for original in template['in']:
        item = inputs.get(original['ch'], {})
        phase, source = resolve_phase(service, item, inputs)
        channel = original['ch'] if item.get('type') == 'VT' else item.get('vchan', 0)
        flags = sum(1 << bit for bit, flag in enumerate(('double', 'signed', 'reverse')) if item.get(flag))
        result['in'].append(dict(original, n=item.get('name', original['n']), ph=phase,
                                 ph_src=source, role=item.get('role', 'circuit'), vc=channel, f=flags))
    result['out'] = [dict(n=x['name'], u=x['units']) for x in config.get('outputs', [])]
    return result


def overlay(original, markers):
    # Null array entries leave the corresponding input untouched.
    if isinstance(markers, dict):
        result = dict(original or {})
        for name, child in markers.items():
            result[name] = overlay(result.get(name), child)
        return result
    if isinstance(markers, list):
        result = list(original)
        for i, child in enumerate(markers):
            if child is not None:
                result[i] = overlay(result[i], child)
        return result
    return markers


class Device:
    def __init__(self, args):
        self.args = args
        self.lock = Lock()
        self.routes = {}
        for line in (SCENARIOS / args.scenario / 'routes.jsonl').read_text().splitlines():
            row = json.loads(line)
            self.routes.setdefault(row['path'], []).append(row)
        self.history = History(self.routes)
        self.files = files(b'12/22/26 23:10:04 <b>Mock</b> log\n')
        self.radio = Radio(args.fast)
        self.removed = set()
        self.firmware = Firmware(args.fault)
        if args.fault == 'files':
            self.files.update(FILES)
            self.files.update({'/iotawatt/iotalog.log.damaged-1797000000': b'L' * 1048576,
                               '/iotawatt/histlog.log.damaged-1797000001': b'H' * 262144,
                               '/iotawatt/integrations/Net.log.damaged-1797000002': b'N' * 262144,
                               '/iotawatt/integrations/Net.log': b'A' * 512,
                               '/iotawatt/iotalog.log.damaged-1/notes.txt': b'not a log'})
            self.files.update({f'/many/{i}.txt': b'x' for i in range(101)})
            self.files['/tables.txt'] = (ROOT / 'SD/tables.txt').read_bytes()
        if args.fault == 'corrupt-theme':
            self.files.update({
                '/themes/torn/theme.json': b'{"id": "torn", "name": "To',
                '/themes/torn/index.htm': b'<h1>Torn',
                '/themes/hostile/theme.json': encode(dict(
                    schema=1, id='hostile', name='<img src=x onerror=alert(1)>\n"Official"', version='1',
                    author='</script>', api=dict(min=1, max=1), requires_caps=[], complete=False, files=[
                        dict(path='index.htm', gz=False, size=4, sha256='0' * 64)])),
                '/themes/hostile/index.htm': b'evil',
                '/themes/Bad"Name/x.txt': b'x'})
        if args.fault == 'broken-sdwebui':
            # sdwebui is on and every page file on the card throws.
            self.files.update({'/' + name: b'throw new Error("SD asset")' for name in (
                'index.htm', 'iotanav.js', 'cnfstyle.css', 'bootstrap.min.css', 'bootstrap.min.js',
                'recovery', 'recovery.js', 'recovery.css', 'steadfast-api.v1.js',
                'recovery/index.htm', 'login/index.htm',
                'recovery.gz', 'login.gz', 'steadfast-api.v1.js.gz', 'steadfast-api.v1.js/index.htm')})
        # Like FAT: a folder stays when its last file goes.
        self.dirs = {folder for path in self.files for folder in self.parents(path)}
        self.restarted = False
        self.polls = 0
        self.started = self.booted = time.monotonic()
        self.tokens = 10
        self.last = self.started
        self.nonce = secrets.token_hex(16)
        self.realm = self.routes['/status?device'][0]['body']['device']['name']
        self.theme = 'template' if args.theme.name == '_template' else args.theme.name
        self.restricted = args.scenario == 'restricted' or args.fault == 'restricted'
        self.no_sd = args.scenario == 'no-sd'
        self.boot = 42
        self.access = Access(args.digest, args.scenario == 'locked')
        self.config = None
        for item in self.routes.get('/config.txt', []):
            if item['status'] == 200:
                self.config = encode(item['body'])
        self.in_flight = Lock()
        if args.sentinels:
            if not self.config:
                raise ValueError('sentinels require a stored config')
            markers = json.loads((SCENARIOS.parent / 'config-sentinels.json').read_bytes())
            self.config = encode(overlay(json.loads(self.config), markers))
        # Upload sections for the configuration and how the meter reports them.
        self.uploads = {}
        if args.fault in UPLOADS:
            self.config = encode({**json.loads(self.config or '{}'), **UPLOADS[args.fault]['config']})
            self.uploads = {row['id'].lower(): row for row in UPLOADS[args.fault]['status']}
        self.integrators = Integrators(args.fault == 'integrators')
        if args.fault == 'integrators':
            self.config = encode({**json.loads(self.config or '{}'), **SUMS})
        self.factors = {x['channel']: float(x.get('cal') or 0) for x in json.loads(self.config or '{}').get('inputs') or []
                        if x and x.get('type') == 'VT'}
        self.series = None  # recorded, until a save changes the names
        self.record = None
        if args.record:
            import os
            self.record = open(args.record, 'x', encoding='utf8',
                               opener=lambda path, flags: os.open(path, flags, 0o600))

    def rename(self):
        """Name the series after the saved configuration, as the meter does."""
        config = json.loads(self.config)
        inputs = [x for x in config.get('inputs') or [] if x and 'channel' in x]
        outputs = config.get('outputs') or []
        if not all('name' in x for x in inputs) or not all({'name', 'units', 'script'} <= o.keys() for o in outputs):
            return  # a fragment from a test of the client module
        for x in inputs:
            self.history.add(x['channel'], x.get('type') == 'VT')
        self.series = [dict(name=x['name'], unit='Volts' if x.get('type') == 'VT' else 'Watts') for x in inputs]
        self.series += [dict(name=o['name'], unit=o['units']) for o in outputs]
        self.history.names = {x['name']: x['channel'] for x in inputs}
        for o in outputs:
            channels = [int(ch) for ch in re.findall(r'@(\d+)', str(o['script']))]
            self.history.names[o['name']] = [ch for ch in channels if ch in self.history.inputs] or [0]

    def volts(self, channel, factor):
        """/vcal: the recorded voltage with another factor. 0 on an input without a transformer."""
        rows = self.routes['/status?inputs&outputs'][0]['body']['inputs'] if '/status?inputs&outputs' in self.routes else []
        volts = next((row['Vrms'] for row in rows if row['channel'] == channel and 'Vrms' in row), 0)
        self.looks = getattr(self, 'looks', 0) + 1
        if not volts or not self.factors.get(channel):
            return 0
        return round(volts * factor / self.factors[channel] * (1 + .001 * (self.looks % 3 - 1)), 5)

    @staticmethod
    def parents(path):
        parts = path.split('/')
        return {'/'.join(parts[:i]) for i in range(2, len(parts))}

    def valid_theme(self, name):
        return valid_id(name, self.args.theme.parent / name)

    def folder(self, name):
        if not self.valid_theme(name) or name in self.removed:
            return None
        base = self.args.theme if name == self.theme else self.args.theme.parent / name
        if base.is_symlink() or (base / 'dist').is_symlink():
            return None
        if (base / 'dist').is_dir():
            base = base / 'dist'
        if asset(base, 'theme.json') and (asset(base, 'index.htm') or asset(base, 'index.htm.gz')):
            return base

    def selection(self, cookie):
        device = json.loads(self.config or '{}').get('device', {})
        configured = device.get('theme') if isinstance(device, dict) else None
        chosen = cookie or configured or self.theme
        reason = 'boot_tier' if self.restricted else 'no_sd' if self.no_sd else 'missing'
        served = 'recovery'
        if not self.restricted and not self.no_sd:
            for candidate in (chosen, configured, self.theme):
                if isinstance(candidate, str) and self.folder(candidate):
                    served = candidate
                    reason = 'ok' if chosen == candidate else 'missing'
                    break
        return dict(selected=chosen, served=served, default=configured or self.theme,
                    reason=reason, override=cookie)

    def listing(self, prefix):
        """Entries directly below prefix, from memory and the installed theme folders."""
        paths = set(self.files)
        for path in self.args.theme.parent.iterdir():
            name = 'template' if path.name == '_template' else path.name
            base = self.folder(name) if path.is_dir() and (path.name == name or name == self.theme) else None
            if base:
                paths.update(f'/themes/{name}/' + p.relative_to(base).as_posix() for p in base.rglob('*') if p.is_file())
        entries = {}
        for path in paths:
            if path.startswith(prefix):
                name, _, below = path[len(prefix):].partition('/')
                entries[name] = 'dir' if below else 'file'
        for path in self.dirs:
            if path.startswith(prefix):
                entries[path[len(prefix):].partition('/')[0]] = 'dir'
        return [dict(type=kind, name=name) for name, kind in sorted(entries.items())]

    def now(self):
        """The meter's clock runs on from the moment of the capture."""
        return int(self.history.captured + time.monotonic() - self.booted)

    def uploaders(self):
        """As the firmware: its order, PVOutput last, and refused sections are missing."""
        config, rows = json.loads(self.config or '{}'), []
        for name in ('Emoncms', 'influxDB', 'influxDB2', 'PVoutput'):
            section, seed = config.get(name.lower()), self.uploads.get(name.lower())
            if not isinstance(section, dict) or self.args.fault in UPLOADS and seed is None:
                continue
            seed = seed or {}
            row = dict(id=name, status=seed.get('status', 'stopped' if section.get('stop') else 'running'))
            # gain: seconds of backlog sent per second
            # Stopped: the newest value sent stays the same.
            behind = seed.get('age', 5) - (seed.get('gain', 0 if row['status'] == 'stopped' else 1) - 1) * (time.monotonic() - self.booted)
            row['lastpost'] = seed.get('lastpost', self.now() - int(max(5, behind)))
            if 'message' in seed:
                row['message'] = seed['message']
            rows.append(row)
        return rows

    def reconfigure(self, old):
        """A section with a new revision starts over, any other keeps running as it was."""
        new = json.loads(self.config)
        for key in ('emoncms', 'influxdb', 'influxdb2', 'pvoutput'):
            if isinstance(new.get(key), dict) and new[key].get('revision') != (old.get(key) or {}).get('revision'):
                self.uploads[key] = {'lastpost': self.now() - 5} if new[key].get('stop') else {}

    def attention(self, status):
        """--fault attention: things that work, but need someone."""
        for row in status.get('inputs', []):
            if row['channel'] == 3:
                row['reversed'] = True
        if 'stats' in status:
            status.update(update_mode='unsigned', update_persistent_unsigned=True, update_warning='Firmware signatures not required')
            status['stats'] = {**status['stats'], 'lowbat': True}
        if 'wifi' in status:
            status['wifi'] = {**status['wifi'], 'RSSI': -81}

    def restart(self):
        self.restarted = True
        self.boot += 1
        self.started = time.monotonic()

    def throttle(self):
        now = time.monotonic()
        self.tokens = min(10, self.tokens + (now - self.last) / .4)
        self.last = now
        if self.tokens < 1:
            return True
        self.tokens -= 1
        return False

    @property
    def locked(self):
        return self.access.locked

    def admin(self, request):
        return not self.locked or self.login(request) == 'admin'

    def login(self, request):
        """The name a valid Digest login belongs to."""
        authorization_header = request.headers.get('Authorization', '')
        if not authorization_header.startswith('Digest '):
            return None
        try:
            fields = parse_keqv_list(parse_http_list(authorization_header[7:]))
            login = fields['username']
            phrase = self.access.known[login]
            if (login, fields['realm'], fields['uri'], fields['nonce'], fields['qop']) != (
                    login, self.realm, request.path, self.nonce, 'auth'):
                return None
            def md5(*parts):
                return hashlib.md5(':'.join(parts).encode(), usedforsecurity=False).hexdigest()
            expected = md5(md5(login, self.realm, phrase), self.nonce, fields['nc'],
                           fields['cnonce'], 'auth', md5(request.command, request.path))
            return login if hmac.compare_digest(expected, fields['response']) else None
        except (KeyError, ValueError, TypeError):
            return None


class Preview(ThreadingHTTPServer):
    device: Device

    def __init__(self, *args):
        super().__init__(*args)
        self.slots = BoundedSemaphore(WORKERS)

    def process_request(self, request, client_address):
        if not self.slots.acquire(blocking=False):
            self.shutdown_request(request)
            return
        try:
            super().process_request(request, client_address)
        except Exception:
            self.slots.release()
            raise

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self.slots.release()


class Handler(BaseHTTPRequestHandler):
    server: Preview

    def remaining(self):
        remaining = self.deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError
        return remaining

    def expire(self):
        for stream in (self.connection, self.upstream):
            if stream is not None:
                try:
                    stream.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass

    def handle(self):
        # An inactivity timeout alone restarts with each byte. Start a hard
        # deadline before reading the request line and include proxy I/O.
        self.deadline = time.monotonic() + REQUEST_SECONDS
        self.upstream = None
        timer = Timer(REQUEST_SECONDS, self.expire)
        timer.start()
        try:
            super().handle()
        except OSError:
            self.close_connection = True
        finally:
            timer.cancel()
            timer.join()

    def log_message(self, format, *args):
        pass  # URLs and headers can contain private data.

    def reply(self, code, body='', headers=None):
        payload = encode(body)
        fields = {'Content-Type': 'text/plain', 'Cache-Control': 'no-store', **(headers or {})}
        self.send_response(code)
        for name, value in fields.items():
            self.send_header(name, value)
        if code != 304:
            self.send_header('Content-Length', str(len(payload)))
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(payload)

    def static(self, folder, name):
        plain = asset(folder, name)
        gz = asset(folder, name + '.gz') if not name.endswith('.gz') else None
        accepts = re.search(r'\bgzip\b(?!\s*;\s*q=0(?:\.0*)?(?:,|$))',
                            self.headers.get('Accept-Encoding', ''), re.I)
        file = gz if gz and accepts else plain
        if not file:
            return self.reply(406, 'gzip required') if gz else self.reply(404)
        data = file.read_bytes()
        etag = 'W/"' + digest(data) + '"'
        if name == 'theme.json':  # as the meter: size, time, place, and a number for this start
            etag = f'W/"{len(data)}-1-1-{self.dev.boot:x}"'
        hashed = re.search(r'-[a-f0-9]{8}\.', name)
        headers = {'ETag': etag, 'Vary': 'Accept-Encoding',
                   'Cache-Control': 'public, max-age=31536000, immutable' if hashed else 'no-cache',
                   'Content-Type': mimetypes.guess_type(name)[0] or 'application/octet-stream'}
        if file == gz:
            headers['Content-Encoding'] = 'gzip'
        if name.endswith('.htm'):
            headers['Content-Security-Policy'] = CSP
        if self.headers.get('If-None-Match') == etag:
            return self.reply(304, headers=headers)
        self.reply(200, data, headers)

    def challenge(self):
        self.reply(401, 'IoTaWatt-Login', {'Content-Type': 'text/html', 'WWW-Authenticate':
                                           f'Digest realm="{self.dev.realm}",qop="auth",nonce="{self.dev.nonce}"'})

    # The meter never answers 403 (#195). Older firmware did.
    def refuse(self, status, text=None):
        self.reply(403 if self.dev.args.scenario == 'legacy-fw' else status, *[text] if text else [])

    def proxy(self, path, writing):
        args = self.dev.args
        if writing:
            if not args.allow_writes or path not in ('/command', '/edit', '/api/v1/remove', '/auth', CONFIG):
                return self.reply(403)
        elif self.command != 'GET' or not (path in ('/query', '/status', '/tables.txt')
                or re.fullmatch('/api/v1/[a-z0-9-]+', path)
                or (args.allow_writes and path == '/config.txt')):
            return self.reply(403)
        target = urlsplit(args.device)
        conn = http.client.HTTPConnection(target.hostname, target.port, timeout=self.remaining())
        try:
            headers = {k: self.headers[k] for k in ('Content-Type', 'X-configSHA256',
                       'X-IotaWatt-Request') if k in self.headers}
            conn.connect()
            self.upstream = conn.sock
            self.upstream.settimeout(self.remaining())
            conn.request(self.command, self.path, self.body or None, headers)
            response = conn.getresponse()
            payload = response.read(MAX + 1)
            if len(payload) > MAX or 300 <= response.status < 400:
                return self.reply(502)
            headers = {k: response.getheader(k) for k in ('Content-Type', 'Retry-After',
                       'X-configSHA256') if response.getheader(k)}
            self.reply(response.status, payload, headers)
        except (OSError, http.client.HTTPException):
            self.reply(502)
        finally:
            conn.close()

    def install(self, image):
        dev = self.dev
        status, text, build = dev.firmware.install(image, self.query.get('older') == ['yes'])
        if build:
            dev.firmware.build = build
            dev.restart()
        self.reply(status, text, {'X-IotaWatt-Build': build} if build else None)

    def write_mock(self, path):
        dev = self.dev
        payload = self.body
        target = path
        removing = path == '/api/v1/remove' and self.command == 'POST' and dev.args.scenario != 'legacy-fw'
        if path == '/edit' and self.command == 'POST':
            prefix = 'Content-Type: ' + self.headers.get('Content-Type', '') + '\r\n\r\n'
            message = BytesParser(policy=default).parsebytes(prefix.encode() + payload)
            parts = [p for p in message.iter_parts() if p.get_filename()]
            if len(parts) != 1:
                return self.reply(400)
            target = '/' + (parts[0].get_filename() or '').lstrip('/')
            payload = parts[0].get_payload(decode=True)
            if not isinstance(payload, bytes):
                return self.reply(400)
        elif path == '/edit' or removing:
            target = self.query.get('path', [''])[0]
        elif path in ('/update/mode', '/update/upload', '/update/sd'):
            if not dev.locked or self.headers.get('X-IotaWatt-Update') != '1':
                return self.refuse(428 if dev.locked else 423, 'Set an admin password before using local updates.')
            if path == '/update/upload':
                kind = re.search(rb'\r\n\r\nMOCK (installed|installed, reply lost|refused, reply lost)\r\n', payload)
                if kind:
                    if b'refused' not in kind[1]:
                        dev.restart()
                    if b'lost' not in kind[1]:
                        return self.reply(200, 'Firmware installed, restarting.')
                    self.close_connection = True
                    return
                match = re.search(rb'\r\n\r\n(.*)\r\n--', payload, re.S)
                return self.install(match[1] if match else b'')
            form = {k: v[0] for k, v in parse_qs(payload.decode()).items()}
            if path == '/update/sd':
                return self.install(dev.files.get(form.get('path', ''), b''))
            return self.reply(*dev.firmware.change(form))
        elif path == '/wifi' and self.command == 'POST':
            fields = parse_qs(payload.decode(), keep_blank_values=True)
            name = dev.radio.name or dev.routes['/status?wifi'][0]['body']['wifi']['SSID']
            return self.reply(*dev.radio.change(*(fields.get(k, [''])[0] for k in ('ssid', 'psk')), dev.now(), name))
        elif path not in (CONFIG, '/auth', '/command'):
            return self.reply(404)
        headers = {}
        previous = self.headers.get('X-configSHA256')
        if target == CONFIG:
            if self.command != 'POST':
                return self.reply(405)
            if previous != digest(dev.config or b''):
                return self.reply(409, 'Config not current')
            if len(payload) > 16384:
                return self.reply(413)
            obj = request_json(payload)
            if not isinstance(obj, dict) or not isinstance(obj.get('device', {}), dict):
                return self.reply(400)
            if dev.locked and obj.get('device', {}).get('name', dev.realm) != dev.realm:
                return self.reply(409)
            if '/api/v1/live?meta=1' in dev.routes and dev.args.scenario != 'legacy-fw':
                metadata(dev.routes['/api/v1/live?meta=1'][0]['body']['meta'], obj)
            old = json.loads(dev.config or '{}')
            dev.config = payload
            dev.reconfigure(old)
            dev.rename()
            headers['X-configSHA256'] = digest(payload)
        elif path == '/edit' or removing:
            if dev.args.fault == 'files' and guard(target) or dev.args.fault != 'files' and (
                    not re.fullmatch(r'/(?:themes|user|backup)/[a-zA-Z0-9._/-]+', target) or '..' in target):
                return self.refuse(*(guard(target) or (423,)))
            if self.command == 'PUT':
                return self.reply(*create(target, dev.files, dev.dirs))
            if removing or self.command == 'DELETE':
                gone = [k for k in (*dev.files, *dev.dirs) if (k + '/').lower().startswith(target.lower() + '/')]
                # smallEnough counts entries below the target, but the target is level one.
                if len(gone) > 101 or any(k in dev.dirs and k.count('/') - target.count('/') >= 6 for k in gone):
                    return self.reply(409, 'Nothing deleted: over 100 files and folders in it, over 6 levels, or unreadable. '
                                           'Delete parts of it first, or use a card reader.\r\n')
                for key in gone:
                    dev.files.pop(key, None)
                    dev.dirs.discard(key)
                if target.count('/') == 2 and target.startswith('/themes/'):
                    dev.removed.add(target[8:])
                elif not gone:
                    return self.reply(400, 'BAD PATH')
            else:
                target = target.lower()
                if target in dev.dirs or dev.parents(target) & dev.files.keys():
                    return self.reply(500, 'Upload write failed')
                dev.files[target] = payload
                dev.dirs |= dev.parents(target)
        elif path == '/command':
            if 'resetintegration' in self.query:
                return self.reply(*dev.integrators.reset(json.loads(dev.config or '{}'), self.query, dev.locked))
            if 'safemode' in self.query:
                dev.restricted = False
            if 'restart' in self.query:
                dev.restart()
                if not dev.args.fast:
                    dev.radio.away(8)
            if 'disconnect' in self.query:
                dev.radio.away(600)
        elif path == '/auth':
            return self.reply(*dev.access.change(payload))
        if dev.record:
            event = dict(method=self.command, path=self.path, target=target,
                         headers={'X-configSHA256': previous},
                         body=json.loads(payload) if target == CONFIG else None)
            print(json.dumps(event), file=dev.record, flush=True)
        self.reply(200, 'OK', headers)

    def route(self):
        dev = self.dev
        args = dev.args
        path, query = self.route_path, self.query
        cookies = SimpleCookie(self.headers.get('Cookie', ''))
        pref = cookies.get('sf_theme')
        selected = dev.selection(pref.value if pref and dev.valid_theme(pref.value) else None)
        if path in ('/', '/index.htm'):
            name = query.get('theme', [None])[0]
            if query.get('ui') == ['classic']:
                return self.reply(200, (ROOT / 'SD/index.htm').read_bytes(), {'Content-Type': 'text/html'})
            if name == 'recovery' or query.get('ui') == ['embedded']:
                return self.reply(302, headers={'Location': '/recovery?fallback=forced_recovery'})
            if name is not None:
                if name and not dev.valid_theme(name):
                    return self.reply(400)
                age = 31536000 if name else 0
                return self.reply(302, headers={'Location': '/', 'Set-Cookie':
                                  f'sf_theme={name}; Path=/; SameSite=Lax; Max-Age={age}'})
            location = '/themes/' + selected['served'] + '/'
            if selected['served'] == 'recovery':
                location = '/recovery'
            if selected['reason'] != 'ok':
                location += '?fallback=' + selected['reason']
            return self.reply(302, headers={'Location': location})
        lower = path.lower()
        if not dev.access.readable() and not dev.login(self) and not re.match(r'/(?:recovery|login|steadfast-api)', lower):
            return self.challenge()
        if lower in ('/recovery', '/recovery/', '/recovery/index.htm'):
            page, csp = recovery_page.page()
            return self.reply(200, page, {'Content-Type': 'text/html', 'Content-Security-Policy': csp,
                                          'X-Content-Type-Options': 'nosniff'})
        if lower == '/steadfast-api.v1.js':
            return self.reply(200, recovery_page.library(), {'Content-Type': 'application/javascript'})
        if lower == '/login':
            path = lower
        elif re.fullmatch(r'/(?:recovery|login|steadfast-api\.v1\.js)(?:\.gz|\.src)*(?:/.*)?', lower):
            if not re.fullmatch(r'/recovery/login(?:/|/index\.htm)?|/login/(?:index\.htm)?', lower):
                return self.reply(404)
            path = '/recovery/login'
        if path.startswith('/themes/') and self.command == 'GET' and 'download' not in query:
            # A compressed sibling wins, whatever its age.
            stored = path + 'index.htm' * path.endswith('/')
            packed = 'gzip' in self.headers.get('Accept-Encoding', '') and dev.files.get(stored + '.gz')
            if packed or stored != path and stored in dev.files:
                return self.reply(200, packed or dev.files[stored], {'Content-Type': mimetypes.guess_type(stored)[0] or 'text/plain',
                                  **({'Content-Encoding': 'gzip'} if packed else {}),
                                  **({'Content-Security-Policy': CSP} if stored.endswith('.htm') else {})})
        if path.startswith('/themes/') and self.command == 'GET' and path not in dev.files:
            name, _, rel = path[8:].partition('/')
            folder = dev.folder(name)
            if dev.no_sd:
                return self.reply(503, 'Unavailable during recovery', {'Retry-After': '60'})
            if folder:
                return self.static(folder, rel or 'index.htm')
            return self.reply(404) if rel not in ('', 'index.htm') else self.reply(404, GONE, {'Content-Type': 'text/html'})
        if args.fault == 'offline' or dev.radio.silent():
            self.close_connection = True
            return
        command = path == '/command'
        diagnostic = command and self.command == 'GET' and (
            query.keys() == {'sample'} or
            ('vtphase' in query and query.keys() <= {'vtphase', 'refchan', 'shift'}))
        writing = self.command not in ('GET', 'HEAD') or (command and not diagnostic)
        preflighted = path == '/edit' and self.command in ('PUT', 'DELETE')
        if writing and not preflighted and self.headers.get('X-IotaWatt-Request') != '1':
            return self.refuse(428)
        if args.device:
            return self.proxy(path, writing or command)
        admin = dev.admin(self)
        password_request = path == '/status' and query.keys() == {'passwords'}
        # Legacy firmware checks webLevel before looking up a missing SD file.
        legacy_admin = (args.scenario == 'legacy-fw' and
                        (path in ('/DSTtest', '/wifi/scan') or lower.startswith('/config') or
                         ('/' in lower[1:] and not lower.startswith(('/user/', '/themes/')) and
                          path not in ('/api/v1/info', '/feed/list.json', '/feed/data.json'))))
        if (writing or command or password_request or legacy_admin
                or path in ('/config.txt', '/recovery/login', '/login', '/list', '/vcal', '/wifi/scan')
                or path.startswith(('/backup/', '/iotawatt/', '/esp_spiffs/'))) and not admin:
            return self.challenge()
        if path in ('/recovery/login', '/login'):
            to = query.get('to', [''])[0]
            good = re.fullmatch(r'/(?![/\\])[!->@-\[\]-~]{0,127}', to)
            if path == '/recovery/login':  # a root path makes the login cover every route
                return self.reply(302, headers={'Location': '/login?to=' + quote(to if good else '')})
            return self.reply(302, headers={'Location': to if good else '/recovery'})
        if (dev.no_sd and path not in ('/status', '/api/v1/info') or
                dev.restricted and path.startswith('/feed/') or
                path == '/query' and (dev.config == b'' or
                                      dev.restricted and query.get('show') != ['series'])):
            return self.reply(503, 'Unavailable during recovery', {'Retry-After': '60'})
        if args.bucket and path in ('/query', '/status', '/list', '/api/v1/live') and dev.throttle():
            return self.reply(503, 'Busy, try again shortly', {'Retry-After': '1'})
        starved = args.fault == 'low-memory' and not dev.restarted
        if starved and path in ('/list', '/metrics', '/feed/list.json', '/feed/data.json'):
            return self.reply(503, 'Busy, try again shortly', {'Retry-After': '5'})
        if starved and path == '/status' and query.keys() == {'stats'}:
            return self.reply(200, LOW_MEMORY, {'Content-Type': 'application/json'})
        if not args.fast:
            delay = .09
            if delay >= self.remaining():
                raise TimeoutError
            time.sleep(delay)
        if diagnostic:
            return self.reply(200, 'OK')  # no hardware sample in the mock
        if writing:
            return self.write_mock(path)
        # b'' is the blank card's zero-byte document, not a missing route.
        if path == '/config.txt' and dev.config is not None:
            return self.reply(200, dev.config, {'X-configSHA256': digest(dev.config)})
        if path in dev.files:
            data = dev.files[path]
            if path + '.gz' in dev.files and not query:
                return self.reply(200, dev.files[path + '.gz'], {'ETag': stamp(dev.files[path + '.gz']), 'Content-Encoding': 'gzip'})
            return self.reply(200, tail(data, query['textpos'][0]) if 'textpos' in query else data, {'ETag': stamp(data)})
        if path == '/wifi/scan':
            return self.reply(*dev.radio.scan(), {'Content-Type': 'application/json'})
        if path == BURDEN and dev.config:  # moved to flash from the first configuration that had it
            burden = json.loads(dev.config).get('device', {}).get('burden')
            return self.reply(404) if burden is None else self.reply(200, burden)
        if path == '/vcal':
            if not {'channel', 'cal'} <= query.keys():
                return self.reply(400, 'Missing parameters')
            channel = int(query['channel'][0] or 0)
            if not 0 <= channel < 15:
                return self.reply(400, 'Invalid channel')
            return self.reply(200, {'vrms': dev.volts(channel, float(query['cal'][0]))}, {'Content-Type': 'application/json'})
        if path == '/list':
            prefix = query.get('dir', ['/'])[0].rstrip('/') + '/'
            entries = dev.listing(prefix)
            if prefix == '/' and args.fault == 'files':
                entries.insert(0, dict(type='dir', name='esp_spiffs'))
            if not entries and prefix != '/' and prefix[:-1] not in dev.dirs:
                return self.reply(500, 'BAD PATH')
            return self.reply(200, entries, {'Content-Type': 'application/json'})
        if path == '/tables.txt' and path not in dev.routes:
            return self.reply(200, (ROOT / 'SD/tables.txt').read_bytes())
        if path[1:] in CLASSIC:
            return self.reply(200, (ROOT / 'SD' / path[1:]).read_bytes(), {'Content-Type': mimetypes.guess_type(path)[0]})
        if path.startswith('/api/v1/') and args.scenario == 'legacy-fw':
            return self.reply(404)
        if path == '/api/v1/live' or (path == '/status' and 'inputs' in query):
            dev.polls += 1
            if (args.scenario == 'busy' or args.fault == 'busy') and dev.polls % 3 == 0:
                return self.reply(503, 'Busy, try again shortly', {'Retry-After': '2'})
        if path == '/status':
            merged: dict[str, Any] = {}
            if dev.no_sd:
                # handleStatus always adds RAM diagnostics and omits wifi.
                merged['stats'] = dev.routes['/status?stats'][0]['body']['stats']
            for flag in query:
                if flag == 'passwords':
                    if admin:
                        merged[flag] = dev.access.status()
                    continue  # mixed viewer polls omit admin settings
                if flag == 'uploaders':
                    merged[flag] = dev.uploaders()
                    continue
                if flag == 'integrations':  # without a card the meter leaves it out
                    if not dev.no_sd:
                        merged[flag] = dev.integrators.status(json.loads(dev.config or '{}'))
                    continue
                if flag == 'update':
                    merged.update(dev.firmware.status())
                    continue
                keypath = '/status?inputs&outputs' if flag in ('inputs', 'outputs') else '/status?' + flag
                if keypath not in dev.routes:
                    return self.reply(404)
                body = dev.routes[keypath][0]['body']
                if flag in ('inputs', 'outputs'):
                    merged[flag] = body[flag]
                    if flag == 'inputs' and dev.series:
                        rows = {row['channel']: row for row in body[flag]}
                        merged[flag] = [rows.get(x['channel'], dict(channel=x['channel'], Vrms=120, Hz=60) if x.get('type') == 'VT'
                                                 else dict(channel=x['channel'], Watts=0, Pf=0))
                                        for x in json.loads(dev.config).get('inputs') or [] if x]
                    if flag == 'outputs' and dev.series:
                        values = {o['name']: o['value'] for o in body[flag]}
                        merged[flag] = [dict(name=o['name'], units=o['units'], value=values.get(o['name'], 0))
                                        for o in json.loads(dev.config).get('outputs') or []]
                else:
                    merged.update(body)
            if 'wifi' in merged:
                merged['wifi'] = dev.radio.status(merged['wifi'])
            if 'datalogs' in merged and not dev.no_sd:
                merged['datalogs'] = merged['datalogs'][:2] + dev.integrators.logs(json.loads(dev.config or '{}'), merged['datalogs'][0]['lastkey'])
            if 'stats' in merged and not dev.no_sd and args.scenario != 'legacy-fw':
                merged['stats'] = {**HEALTH, 'tier': int(dev.restricted), 'safe_mode': dev.restricted, **merged['stats']}
                merged = {**dev.firmware.status(), **merged}
                merged['stats']['build'] = dev.firmware.build or merged['stats'].get('build', 'mock')
                if dev.restarted:
                    merged['stats']['runseconds'] = int(time.monotonic() - dev.started)
                if args.fault == 'corrupt-theme':
                    merged['stats']['history_damaged'] = 1797037275
            if args.fault == 'attention':
                dev.attention(merged)
            if 'outputs' in merged and dev.restricted:
                merged['outputs'] = [dict(o, value=None) for o in merged['outputs']]
            return self.reply(200, merged, {'Content-Type': 'application/json'})
        lookup = unquote(self.path)
        if lookup == '/query?show=series' and dev.series:
            return self.reply(200, {'series': dev.series}, {'Content-Type': 'application/json'})
        if path == '/query' and 'select' in query:
            lookup = next((k for k in dev.routes if k.startswith('/query?select=')
                           and parse_qs(urlsplit(k).query) == query), '')
        rows = dev.routes.get(lookup)
        if not rows and path == '/query' and 'select' in query and dev.history.names:
            now = dev.now()
            body = dev.history.answer(query, now, args.smoke)
            if not args.fast:  # 720 rows took 1.2 s on the bench harness
                time.sleep(min(.0016 * len(body['data'] if isinstance(body, dict) else body), self.remaining()))
            return self.reply(200, body, {'Content-Type': 'application/json', 'X-Fixture': 'synthetic'})
        if not rows:
            return self.reply(404)
        row = rows[0]
        body: Any = row['body']
        if path == '/api/v1/info':
            # The preview also models future live data. Keep one mounted
            # scenario on the current firmware's legacy polling path.
            caps = body['caps']
            if not dev.no_sd and args.scenario != 'single':
                caps = [*caps, 'live', 'meta', 'phases']
                if args.scenario == 'peers':
                    caps.extend(('peers', 'summary'))
            info = dict(body, level='admin' if admin else 'user', theme=selected,
                        tier=int(dev.restricted), caps=caps, build=dev.firmware.build or body.get('build', 'mock'))
            return self.reply(row['status'], info, row['headers'])
        if path == '/api/v1/live':
            frames = dev.routes[path]
            if len(frames) > 3:
                body = dict(body, **frames[int((time.monotonic() - dev.started) / 5) % len(frames)]['body'])
            body = dict(body, t=dev.now(), cfg=digest(dev.config or b'')[:8])
            if dev.restricted:
                body.update(out=[None] * len(body['out']), h=dict(body['h'], tier=1))
            if 'meta' in body and dev.config:
                body['meta'] = metadata(body['meta'], json.loads(dev.config))
        self.reply(row['status'], body, row['headers'])

    def do_GET(self):
        self.dev = self.server.device
        host = self.headers.get('Host', '')
        if host.split(':')[0] not in ('localhost', '127.0.0.1') or self.headers.get(
                'Origin', 'http://' + host) != 'http://' + host or self.headers.get('Sec-Fetch-Site') == 'cross-site':
            return self.reply(403)
        try:
            url = urlsplit(self.path)
            if url.scheme or url.netloc or '%2f' in url.path.lower() or not url.path.startswith('/'):
                return self.reply(400)
            self.route_path = unquote(url.path)
            self.query = parse_qs(url.query, keep_blank_values=True)
            size = int(self.headers.get('Content-Length', '0'))
            if url.path == '/update/upload' and size > MAX:
                self.close_connection = True  # the connection drops while the image is on its way
                return
            if not 0 <= size <= MAX or 'Transfer-Encoding' in self.headers:
                return self.reply(413)
            self.body = self.rfile.read(size)
            if len(self.body) != size:
                return self.reply(400)
            # Measure data traffic before the serialization lock. Parallel
            # static asset downloads are expected. Hold the slot through reply.
            observe = self.dev.args.smoke and not url.path.startswith('/themes/') and url.path[1:] not in CLASSIC
            # The client can have the whole reply before the last handler lets
            # go. Allow for that, but less than the 25 ms a real overlap takes.
            if observe and not self.dev.in_flight.acquire(timeout=.02):
                print('overlapping requests', flush=True)
                return self.reply(429)
            try:
                self.dispatch(observe)
            finally:
                if observe:
                    self.dev.in_flight.release()
        except (ValueError, TypeError, AttributeError, KeyError, RecursionError):
            self.reply(400)
        except OSError:
            self.close_connection = True

    def dispatch(self, observe):
        if observe:
            time.sleep(.025)  # expose overlapping fetches even on loopback
        if not self.dev.lock.acquire(timeout=self.remaining()):
            raise TimeoutError
        try:
            self.remaining()
            self.route()
        finally:
            self.dev.lock.release()

    do_POST = do_PUT = do_DELETE = do_HEAD = do_GET


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('theme', type=Path)
    parser.add_argument('--scenario', choices=sorted(p.name for p in SCENARIOS.iterdir()), default='mains-72')
    parser.add_argument('--port', type=int, default=8080)
    parser.add_argument('--fault', choices=['busy', 'restricted', 'offline', 'corrupt-theme', 'broken-sdwebui', 'low-memory', 'attention', 'integrators', 'files', *UPLOADS])
    parser.add_argument('--record', type=Path)
    parser.add_argument('--smoke', action='store_true', help='reject concurrent data requests')
    parser.add_argument('--sentinels', action='store_true', help='seed mock config for C7')
    parser.add_argument('--bucket', action='store_true')
    parser.add_argument('--fast', action='store_true', help='skip simulated latency')
    parser.add_argument('--digest', metavar='USER:PASS', help='local test pair only')
    parser.add_argument('--device', help='HTTP origin on a private network')
    parser.add_argument('--allow-writes', action='store_true')
    args = parser.parse_args()
    if args.device and (args.smoke or args.sentinels):
        parser.error('smoke options require fixtures')
    if args.digest and (':' not in args.digest or args.device):
        parser.error('use a test login and password with fixtures only')
    if args.device:
        url = urlsplit(args.device)
        networks = ('10.0.0.0/8', '192.168.0.0/16', '172.16.0.0/12', '127.0.0.0/8')
        if not re.fullmatch(r'http://[0-9.]+(:[0-9]+)?/?', args.device) or not any(
                ipaddress.IPv4Address(url.hostname) in ipaddress.ip_network(n) for n in networks):
            parser.error('expected private HTTP IPv4 origin')
    if args.allow_writes:
        if not args.device:
            parser.error('--allow-writes requires --device')
        print('\033[31mWARNING: this preview can now change the real device.\033[0m', file=sys.stderr)
    device = Device(args)
    if not device.folder(device.theme):
        parser.error('expected a theme folder with manifest and entry')
    with Preview(('127.0.0.1', args.port), Handler) as server:
        server.device = device
        print(f'http://127.0.0.1:{server.server_port}/', flush=True)
        server.serve_forever()


if __name__ == '__main__':
    main()
