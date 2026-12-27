"""Exercise the publishing gates through their CLI, including exit and diagnostic."""
import gzip
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zlib

TOOLS = Path(__file__).resolve().parent


class GateTests(unittest.TestCase):
    def invoke(self, script, path, expected=None):
        result = subprocess.run([sys.executable, '-B', TOOLS / script, path],
                                capture_output=True, text=True, timeout=10)
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, int(expected is not None))
        if expected:
            self.assertIn(expected, output)
            self.assertNotIn('sha256:', output)
            self.assertNotIn('private-sample', output)

    def test_private_data(self):
        # Assemble synthetic identifiers here, not in publishable fixtures.
        def field(name, value):
            return json.dumps({name: value})

        marker = 'private-sample'
        text = b'tEXtSSID\0' + marker.encode()
        png = (b'\x89PNG\r\n\x1a\n' + (len(text) - 4).to_bytes(4, 'big') + text
               + zlib.crc32(text).to_bytes(4, 'big'))
        mac = 'a4cf' + '12345678'
        samples = [
            ('mac', ':'.join(mac[i:i+2] for i in range(0, 12, 2))),
            ('mac', mac + '_Main'), ('public-ip', '8.8.' + '8.8'),
            ('public-ip', '[' + ':'.join(('2601', 'abcd', '', '1')) + ']'), ('network', png),
            ('credential', gzip.compress(field('apikey', marker).encode())),
            ('system', field('systemid', 12345)), ('network', field('ssid', marker)),
            ('location', field('zip', '12345')), ('location', field('lat', 1)), ('location', field('long', 2)),
        ]
        for name in ('authtoken', 'userid', 'passwd', 'accessKey', 'api-key', 'db_pass',
                     'dbPasswd', 'dbPassword', 'dbSecret', 'dbAuth', 'sessionToken'):
            samples.append(('credential', f'const cfg = {{{name}: "{marker}"}}'))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'sample.txt'
            for index, (kind, data) in enumerate(samples):
                with self.subTest(sample=index):
                    path.write_bytes(data if isinstance(data, bytes) else data.encode())
                    self.invoke('scan_private.py', path, ': ' + kind)
            path = path.with_suffix('.json')
            # Escaped suffix requires decoding the nested config, not a raw text match.
            body = field('influxdb2', dict([('authtoken', marker)])).replace('token', r'tok\u0065n')
            path.write_text(field('body', body))
            self.invoke('scan_private.py', path, ': credential')
            allowed = dict([('authtoken', '<redacted>'), ('accessKey', '')])
            path.write_text(json.dumps(dict(allowed, id='02005eabcdef_Main', addr='2001:db8::1')))
            self.invoke('scan_private.py', path)

    def test_scanner_boundaries(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'probe.css'
            path.write_text('a::before, *::before, :not(.x)::backdrop, b::after { color: red }')
            self.invoke('scan_private.py', path)
            path.write_text('a::before { background: url(http://[' + ':'.join(('2601', 'abcd', '', '1')) + ']/) }')
            self.invoke('scan_private.py', path, ': public-ip')
            path = path.with_suffix('.js')
            # Names a minifier made up, then the same names on real values.
            path.write_text('let sn=0,' 'lat=r("p"),lon=e;zip=>t;sn=setTimeout(()=>{},9);sn=Date.now()+1')
            self.invoke('scan_private.py', path)
            for text, kind in [('sn' + '=AB123456', 'device-number'), ('lat' + '=51.5', 'location'), ('lon' + "='7.1'", 'location')]:
                path.write_text(text)
                self.invoke('scan_private.py', path, ': ' + kind)
            for ext in ('js', 'json'):
                path = path.with_suffix('.' + ext)
                for name, value, expected in [('cacheKey', 'ui', None),
                                              *[('cacheKey', prefix + 'sample', ': credential')
                                                for prefix in ('ghp_', 'glpat-', 'xoxb-', 'AKIA')],
                                              ('cacheKey', bytes(range(20)).hex(), ': credential'),
                                              ('hasPassword', True, None),
                                              ('hasPassword', 'private-sample', ': credential'),
                                              ('apiKey', 'private-sample', ': credential')]:
                    with self.subTest(ext=ext, name=name, expected=expected):
                        text = json.dumps({name: value})
                        if ext == 'js':
                            text = 'const cfg = ' + text.replace(json.dumps(name), name)
                        path.write_text(text)
                        self.invoke('scan_private.py', path, expected)

    def test_url_contexts(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / '_template'
            shutil.copytree(TOOLS.parents[1] / 'themes/_template', folder)
            (folder / 'notice.js').write_text('// https://example.org/licence\nconst ok = true;\n'
                                            '// https://example.org/notice\n/* https://example.org/end */')
            (folder / 'notice.css').write_text('/* https://example.org/licence */')
            (folder / 'notice.htm').write_text('<!-- <img src=https:example.org> -->')
            self.invoke('check.py', folder)
            shown = ('const a = {url: "http://emoncms.org", apikey}, b = {placeholder: "http://192.168.1.20:8086"}, c = `${location.origin}/metrics`;')
            for name in ('setup-uploads.js', 'setup-uploads-model.js', 'setup-kgyvjb2m.js'):
                (folder / name).write_text(shown)
                self.invoke('check.py', folder)
                (folder / name).unlink()
            for ext, sample in [('js', shown), ('js', 'const m = `${location.origin}/metrics`; fetch(m);'), ('js', 'const msg = `multi\n// ${fetch("http://example.org")}\n`;'),
                                ('js', 'fetch("http://emoncms.org")'), ('js', 'fetch("/metrics")'), ('js', 'fetch(`${location.origin}/metrics`)'), ('js', 'fetch(({url: "http://emoncms.org"}).url)'), ('js', 'fetch(`${location.origin}/metrics/x`)'),
                                ('js', 'const x = {url: "http://emoncms.org.example"}'),
                                ('js', 'import "https:example.org"'),
                                ('js', 'new Image().src="https:example.org"'),
                                ('htm', '/* <img src="https://example.org"> */'),
                                ('htm', '<img src=https:example.org>'),
                                ('css', 'a {background: url(https:example.org)}')]:
                with self.subTest(ext=ext, sample=sample):
                    path = folder / ('probe.' + ext)
                    path.write_text(sample)
                    self.invoke('check.py', folder, 'C4:')
                    path.unlink()

    def test_local_assets(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / '_template'
            shutil.copytree(TOOLS.parents[1] / 'themes/_template', folder)
            self.invoke('check.py', folder)
            for sample in ('Function("code")()', 'setTimeout("code", 1)', "setInterval('code', 1)",
                           r'const r=/\/*/; fetch("http://example.org"); const s=/x*/;'):
                with self.subTest(sample=sample):
                    (folder / 'probe.js').write_text(sample)
                    self.invoke('check.py', folder, 'C4:')
            (folder / 'probe.js').unlink()
            (folder / 'probe.htm').write_text('<meta http-equiv=refresh content="0;url=https:example.org">')
            self.invoke('check.py', folder, 'C4:')


if __name__ == '__main__':
    unittest.main()
