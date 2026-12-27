// The Tools pages' rules without a browser: reading the log in pieces, what a
// Wi-Fi answer means and what a backup would change.
import assert from 'node:assert/strict';
import test from 'node:test';

const kit = new URL('../../themes/_kit/', import.meta.url).href;
globalThis.window = globalThis;
globalThis.location = {origin: 'http://meter.test', href: 'http://meter.test/', pathname: '/', hash: ''};
globalThis.document = {hidden: false, addEventListener() {}, removeEventListener() {}};
const {stream, explain, fileName} = await import(kit + 'tools-io.js');
const {journal, whole, lines, place, LOG, BEFORE, PIECE} = await import(kit + 'tools-messages.js');
const {wrong, verdict, network, hotspot} = await import(kit + 'tools-wifi-model.js');
const {candidate, effects, readable} = await import(kit + 'tools-restore.js');

const encode = text => new TextEncoder().encode(text), decode = data => new TextDecoder().decode(data);
// A card that answers like streamFile(). sent counts the bytes that left the
// meter, in chunks of a TCP segment. `cut` ends a reply after that many bytes.
function card(files, {cut} = {}) {
  const m = {files, sent: [], asked: []};
  globalThis.fetch = async url => {
    const {pathname, searchParams} = new URL(url), pos = Number(searchParams.get('textpos'));
    m.asked.push(pathname + '?textpos=' + pos);
    if (m.files[pathname] === undefined) return new Response('Not Found', {status: 404});
    const data = encode(m.files[pathname]);
    let at = pos < 0 ? Math.max(0, data.length + pos) : Math.min(pos, data.length);
    if (at) at = data.indexOf(10, at) + 1 || data.length;
    const body = data.subarray(at), n = m.sent.push(0) - 1;
    let from = 0;
    return new Response(new ReadableStream({pull(out) {
      if (from >= body.length) return out.close();
      if (cut && from >= cut) return out.error(new TypeError('network'));
      out.enqueue(body.slice(from, from += 1460));
      m.sent[n] = Math.min(from, body.length);
    }}), {headers: {'Content-Length': String(body.length)}});
  };
  return m;
}
const text = (from, to) => Array.from({length: to - from}, (_, i) => `12/${10 + (from + i) % 20}/26 10:00:00 message ${from + i}\r\n`).join('');
const all = log => log.rows.map(r => r.raw).join('\n');
const want = value => value.split('\r\n').filter(Boolean).join('\n');

test('older messages arrive in pieces, without a gap, a repeat or the whole file', async () => {
  const old = text(0, 700), now = text(700, 2700), m = card({[LOG]: now, [BEFORE]: old});
  const log = journal();
  await log.latest();
  assert.ok(want(now).endsWith(all(log)) && m.sent[0] <= PIECE);
  for (let i = 0; !log.first; i++) {
    assert.ok(i < 30);
    // New messages at the end move every position.
    if (i < 3) m.files[LOG] += text(5000 + i, 5001 + i);
    await log.older();
  }
  assert.equal(all(log), want(old + now));
  assert.ok(m.sent.every(n => n <= PIECE + 1024 + 3 * 1460), `a request sent ${Math.max(...m.sent)} bytes`);
  assert.equal(await log.older(), false);
});

test('a log that rotated or broke off says so and keeps what is loaded', async () => {
  const m = card({[LOG]: text(0, 900)}), log = journal();
  await log.latest();
  const before = all(log);
  m.files = {[LOG]: text(900, 910), [BEFORE]: m.files[LOG]};
  await assert.rejects(log.older(), {kind: 'moved'});
  assert.equal(all(log), before);
  card({[LOG]: text(0, 900)}, {cut: 2000});
  await assert.rejects(log.older(), {kind: 'offline'});
  assert.equal(all(log), before);
  await assert.rejects(journal().latest(), {kind: 'offline'}); // not half a log that looks whole
});

test('without an older file, and with an empty log, the start is the start', async () => {
  for (const file of ['', text(0, 3)]) {
    const log = journal();
    card({[LOG]: file});
    await log.latest();
    assert.equal(await log.older(), false);
    assert.equal(log.first, true);
    assert.equal(log.rows.length, file ? 3 : 0);
  }
});

test('repeated lines without a time are shown twice rather than left out', () => {
  const line = encode('SD initialized.\n'), data = encode('SD initialized.\n'.repeat(9));
  assert.equal(place(data, line, 32), 32);
  assert.equal(place(data, encode('no'), 99), -1);
});

test('a download goes on after the meter’s ten seconds, and never mixes two files', async () => {
  const file = '\r\n' + text(0, 900), m = card({[LOG]: file}, {cut: 9000});
  assert.equal(decode(await whole(LOG)), file);
  assert.ok(m.asked.length > 2);
  const base = globalThis.fetch;
  let calls = 0;
  globalThis.fetch = url => { if (++calls === 2) m.files[LOG] = text(0, 5); return base(url); };
  await assert.rejects(whole(LOG), {kind: 'moved'});
  card({[LOG]: 'x'.repeat(5000)}, {cut: 2000}); // no line to go on from
  await assert.rejects(whole(LOG), {kind: 'offline'});
});

test('every line stays, whatever it looks like', () => {
  const rows = lines('\r\n** Restart **\r\n\n\r\nSD initialized.\r\n1/08/26 19:39:43z Reset reason: External System\r\n13/40/26 10:00:00 odd\n12/31/26 23:59:59 <b>x</b>\npart');
  assert.deepEqual(rows.map(r => r.text), ['** Restart **', 'SD initialized.', 'Reset reason: External System', '13/40/26 10:00:00 odd', '<b>x</b>', 'part']);
  assert.deepEqual([rows[0].restart, rows[2].utc, rows[2].date, rows[4].date, rows[3].date], [true, true, '2026-01-08', '2026-12-31', undefined]);
});

