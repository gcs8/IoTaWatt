// What a real browser tells the meter about the page a request comes from.
// The meter is this computer's LAN address: browsers send Sec-Fetch-Site only
// to HTTPS and localhost, so a test on localhost proves nothing (#140).
// The firmware suite puts the result through the real parser and router.
//   node cross_site.mjs          compare with the stored file
//   node cross_site.mjs --write  store it
import {chromium} from 'playwright';
import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {once} from 'node:events';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import http from 'node:http';
import https from 'node:https';
import {networkInterfaces, tmpdir} from 'node:os';
import {join, resolve} from 'node:path';

const file = resolve(import.meta.dirname, '../../Firmware/test/test_ha_contract/crossSite.inc');
const lan = Object.values(networkInterfaces()).flat().find(a => a.family === 'IPv4' && !a.internal)?.address;
assert.ok(lan, 'needs a network address other than localhost');

const listen = async (server, host) => {
  server.listen(0, host);
  await once(server, 'listening');
  return server.address().port;
};
const requests = new Map();
const wanted = ['host', 'origin', 'referer', 'sec-fetch-site', 'x-iotawatt-request'];
let html = '';
const page = (request, response) => {
  response.setHeader('Content-Type', 'text/html');
  response.end(html);
};
const meter = http.createServer((request, response) => {
  const id = new URL(request.url, 'http://m').searchParams.get('id');
  if (!id) return page(request, response);
  request.resume();
  requests.get(id)?.(request);
  response.end('ok');
});
const folder = mkdtempSync(join(tmpdir(), 'cross-site-'));
execFileSync('openssl', ['req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1', '-subj', '/CN=evil.example',
  '-keyout', join(folder, 'key'), '-out', join(folder, 'cert')], {stdio: 'ignore'});
const other = http.createServer(page), secure = https.createServer(
  Object.fromEntries(['key', 'cert'].map(part => [part, readFileSync(join(folder, part))])), page);
const ports = {meter: await listen(meter, lan), other: await listen(other, '0.0.0.0'), secure: await listen(secure, '127.0.0.1')};
const own = `http://${lan}:${ports.meter}`;

// Pages, and what they do. METER is the address of the meter with this request's id.
const form = (extra = '') => `<form method=post action="METER" ${extra}></form><script>document.forms[0].submit()</script>`;
const call = init => `<script>fetch("METER", ${init}).catch(() => 0)</script>`;
const quiet = '<meta name=referrer content=no-referrer>', full = '<meta name=referrer content=unsafe-url>';
const evil = `http://evil.example:${ports.other}`;
const cases = [
  // [name, page address, page, refused]
  ['form', evil, form(), true],
  ['form without a referrer', evil, quiet + form(), true],
  ['form in a sandbox', evil, `<iframe sandbox="allow-scripts allow-forms" srcdoc='${form()}'></iframe>`, true],
  ['form on an HTTPS page', `https://evil.example:${ports.secure}`, form(), true],
  ['form on another port of the meter', `http://${lan}:${ports.other}`, form(), true],
  ['form on a name that starts like the meter', `http://${lan}.evil.example:${ports.other}`, form(), true],
  ['file upload', evil, `<script>const f = new FormData; f.append("f", new Blob(["x"]), "/a"); fetch("METER", {method: "POST", mode: "no-cors", body: f}).catch(() => 0)</script>`, true],
  ['text post without a referrer', evil, call('{method: "POST", mode: "no-cors", body: "x", referrerPolicy: "no-referrer"}'), true],
  ['image', evil, '<img src="METER">', true],
  ['image with a long referrer', evil + '/' + 'r'.repeat(3000), full + '<img src="METER">', true],
  ['link', evil, '<a href="METER">x</a><script>document.links[0].click()</script>', true],
  ['fetch', evil, call('{mode: "no-cors"}'), true],
  ['own form', own, form(), false],
  ['own link', own, '<a href="METER">x</a><script>document.links[0].click()</script>', false],
  ['own page', own, call('{method: "POST", body: "x", headers: {"X-IotaWatt-Request": "1"}}'), false],
  ['typed address', null, '', false],
  // Nothing tells these from a typed address (Docs/passConfig.rst).
  ['link without a referrer', evil, quiet + '<a href="METER">x</a><script>document.links[0].click()</script>', false],
  ['link on an HTTPS page', `https://evil.example:${ports.secure}`, '<a href="METER">x</a><script>document.links[0].click()</script>', false],
];

const browser = await chromium.launch({executablePath: process.env.CHROMIUM_PATH,
  args: ['--host-resolver-rules=MAP *.example 127.0.0.1']});
let out = `// Written by tools/theme-dev/cross_site.mjs with Chromium. The meter is 192.0.2.7.\n`;
try {
  for (const [id, [name, from, body, refused]] of cases.entries()) {
    const target = `${own}/x?id=${id}`;
    html = '<!doctype html>' + body.replaceAll('METER', target);
    const seen = new Promise((done, failed) => {
      requests.set(String(id), done);
      setTimeout(() => failed(Error('no request: ' + name)), 15000).unref();
    });
    const context = await browser.newContext({ignoreHTTPSErrors: true});
    const tab = await context.newPage();
    await Promise.all([seen, tab.goto(from ?? target).catch(() => 0)]);
    const request = await seen;
    await context.close();
    let head = '';
    for (let i = 0; i < request.rawHeaders.length; i += 2) {
      if (wanted.includes(request.rawHeaders[i].toLowerCase())) head += `${request.rawHeaders[i]}: ${request.rawHeaders[i + 1]}\\r\\n`;
    }
    // The ports and this computer's address change with every run.
    head = head.replaceAll(':' + ports.meter, '').replaceAll(':' + ports.other, from?.includes(lan + ':') ? ':8080' : '')
      .replaceAll(':' + ports.secure, '').replaceAll(lan, '192.0.2.7').replace(/r{3000}/, '" LONG "');
    assert.doesNotMatch(head, /sec-fetch-site/i, 'this address counts as localhost');
    out += `{"${name}", "${request.method}", "${head}", ${refused}},\n`;
  }
} finally {
  await browser.close();
  for (const server of [meter, other, secure]) { server.close(); server.closeAllConnections(); }
  rmSync(folder, {recursive: true});
}
if (process.argv[2] === '--write') writeFileSync(file, out);
else assert.equal(out, readFileSync(file, 'utf8'));
console.log(`cross-site: ${cases.length} requests from Chromium to a LAN address, as the firmware tests expect`);
