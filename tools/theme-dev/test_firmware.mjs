// Firmware and files without a browser: which image and which public key pass,
// what an answer of the meter proves, whose a file is, and editing text.
import assert from 'node:assert/strict';
import {createHash, generateKeyPairSync, randomBytes} from 'node:crypto';
import {readFileSync} from 'node:fs';
import test from 'node:test';
import {make} from './firmware-image.mjs';

const kit = new URL('../../themes/_kit/', import.meta.url).href;
const {sha256} = await import(kit + 'sha256.js');
const {image, unwanted, key, policy, accepts, applied, refusal, verdict} = await import(kit + 'tools-firmware-model.js');
const files = await import(kit + 'tools-files-model.js');

test('SHA-256 of every length around a block', () => {
  for (const n of [0, 1, 55, 56, 63, 64, 65, 119, 120, 4096, 70001]) { const data = randomBytes(n); assert.equal(sha256(data), createHash('sha256').update(data).digest('hex'), String(n)); }
});

test('an image is read as the meter reads it', () => {
  const good = image(make({signer: 'R'}));
  assert.deepEqual([good.build, good.signed, good.date.getTime()], ['abc123de', true, 1700000001000]);
  assert.equal(image(make()).signed, false);
  const foreign = image(make({stamp: false}));
  assert.deepEqual([foreign.build, foreign.foreign], [createHash('sha256').update(make({stamp: false})).digest('hex').slice(0, 8), true]);
  const change = (at, value, from = make({signer: 'R'})) => { const data = Buffer.from(from); data[at] = value; return image(data).problem; };
  for (const [at, value] of [[0, 0], [4096, 0], [5000, 1], [2, 0], [0x1010, 9], [0x1014, 9]]) assert.ok(change(at, value), `byte ${at}`);
  const whole = make({signer: 'R'});
  for (const n of [1, 4, 260, 5000]) assert.equal(Boolean(image(whole.subarray(0, whole.length - n)).problem), n !== 260, `cut by ${n}`);
  assert.ok(image(Buffer.alloc(100)).problem);
  for (const build of ['bad build', 'a_b', '']) assert.ok(image(make({build})).problem, build);
  assert.ok(image(Buffer.from('PK\x03\x04'.padEnd(9000))).problem);
  assert.match(image(make({cut: true})).problem, /build number/);
});

test('what the rule would refuse is said before it is sent', () => {
  const signed = {signed: true}, plain = {signed: false}, foreign = {signed: false, foreign: true};
  assert.equal(unwanted(signed, {mode: 'signed'}), undefined);
  for (const mode of ['signed', 'pinned', undefined]) assert.match(unwanted(plain, {mode}), /not signed/);
  assert.match(unwanted(foreign, {mode: 'signed'}), /no build number/);
  for (const file of [signed, plain, foreign]) assert.equal(unwanted(file, {mode: 'unsigned'}), undefined);
});

test('no private key passes, however it is dressed up', () => {
  const pair = (type, options) => generateKeyPairSync(type, options), pub = k => k.export({type: 'spki', format: 'pem'});
  const rsa = pair('rsa', {modulusLength: 2048}), pem = pub(rsa.publicKey), der = rsa.publicKey.export({type: 'spki', format: 'der'});
  const good = key(`\n${pem}\n`);
  assert.deepEqual([good.pem, good.print], [pem.trim(), createHash('sha256').update(der).digest('hex')]);
  assert.equal(key(pem.replaceAll('\n', '\r\n')).print, good.print);
  // Chance can put any word into the encoded part of a good key.
  const rows = pem.split('\n');
  for (const word of ['PGPxPRIVATEx', 'OPENSSHxENCRYPTEDxxx']) assert.ok(key([rows[0], rows[1], word + rows[2].slice(word.length), ...rows.slice(3)].join('\n')).pem, word);
  const secrets = [rsa.privateKey.export({type: 'pkcs8', format: 'pem'}), rsa.privateKey.export({type: 'pkcs1', format: 'pem'}),
    rsa.privateKey.export({type: 'pkcs8', format: 'pem', cipher: 'aes-256-cbc', passphrase: 'x'}), pem + rsa.privateKey.export({type: 'pkcs8', format: 'pem'})];
  for (const text of secrets) assert.match(key(text).problem, /private key.*not sent/);
  // The words of a public key around a private one.
  for (const type of ['pkcs8', 'pkcs1']) {
    const body = pair('rsa', {modulusLength: 2048}).privateKey.export({type, format: 'der'}).toString('base64');
    assert.match(key(pem.split('\n')[0] + '\n' + body + '\n' + pem.trim().split('\n').at(-1)).problem, /private key.*not sent/);
  }
  assert.match(key(pub(pair('ec', {namedCurve: 'P-256'}).publicKey)).problem, /only RSA/);
  assert.match(key(pub(pair('rsa', {modulusLength: 1024}).publicKey)).problem, /2048/);
  assert.match(key(pub(pair('rsa', {modulusLength: 2048, publicExponent: 3}).publicKey)).problem, /exponent/);
  assert.ok(key(pub(pair('rsa', {modulusLength: 4096}).publicKey)).pem, 'the largest one the meter takes');
  assert.match(key(pem.replace(/\n(?!$)/g, '\n'.repeat(200))).problem, /1,023/);
  for (const text of ['', 'ssh-rsa AAAA', pem.slice(0, 200), '# note\n' + pem]) assert.match(key(text).problem, /public RSA/);
  // The project's own key and the fingerprint in the documentation.
  const root = new URL('../../', import.meta.url), print = key(readFileSync(new URL('Firmware/keys/release-public.pem', root), 'utf8')).print;
  assert.ok(readFileSync(new URL('Docs/firmwareUpdate.rst', root), 'utf8').includes(print));
});

