// What a real browser tells the meter about the page a request comes from.
// The meter is this computer's LAN address: browsers send Sec-Fetch-Site only
// to HTTPS and localhost, so a test on localhost proves nothing (#140).
// The firmware suite puts the result through the real parser and router.
//   node cross_site.mjs          compare with the stored file
//   node cross_site.mjs --write  store it
import {chromium} from 'playwright';
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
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
const requests = new Map(), commands = [];
const wanted = ['host', 'user-agent', 'origin', 'referer', 'sec-fetch-site', 'x-iotawatt-request'];
let html = '';
const page = (request, response) => {
  response.setHeader('Content-Type', 'text/html');
  response.end(html);
};
const meter = http.createServer((request, response) => {
  if (request.url.startsWith('/command')) return command(request, response);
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
  // [name, page address, page, what the meter does if this would change something]
  ['form', evil, form(), 'Refused'],
  ['form without a referrer', evil, quiet + form(), 'Refused'],
  ['form in a sandbox', evil, `<iframe sandbox="allow-scripts allow-forms" srcdoc='${form()}'></iframe>`, 'Refused'],
  ['form on an HTTPS page', `https://evil.example:${ports.secure}`, form(), 'Refused'],
  ['form on another port of the meter', `http://${lan}:${ports.other}`, form(), 'Refused'],
  ['form on a name that starts like the meter', `http://${lan}.evil.example:${ports.other}`, form(), 'Refused'],
  ['file upload', evil, `<script>const f = new FormData; f.append("f", new Blob(["x"]), "/a"); fetch("METER", {method: "POST", mode: "no-cors", body: f}).catch(() => 0)</script>`, 'Refused'],
  ['text post without a referrer', evil, call('{method: "POST", mode: "no-cors", body: "x", referrerPolicy: "no-referrer"}'), 'Refused'],
  ['image', evil, '<img src="METER">', 'Refused'],
  ['image with a long referrer', evil + '/' + 'r'.repeat(3000), full + '<img src="METER">', 'Refused'],
  ['link', evil, '<a href="METER">x</a><script>document.links[0].click()</script>', 'Refused'],
  ['fetch', evil, call('{mode: "no-cors"}'), 'Refused'],
  ['own form', own, form(), 'Accepted'],
  ['own link', own, '<a href="METER">x</a><script>document.links[0].click()</script>', 'Asked'],
  ['own page', own, call('{method: "POST", body: "x", headers: {"X-IotaWatt-Request": "1"}}'), 'Accepted'],
  ['typed address', null, '', 'Asked'],
  // Nothing but the browser's name tells these from curl.
  ['image without a referrer', evil, quiet + '<img src="METER">', 'Asked'],
  ['fetch without a referrer', evil, call('{mode: "no-cors", referrerPolicy: "no-referrer"}'), 'Asked'],
  ['link without a referrer', evil, quiet + '<a href="METER">x</a><script>document.links[0].click()</script>', 'Asked'],
  ['link on an HTTPS page', `https://evil.example:${ports.secure}`, '<a href="METER">x</a><script>document.links[0].click()</script>', 'Asked'],
];

// ---- The page a browser gets for a change it asks for with a plain GET ----

const source = readFileSync(resolve(import.meta.dirname, '../../Firmware/IotaWatt/webServer.cpp'), 'utf8');
const confirmPage = /confirmPage\[\] PROGMEM = R"page\((.*?)\)page"/s.exec(source)[1];
const md5 = text => createHash('md5').update(text).digest('hex');
let locked = false, result = [200, 'ok'];
// As the firmware does: the login, then the header, then the command.
function command(request, response) {
  const given = String(request.headers.authorization);
  const login = Object.fromEntries([...given.matchAll(/(\w+)="?([^",]+)"?/g)].map(m => [m[1], m[2]]));
  const answer = md5([md5('admin:meter:fixture'), 'n1', login.nc, login.cnonce, 'auth', md5('GET:' + request.url)].join(':'));
  if (locked && login.response !== answer) {
    response.writeHead(401, {'WWW-Authenticate': 'Digest realm="meter", qop="auth", nonce="n1"'});
    return response.end();
  }
  if (request.headers['x-iotawatt-request'] !== '1') {
    response.writeHead(428, {'Content-Type': 'text/html', 'X-Frame-Options': 'DENY', Connection: 'close'});
    return response.end(confirmPage);
  }
  commands.push(request.url);
  if (!result) return request.socket.destroy();
  response.writeHead(result[0], {'Content-Type': 'text/plain'});
  response.end(result[1]);
}
async function confirmation() {
  const open = async (address, options = {}) => {
    const context = await browser.newContext({ignoreHTTPSErrors: true, colorScheme: 'dark', ...options}), tab = await context.newPage();
    tab.on('pageerror', error => { throw error; });
    commands.length = 0;
    const reply = address && await tab.goto(address);
    return {context, tab, reply, send: tab.getByRole('button', {name: 'Send'}), says: text => tab.getByRole('status').filter({hasText: text}).waitFor({timeout: 5000})};
  };
  // Chromium sends a GET again by itself if a used connection dies without an
  // answer. The page came with Connection: close, so the command has a new one.
  // Once, exactly as asked, with and without a login. The address is never markup.
  const odd = '/command?resetintegration=%3Cimg%20src=x%20onerror=alert(1)%3E&a=1&a=%26+2';
  for (const login of ['none', 'asked for', 'in the address']) for (const path of ['/command?deletelog=both', odd]) {
    locked = login !== 'none';
    const address = login === 'in the address' ? own.replace('//', '//admin:fixture' + '@') : own;
    const {context, tab, reply, send, says} = await open(address + path, login === 'asked for' ? {httpCredentials: Object.fromEntries([['username', 'admin'], ['password', 'fixture']])} : {});
    assert.equal(reply.status(), 428);
    await says('Nothing done yet');
    assert.ok(await send.isDisabled(), 'a double click on another page could go through');
    assert.ok((await tab.innerText('body')).includes(path.slice(8)));
    assert.equal(await tab.locator('img').count(), 0);
    assert.deepEqual(commands, []);
    // Coming back to this window starts the wait again.
    await tab.waitForTimeout(500);
    await tab.evaluate(() => dispatchEvent(new Event('focus')));
    await tab.waitForTimeout(400);
    assert.ok(await send.isDisabled());
    await send.click();
    await says('Done: ok');
    assert.ok(await send.isDisabled());
    assert.deepEqual(commands, [path]);
    await context.close();
  }
  locked = false;
  for (const [reply, text, again] of [[[409, 'No log ahead\r\n'], /^Failed: No log ahead\s*$/, true], [[200, ''], /^Done$/, false], [null, /^No answer/, false]]) {
    const {context, send, says} = await open(own + '/command?rotatelogs=yes');
    result = reply;
    await send.click();
    await says(text);
    assert.equal(await send.isEnabled(), again);
    assert.equal(commands.length, 1);
    await context.close();
  }
  result = [200, 'ok'];
  // Padding can't hide the action: all of it stands above the button, in view of a narrow window.
  for (const path of [`/command?check=${'x'.repeat(4000)}&deletelog=both`, `/command?${'%20'.repeat(1300)}=1&restart=yes`]) {
    const {context, tab, send} = await open(own + path, {viewport: {width: 320, height: 640}});
    const [shown, wide, end] = await tab.evaluate(() => {
      const range = document.createRange(), q = document.getElementById('q');
      range.selectNodeContents(q);
      const boxes = [...range.getClientRects()];
      return [q.textContent, document.documentElement.scrollWidth <= innerWidth && boxes.every(b => b.left >= 0 && b.right <= innerWidth), boxes.at(-1).bottom];
    });
    assert.equal(shown, path.slice(8));
    assert.ok(wide, 'runs off the side');
    assert.ok((await send.boundingBox()).y >= end, 'covers the button');
    await context.close();
  }
  // A link on an HTTPS page leads here. A frame stays empty. Without JavaScript it says what to do.
  html = `<!doctype html><a href="${own}/command?restart=yes">x</a><iframe src="${own}/command?restart=yes"></iframe>`;
  for (const from of [evil, `https://evil.example:${ports.secure}`]) {
    const {context, tab, says} = await open(from);
    await tab.waitForTimeout(500);
    assert.equal(await tab.frameLocator('iframe').getByRole('button').count(), 0);
    await tab.getByRole('link').click();
    await says('Nothing done yet');
    assert.deepEqual(commands, []);
    await context.close();
  }
  const {context, send, says} = await open(own + '/command?restart=yes', {javaScriptEnabled: false});
  await says("No JavaScript: use the meter's pages");
  assert.equal(await send.count(), 0);
  await context.close();
  if (process.env.THEME_SCREENSHOTS) for (const [width, height] of [[390, 844], [1440, 900], [3840, 2160]]) {
    const {context, tab} = await open(own + '/command?deletelog=both', {viewport: {width, height}});
    await tab.waitForTimeout(800);
    assert.ok(await tab.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
    await tab.screenshot({path: join(process.env.THEME_SCREENSHOTS, `confirm-${width}.png`)});
    await context.close();
  }
  console.log('confirm page: one click, one request, with and without a login, no frame, no script');
}

const browser = await chromium.launch({executablePath: process.env.CHROMIUM_PATH,
  args: ['--host-resolver-rules=MAP *.example 127.0.0.1']});
let out = `// Written by tools/theme-dev/cross_site.mjs with Chromium. The meter is 192.0.2.7.\n`;
try {
  for (const [id, [name, from, body, verdict]] of cases.entries()) {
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
    assert.match(head, /User-Agent: Mozilla\/5\.0 /);
    head = head.replace(/(User-Agent: Mozilla\/5\.0) .*?(\\r)/, '$1$2');
    assert.doesNotMatch(head, /sec-fetch-site/i, 'this address counts as localhost');
    out += `{"${name}", "${request.method}", "${head}", ${verdict}},\n`;
  }
  await confirmation();
} finally {
  await browser.close();
  for (const server of [meter, other, secure]) { server.close(); server.closeAllConnections(); }
  rmSync(folder, {recursive: true});
}
if (process.argv[2] === '--write') writeFileSync(file, out);
else assert.equal(out, readFileSync(file, 'utf8'));
console.log(`cross-site: ${cases.length} requests from Chromium to a LAN address, as the firmware tests expect`);