test('Wi-Fi input is checked as the meter does', () => {
  assert.deepEqual(wrong('Net', 'longenough'), {});
  assert.deepEqual(wrong('Net', '', {open: true}), {});
  assert.deepEqual(wrong('Net', ''), {}); // hidden and open: the question says so
  assert.ok(wrong('', 'longenough').name && wrong('é'.repeat(17), 'longenough').name);
  assert.ok(wrong('Net', '', {open: false}).word && wrong('Net', 'short').word && wrong('Net', 'x'.repeat(64)).word);
  assert.deepEqual(wrong('Net', 'aB3'.repeat(21) + '0'), {});
});

test('only proof counts as connected or gone back', () => {
  const from = {name: 'Old', since: 100}, trial = {from, to: 'New', sent: 0};
  assert.equal(verdict(trial, network(undefined), 5000), 'waiting');
  assert.equal(verdict(trial, from, 5000), 'waiting'); // it has not left yet
  assert.equal(verdict(trial, {name: 'New', since: 0}, 9000), 'joined');
  assert.equal(verdict(trial, {name: 'Old', since: 190}, 70000), 'back');
  assert.equal(verdict(trial, from, 90000), 'back');
  const same = {from, to: 'Old', sent: 0};
  assert.equal(verdict(same, from, 5000), 'waiting');
  assert.equal(verdict(same, {name: 'Old', since: 110}, 12000), 'unsure'); // even an early flash write can fail
  assert.equal(verdict({...trial, from: {}}, {name: 'New', since: 170}, 72000), 'unsure'); // no initial status
  assert.equal(verdict({...trial, from: {...from, mac: 'A'}}, {name: 'New', mac: 'B'}, 9000), 'waiting'); // another meter
  assert.equal(verdict(same, {name: 'Old', since: 170}, 72000), 'unsure');
  const unset = {from: {name: 'Old', since: 0}, to: 'New', sent: 0}; // no clock
  assert.equal(verdict(unset, unset.from, 5000, false), 'waiting');
  assert.equal(verdict(unset, unset.from, 70000, true), 'back');
});

test('the hotspot password follows the firmware', () => {
  assert.deepEqual(['Iotw01', 'Basement', '', undefined, 'x'.repeat(64)].map(hotspot), ['IotaWatt', 'Basement', 'IotaWatt', 'IotaWatt', 'IotaWatt']);
});

const config = (name, more) => ({device: {name}, inputs: [{channel: 0, name: 'Volts', type: 'VT'}, null], outputs: [], ...more});
test('restore refuses replacement characters before comparing or writing', async () => {
  const broken = new Blob(['{"device":{"name":"', new Uint8Array([0xff]), '"},"inputs":[]}']);
  const text = await broken.text();
  assert.throws(() => candidate(text), /UTF-8/);
  assert.throws(() => candidate('{"device":{"name":"\\uFFFD"},"inputs":[]}'), /UTF-8/);
});

test('a backup is checked and compared before anything is sent', () => {
  const file = candidate('/* mine */\n// note\n' + JSON.stringify(config('A', {influxdb2: {url: 'http://x', name: 'a"/*b*/c'}})));
  assert.equal(file.tree.influxdb2.name, 'a"/*b*/c');
  assert.equal(file.tree.influxdb2.url, 'http://x');
  JSON.parse(file.text);
  for (const text of ['', '[]', '{}', 'hello', '{"device":{},"device":{},"inputs":[]}', JSON.stringify({device: {}, inputs: [{channel: 3}]}), JSON.stringify(config('A', {x: 'y'.repeat(17000)}))]) {
    assert.throws(() => candidate(text), {kind: 'input'}, text.slice(0, 40));
  }
  const now = config('B', {inputs: [{channel: 0, name: 'Volts'}, {channel: 1, name: 'Oven'}], integrators: [{name: 'Import'}]});
  const about = effects(file.tree, now, false);
  assert.match(about.holds, /1 input, 0 outputs, 0 integrators, uploads to InfluxDB 2/);
  assert.match(about.lines.join(' '), /“B” will be called “A”.*Oven.*delete.*Import/);
  assert.equal(about.blocked, false);
  assert.equal(effects(file.tree, now, true).blocked, true);
  assert.equal(effects(file.tree, config('A'), true).blocked, false);
  assert.deepEqual(effects(file.tree, null, true).lines, []); // a blank card
  // Comments in the meter's own file must not hide what a restore deletes.
  const commented = readable('// mine\n' + JSON.stringify(now));
  assert.deepEqual(effects(file.tree, commented, false), about);
  assert.equal(readable('{'), undefined);
});

test('errors say what to do', async () => {
  globalThis.fetch = async () => new Response('Unavailable during recovery', {status: 503, headers: {'Retry-After': '60'}});
  assert.match(explain(await stream('/x').catch(e => e)), /SD card/);
  globalThis.fetch = async () => new Response('IoTaWatt-Login', {status: 401});
  assert.match(explain(await stream('/x').catch(e => e)), /login/);
  globalThis.fetch = async () => { throw new TypeError(); };
  assert.match(explain(await stream('/x').catch(e => e)), /does not answer/);
  assert.equal(fileName('config', 'My meter/1', 'json', new Date(2026, 11, 5)), 'iotawatt-config-My_meter_1-05Dec2026.json');
});