test('the rule in force, in words, and whether it is the one that was asked for', () => {
  const once = policy({update_mode: 'unsigned', update_window: true, update_persistent_unsigned: false}), lasting = policy({update_mode: 'unsigned', update_persistent_unsigned: true});
  assert.match(accepts(once)[0], /15 minutes/);
  assert.match(accepts(lasting)[0], /also after a restart/);
  assert.equal(accepts({...policy({update_mode: 'signed'}), release: false})[1], 'warn');
  assert.equal(accepts(policy({}))[1], 'warn');
  // Without a card the meter also says locked. That is no reason to delete anything.
  assert.match(accepts(policy({update_mode: 'locked', stats: {sd_ok: false}}))[0], /card is missing/);
  assert.match(accepts(policy({update_mode: 'locked', stats: {sd_ok: true}}))[0], /damaged/);
  assert.deepEqual([applied(once, 'once'), applied(once, 'lasting'), applied(lasting, 'lasting'), applied(lasting, 'once')], [true, false, true, false]);
  const pinned = policy({update_mode: 'pinned', update_pin: 'aa', update_also_release: true});
  assert.deepEqual([applied(pinned, 'pinned', 'aa', true), applied(pinned, 'pinned', 'aa', false), applied(pinned, 'pinned', 'bb', true)], [true, false, false]);
});

test('only what the meter runs after a restart proves an install', () => {
  const at = (seen, more) => verdict({before: 'old', was: 9000, mark: 'a', wanted: 'new', installed: true, ...more}, seen);
  assert.equal(at({build: 'old', up: 9004, mark: 'a'}), 'waiting');
  // A meter that had just started, hours later or after this computer slept.
  assert.equal(at({build: 'old', up: 15, mark: 'a'}, {was: 15}), 'waiting', 'the clock of this computer is no proof');
  assert.equal(at({build: 'old', up: 9999, mark: 'b'}, {was: 15}), 'kept', 'it restarted long ago');
  assert.equal(at({build: 'old', up: 9999}, {was: 15}), 'blind', 'nothing tells the two apart');
  // Firmware that doesn't name its build, and a meter that is short of memory.
  assert.deepEqual([at({up: 9999}), at({mark: 'b'}), at({mark: 'a'}), at({})], ['unnamed', 'unnamed', 'short', 'short']);
  assert.equal(at({build: 'new', up: 5000}), 'proved', 'only a restart changes the build, whatever this clock says');
  assert.equal(at({build: 'old', up: 70}, {was: 9000}), 'kept', 'the count went down, but this computer slept');
  assert.equal(at({build: 'old', up: 9060, mark: 'a'}), 'waiting');
  assert.equal(at({build: 'new', up: 9060, mark: 'a'}, {before: 'new'}), 'waiting', 'the same build proves nothing');
  assert.equal(at({build: 'new', up: 20}), 'proved');
  assert.equal(at({build: 'new', up: 20}, {installed: false}), 'proved', 'the answer got lost, the build did not');
  assert.equal(at({build: 'old', up: 20}), 'kept');
  assert.equal(at({build: 'third', up: 20}), 'other');
  const again = {before: 'new', installed: false};
  assert.equal(at({build: 'new', up: 20}, again), 'same');
  assert.equal(at({build: 'new', up: 20}, {before: 'new'}), 'proved');
  const card = {wanted: undefined, installed: false};
  assert.deepEqual([at({build: 'x', up: 20}, card), at({build: 'old', up: 20}, card)], ['changed', 'unclear'], 'the file can hold the build that ran before');
});

test('a refusal says why, and that nothing happened', () => {
  for (const [status, text, why] of [[409, 'Older build. Allow downgrade to install.', /older than/], [413, 'Upload not stored: the SD card is too full.', /too full/], [423, '', /admin password/], [401, '', /login/],
    [400, 'Image rejected. Check format, signature and policy.', /trusts/], [400, 'image flash mode 0, device 2; build with dio', /flash chip/], [503, '', /memory/], [500, '', /500/]]) {
    assert.match(refusal({status, text}), why);
    assert.match(refusal({status, text}), /^Not installed\..*goes on with its old firmware\.$/);
  }
});

test('only set-aside log files can be deleted under /iotawatt', () => {
  for (const name of ['iotalog.log.damaged-0', 'HISTLOG.LOG.DAMAGED-4294967295', 'integrations/Net_1.log.damaged-1797000000']) {
    const path = '/IotaWatt/' + name, r = files.rules(path, 'file');
    assert.deepEqual([r.read, r.edit, r.remove], [true, false, true], path);
    assert.equal(files.rules(path, 'dir').remove, false, path);
  }
  for (const name of ['auth.log', 'other.log', 'iotalog', 'histlog.log.old', 'integrations/.log', 'integrations/sub/Net.log',
    'integrations/Bad~1.log', 'integrations/Bad\\Net.log', 'integrations/Bad\0Net.log', 'integrations/Net.txt']) {
    assert.equal(files.rules(`/iotawatt/${name}.damaged-1797000000`).remove, false, name);
  }
  for (const time of ['', '01', '-1', '1.log', '1 ', '1/child', '4294967296', '1e9']) {
    assert.equal(files.rules('/iotawatt/iotalog.log.damaged-' + time).remove, false, time);
  }
});

test('the meter’s own files are locked, whatever the case', () => {
  const {rules} = files, may = path => { const r = rules(path); return [r.read, r.edit, r.remove].map(Number).join(''); };
  for (const path of ['/config.txt', '/CONFIG.TXT', '/config+1.txt', '/iotawatt/auth.a', '/IotaWatt/Config.b', '/iotawatt/trust.a', '/iotawatt/iotamsgs.txt', '/index.htm', '/INDEX.HTM.GZ', '/download/upload.tmp', '/a~1.txt', '/a.', '/x /b', '/a//b']) assert.equal(may(path), '000', path);
  for (const path of ['/iotawatt', '/iotawatt/iotalog.log', '/iotawatt/histlog.log', '/iotawatt/integrations/Net.log', '/esp_spiffs', '/esp_spiffs/config/device/burden.txt', '/themes', '/themes/board/app.js']) assert.equal(may(path), '100', path);
  assert.deepEqual(['/tables.txt', '/backup/config-1.txt', '/backup', '/notes.txt', '/data/iotawatt/x.txt', '/user/config.txt', '/recovery.js', '/notes.txt.src'].map(may), ['110', '101', '111', '111', '111', '111', '001', '001']);
  for (const path of ['/config.txt', '/iotawatt', '/themes', '/tables.txt', '/tables.txt.gz', '/a~1']) assert.ok(rules(path).why, path);
});
test('at least what the firmware refuses to delete is locked here', () => {
  const source = readFileSync(new URL('../../Firmware/IotaWatt/webServer.cpp', import.meta.url), 'utf8');
  const guard = source.slice(source.indexOf('static void removePath(const String& path){'), source.indexOf('void handleCreate(){')), own = source.slice(source.indexOf('static bool protectedSettings'), source.indexOf('static void transferLimit'));
  const names = [...(guard + own).matchAll(/F\("(\/[^"]+)"\)/g)].map(m => m[1]);
  assert.ok(names.length >= 6, String(names));
  for (const name of [...names, '/config.txt', '/iotawatt/iotalog.log', '/iotawatt/histlog.log', '/iotawatt/']) for (const path of [name, name + (/\.$/.test(name) ? 'a' : '')]) assert.equal(files.rules(path).remove, false, path);
  // The pages that the firmware answers itself.
  const embedded = [...readFileSync(new URL('../../Firmware/scripts/embed_webui.py', import.meta.url), 'utf8').matchAll(/^ {4}\("([\w.]+)", /gm)].map(m => m[1]);
  assert.ok(embedded.length >= 9);
  for (const name of embedded) if (name !== 'tables.txt') assert.equal(files.rules('/' + name).edit, false, name);
});

test('names for something new', () => {
  const wrong = files.nameProblem;
  for (const args of [['/', 'notes.txt', 'text'], ['/data', 'a b(1).json', 'text'], ['/', 'logs', 'folder'], ['/', 'fw.bin', 'upload'], ['/data', 'x', 'upload', ['X']]]) assert.equal(wrong(...args), undefined, String(args));
  for (const [args, why] of [[['/', '', 'folder'], /Enter/], [['/', 'a.b', 'folder'], /point/], [['/my.files', 'sub', 'folder'], /below one with a point/], [['/', 'a.exe', 'text'], /ending/], [['/', 'grün.txt', 'text'], /accents/], [['/', '../x.txt', 'text'], /letters/],
    [['/', 'a.', 'upload'], /end with/], [['/', 'x.txt', 'text', ['X.TXT']], /already/], [['/', 'config.txt', 'upload'], /can’t be used/], [['/iotawatt', 'x.txt', 'text'], /can’t be used/], [['/', 'iotawatt', 'folder'], /can’t be used/]]) assert.match(wrong(...args) ?? '', why, String(args));
  assert.equal(files.address('/a b/#1%.txt'), '/a%20b/%231%25.txt');
});

test('text comes back byte for byte', () => {
  const bytes = text => new TextEncoder().encode(text), {decode, encode} = files;
  for (const text of ['a\nb\n', 'a\r\nb\r\n', '\uFEFFa\n', '', 'no end', 'ü € 😀\n']) { const d = decode(bytes(text)); assert.deepEqual(encode(d.text, d.end), bytes(text), JSON.stringify(text)); assert.equal(d.mixed, false); }
  assert.deepEqual([decode(bytes('a\r\nb\r\nc\nd')).mixed, decode(bytes('a\r\nb\r\nc\nd')).end], [true, '\r\n']);
  assert.equal(decode(new Uint8Array([97, 0xff, 98])), null);
  assert.equal(decode(new Uint8Array([97, 0, 98])), null);
});

test('a size only from an answer about the file itself', () => {
  const size = headers => files.facts(new Headers(headers))?.size;
  assert.equal(size({ETag: 'W/"1234-99-7-2a"'}), 1234);
  assert.equal(size({ETag: '"0123456789abcdef-3"', 'Content-Length': '99'}), undefined, 'a page in the firmware');
  assert.equal(size({ETag: 'W/"1234-99-7-2a"', 'Content-Encoding': 'gzip'}), undefined, 'the packed sibling');
  assert.deepEqual([files.bytes(0), files.bytes(1023), files.bytes(2048), files.bytes(5 * 1048576), files.bytes(null)], ['0 B', '1023 B', '2.0 KB', '5.0 MB', '']);
});

// tools-install.js with a meter of a few lines. Something else holds the queue
// that all requests share, as a changed password did: the install must still end.
test('an install ends although no request gets through any more', async t => {
  const stored = new Map();
  Object.assign(globalThis, {window: globalThis, addEventListener() {}, removeEventListener() {}, location: new URL('http://m/themes/board/'), document: {baseURI: 'http://m/themes/board/'},
    localStorage: {getItem: k => stored.get(k) ?? null, setItem: (k, v) => stored.set(k, String(v)), removeItem: k => stored.delete(k)}});
  globalThis.fetch = async url => String(url).includes('theme.json') ? new Response('{}', {headers: {ETag: 'W/"2-1-1-a"'}}) : Response.json({stats: {build: 'old', runseconds: 9}});
  const {exclusive} = await import(kit + 'api.js'), {install, current} = await import(kit + 'tools-install.js');
  const block = () => { let free; exclusive(() => new Promise(done => { free = done; })); return () => free(); };
  globalThis.XMLHttpRequest = class { upload = {}; open() {} setRequestHeader() {} getResponseHeader() { return 'new'; } send() { this.status = 200; this.responseText = 'OK'; block(); this.onload(); } };
  t.mock.timers.enable({apis: ['setTimeout', 'setInterval', 'Date'], now: 1.8e12});
  const wait = async seconds => { for (let i = 0; i < seconds * 2; i++) { t.mock.timers.tick(500); for (let j = 0; j < 20; j++) await null; await new Promise(setImmediate); } };
  const free = block();
  install({name: 'a.bin', file: new Blob(['a']), wanted: 'new'});
  await wait(40);
  assert.equal(current().phase, 'refused', 'waits for ever before it starts');
  assert.equal(stored.size, 0);
  free();
  await wait(5);
  install({name: 'a.bin', file: new Blob(['a']), wanted: 'new'});
  await wait(20);
  assert.equal(current().phase, 'restart');
  await wait(200);
  assert.equal(current().phase, 'unknown', 'waits for ever after the upload');
});
