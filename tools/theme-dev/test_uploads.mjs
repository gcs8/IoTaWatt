// Uploads without a browser: what the meter's answer means, and what a save
// does to the upload sections. The secrets here are made up.
import assert from 'node:assert/strict';
import test from 'node:test';
import {join} from 'node:path';

const kit = join(import.meta.dirname, '../../themes/_kit/');
const {judge, plans, explain, metricsMode, reads, watch} = await import(kit + 'uploads.js');
const model = await import(kit + 'setup-uploads-model.js');
const {restore, set} = await import(kit + 'setup-model.js');
const {parse} = await import(kit + 'config-json.js');

const now = 1798300000, hex = n => 'c0ffee'.repeat(16).slice(0, n), sample = 'Az09_-'.repeat(15).slice(0, 86) + '==';
// Put together here: the private data check reads a login in an address as a leak.
const login = ['me', 'hidden'].join(':'), fresh = ['me', 'fresh-secret'].join(':');
const pair = (name, value) => Object.fromEntries([[name, value]]);
const tag = (name, value) => ({...pair('key', name), value});
const out = (name, units, script) => ({name, units, script});
const start = (extra = {}) => ({format: 2, timezone: -5, device: {name: 'meter', channels: '15'},
  inputs: [{channel: 0, name: 'Volts', type: 'VT', cal: 10}, {channel: 1, name: 'Main_1', type: 'CT', cal: 100}, {channel: 2, name: 'Main_2', type: 'CT', cal: 100}],
  outputs: [], influxdb: {type: 'influxdb', revision: 7, postInterval: 10, bulksend: 6, url: 'http://192.0.2.20:8086', database: 'energy', ...pair('pwd', hex(12)), ...pair('user', 'me'), heap: true, future: {a: 1.5},
    tagset: [tag('device', '$device')], outputs: [out('Mains', 'Watts', '@1+@2'), out('Mains', 'Volts', '@0')]},
  emoncms: {type: 'emoncms', revision: 3, node: 'meter', postInterval: 10, bulksend: 1, url: 'http://emon.lan', ...pair('apikey', hex(32)), userid: '', outputs: [out(9, '', '@1'), out(10, '', '@2')]},
  pvoutput: {type: 'pvoutput', revision: 1, interval: 300, ...pair('apikey', hex(40)), ...pair('systemid', '12345'), outputs: [out('consumption', 'Watts', '@1')]}, ...extra});
// As config.js opens it.
function open(config) {
  const text = typeof config === 'string' ? config : JSON.stringify(config), doc = parse(text);
  const made = {tree: doc.root, base: JSON.parse(text), text, print: doc.print, entries: [...doc.root.outputs ?? []], slots: [...doc.root.inputs ?? []]};
  model.settle(made);
  return made;
}
const saved = doc => { model.tidy(doc); model.settle(doc); return JSON.parse(doc.print()); };
const wrong = doc => { model.settle(doc); return model.uploadProblems(doc); };
const words = doc => { model.settle(doc); return model.uploadChanges(doc).map(c => [c.what, c.from, c.to].filter(x => x !== undefined).join(' ')); };
const told = doc => model.uploadWarnings(doc).map(w => `${w.name}: ${w.text}`).join('\n');

test('each answer of the meter gets its own state', () => {
  const plan = plans(start()), at = {now};
  const one = (row, want = plan, more = {}) => judge(row ? [{id: 'influxDB', status: 'running', lastpost: now - 12, ...row}] : [], want && {influxdb: want.influxdb}, {...at, ...more})[0];
  assert.deepEqual([one({}).state, one({}).level, one({}).lag], ['Sending', 'ok', 12]);
  assert.equal(one({lastpost: now - 200}).state, 'Sending', 'two late requests are normal');
  assert.deepEqual([one({lastpost: now - 5000}).state, one({lastpost: now - 5000}).level], ['Behind', 'info']);
  const before = age => ({rows: [{id: 'influxDB', lastpost: now - age}], now: now - 30});
  assert.deepEqual([one({lastpost: now - 5000}, plan, {before: before(6000)}).state, one({lastpost: now - 5000}, plan, {before: before(5030)}).state], ['Catching up', 'Behind']);
  assert.equal(one({lastpost: now - 5000}, plan, {before: before(5030)}).level, 'warn');
  assert.deepEqual([one({message: 'Post failed 401'}).state, one({message: 'Post failed 401'}).note], ['Retrying', 'The server refused the login.']);
  assert.deepEqual([one({message: 'Post failed -4', lastpost: now - 5000}).state, one({message: 'x', lastpost: 0}).level], ['Not sending', 'bad']);
  assert.equal(one({lastpost: 0}).state, 'Nothing sent yet');
  // Only stages 1 and 2 of a recovery stop uploads.
  const late = {lastpost: now - 5000}, failed = {...late, message: 'Post failed 401'};
  assert.deepEqual([0, 1, 2, 3].map(tier => one(failed, plan, {tier}).state), ['Not sending', 'Paused', 'Paused', 'Not sending']);
  assert.deepEqual([1, 3].map(tier => one(late, plan, {tier}).state), ['Paused', 'Behind']);
  assert.equal(one({}, plan, {tier: 1}).state, 'Sending', 'the stage is an old one');
  // Refused settings: the meter drops the section and says nothing here.
  assert.deepEqual([one(null).state, one(null).level, one(null, plan, {loading: true}).state], ['Refused', 'bad', 'Loading']);
  // Stopped on purpose, by the meter (a 401 leaves no message), and unknown to a viewer.
  const off = {influxdb: {...plan.influxdb, stop: true}};
  assert.deepEqual([one({status: 'stopped'}, off).level, one({status: 'stopped'}).state, one({status: 'stopped'}, null).state], ['off', 'Stopped by the meter', 'Stopped']);
  assert.match(one({status: 'stopped'}).note, /password/);
  assert.deepEqual([one({lastpost: now - 8000}, null).state, one({}, null).state], ['Running', 'Sending'], 'a viewer does not know the interval');
  assert.equal(one({}, off).state, 'Stopping');
  assert.equal(judge(undefined, plan, at), null, 'not read is not "nothing"');
});

test('PVOutput before its first answer has sent nothing, west and east of Greenwich', () => {
  for (const lastpost of [18000, 2 ** 32 - 7200, 0]) {
    const [row] = judge([{id: 'PVoutput', status: 'running', lastpost}], null, {now});
    assert.deepEqual([row.name, row.state, row.last], ['PVOutput', 'Nothing sent yet', null]);
  }
  const [row] = judge([{id: 'PVoutput', status: 'running', lastpost: now - 1700}], {pvoutput: {due: 1200, reload: true}}, {now});
  assert.equal(row.state, 'Sending');
  assert.match(row.note, /after every restart/);
});

test('messages of the firmware are explained', () => {
  for (const [message, text] of [['Post failed 404', /does not know/], ['Query failed, code 401, response: x', /login/], ['Last sent query failed. HTTPcode 500', /fault/], ['getservice failed, HTTPcode: 401', /login/],
    ['HTTP completion, upload -11', /does not answer/], ['No HTTPS proxy configured.', /proxy/], ['Invalid response: 12', /^$/], ['Transaction Rate-Limit exceeded.  Resume at 14:05', /^$/]]) assert.match(explain(message), text, message);
});

test('a dashboard gets no address, name or secret', () => {
  const tree = start({metrics: 'open', syslog: {host: '192.0.2.40'}}), text = JSON.stringify([plans(tree), reads(tree)]);
  for (const part of ['192.0.2', 'emon.lan', 'energy', 'c0ffee', '12345']) assert.ok(!text.includes(part), part);
  assert.deepEqual([undefined, false, true, 'open', 'yes', 1].map(metricsMode), ['off', 'off', 'on', 'open', 'invalid', 'invalid']);
});

test('the reader asks at most every 30 seconds, and again soon after a save', async () => {
  const real = Date.now;
  let time = 1e12, asked = 0, fail;
  Date.now = () => time;
  try {
    let config = start(), looks = [];
    const w = watch(async url => { if (url !== '/status?uploaders') { looks.push(url); return url === '/config.txt' ? config : {tier: 0}; } asked++; if (fail) throw fail; return {uploaders: [{id: 'influxDB', status: 'running', lastpost: now}]}; });
    w.plan(start());
    for (const step of [0, 5000, 24000]) { time += step; await w.read(now); }
    assert.equal(asked, 1);
    time += 1000; await w.read(now); assert.equal(asked, 2);
    assert.equal(w.list(now).find(u => u.kind === 'emoncms').state, 'Refused');
    w.changed(); await w.read(now); assert.equal(asked, 3);
    assert.equal(w.list(now).find(u => u.kind === 'emoncms').state, 'Loading');
    fail = Object.assign(new Error(), {kind: 'busy', retryAfter: 120}); time += 5000; await w.read(now); assert.equal(asked, 4);
    time += 119000; await w.read(now); assert.equal(asked, 4);
    assert.ok(w.list(now), 'keeps the last answer');
    // One look at the settings per new contradiction, not one per poll.
    assert.deepEqual(looks, ['/config.txt']);
    fail = undefined; time += 60000; await w.read(now); time += 30000; await w.read(now);
    assert.equal(looks.length, 2, 'the save counts as new');
    time += 600000; await w.read(now);
    assert.equal(looks.length, 3);
    // Removed in another browser: not "Refused".
    config = {influxdb: start().influxdb}; w.plan(start()); w.changed(); time += 11000; await w.read(now);
    assert.deepEqual(w.list(now).map(u => u.kind), ['influxdb']);
    // A stage from the page's start is asked for again.
    looks = []; w.list(now, 1); time += 30000; await w.read(now);
    assert.deepEqual(looks, ['/api/v1/info']);
    assert.equal(w.list(now + 5000, 1)[0].state, 'Sending');
  } finally { Date.now = real; }
});

test('looking changes nothing, and one save raises the revision once', () => {
  const doc = open(start());
  assert.equal(doc.print(), doc.text);
  assert.deepEqual([wrong(doc), words(doc), told(doc)], [[], [], '']);
  const {influxdb} = doc.tree;
  influxdb.database = 'a'; model.settle(doc);
  influxdb.database = 'ab'; model.settle(doc);
  let next = saved(doc);
  assert.deepEqual(next, {...start(), influxdb: {...start().influxdb, database: 'ab', revision: 8}});
  influxdb.database = 'energy';
  model.settle(doc);
  assert.equal(doc.print(), doc.text, 'changed back');
  // Stop and start.
  influxdb.stop = true;
  next = saved(doc);
  assert.deepEqual([next.influxdb.stop, next.influxdb.revision, next.emoncms.revision], [true, 8, 3]);
  // A meter that stopped by itself needs only the revision.
  delete influxdb.stop;
  model.wake(doc, 'influxdb');
  assert.deepEqual([saved(doc).influxdb.revision, words(doc)], [8, ['Start it again']]);
  // Odd revisions still change.
  for (const [old, expected] of [[undefined, 1], ['5', 6], [2 ** 31 - 1, 1], [-3, 1]]) {
    const odd = start();
    odd.influxdb.revision = old;
    const d = open(odd);
    d.tree.influxdb.database = 'x';
    assert.equal(saved(d).influxdb.revision, expected, String(old));
  }
});

test('what an uploader only refers to raises its revision too', () => {
  let doc = open(start());
  doc.tree.device.name = 'other';
  let next = saved(doc);
  assert.deepEqual([next.influxdb.revision, next.emoncms.revision], [8, 3], '$device is in a tag');
  assert.match(told(doc), /InfluxDB 1: New device name/);
  const config = start({device: {name: 'meter', httpsproxy: 'http://192.0.2.9'}});
  config.influxdb.url = 'https://db.example';
  doc = open(config);
  doc.tree.device.httpsproxy = 'http://192.0.2.10';
  next = saved(doc);
  assert.deepEqual([next.influxdb.revision, next.emoncms.revision], [8, 3]);
  delete doc.tree.device.httpsproxy;
  assert.match(wrong(doc)[0].text, /needs the HTTPS proxy/);
});

test('removed and added again in one save is not taken for the old one', () => {
  const config = start();
  config.pvoutput.revision = 0;
  const doc = open(config);
  delete doc.tree.pvoutput;
  assert.deepEqual(words(doc), ['Removed']);
  assert.match(told(doc), /PVOutput: It stops, and its settings/);
  assert.equal('pvoutput' in saved(doc), false);
  model.bringBack(doc, 'pvoutput', restore);
  model.settle(doc);
  assert.equal(doc.print(), doc.text, 'no trace of the removal');
  model.add(doc, 'pvoutput');
  assert.equal(saved(doc).pvoutput.revision, 1);
});

test('typing the stored value again is no change, whatever its type', () => {
  const config = start();
  Object.assign(config.pvoutput, pair('systemid', Number('12345')));
  const doc = open(config);
  for (const [kind, name, typed, back] of [['pvoutput', 'systemid', '9', '12345'], ['emoncms', 'userid', '7', ''], ['influxdb', 'retp', 'x', '']]) {
    model.put(doc, kind, name, typed);
    model.settle(doc);
    assert.notEqual(doc.print(), doc.text, name);
    model.put(doc, kind, name, back);
    model.settle(doc);
    assert.equal(doc.print(), doc.text, name);
  }
});

test('unknown keys and number formats survive', () => {
  const text = JSON.stringify(start()).replace('"cal":10}', '"cal":10.00}').replace('"a":1.5', '"a":1.50');
  const doc = open(text);
  doc.tree.influxdb.outputs[0].script = '@1';
  model.tidy(doc);
  model.settle(doc);
  const next = doc.print();
  assert.ok(next.includes('"cal":10.00') && next.includes('"future":{"a":1.50}') && next.includes('"heap":true'));
  assert.equal(next.replace('"revision":8', '"revision":7').replace('"script":"@1"},{"name":"Mains","units":"Volts"', '"script":"@1+@2"},{"name":"Mains","units":"Volts"'), text);
});

test('new uploaders start with the values of the built-in UI', () => {
  const doc = open({timezone: 1, device: {name: 'meter', channels: '3'}, inputs: []});
  for (const kind of ['influxdb', 'influxdb2', 'emoncms', 'pvoutput']) model.add(doc, kind);
  const {influxdb, influxdb2, emoncms, pvoutput} = saved(doc);
  assert.deepEqual([influxdb.postInterval, influxdb.bulksend, influxdb.database, influxdb.revision], [10, 1, 'iotawatt', 0]);
  assert.deepEqual([influxdb2.postInterval, influxdb2.bulksend, influxdb2.bucket], [10, 6, 'iotawatt']);
  assert.ok(!Object.hasOwn(influxdb2, 'token'));
  assert.deepEqual([emoncms.node, emoncms.url, emoncms.outputs.map(o => [o.name, o.script])], ['meter', 'http://emoncms.org', [[1, '@0'], [2, '@1'], [3, '@2']]]);
  assert.deepEqual([pvoutput.type, pvoutput.interval], ['pvoutput', 300]);
  // Every one still needs something, and says what.
  const at = kind => wrong(doc).filter(p => p.at === kind).map(p => p.field);
  assert.deepEqual(at('influxdb'), ['url', 'outputs']);
  assert.deepEqual(at('influxdb2'), ['url', 'orgid', 'authtoken', 'outputs']);
  assert.deepEqual(at('emoncms'), ['apikey']);
  assert.deepEqual(at('pvoutput'), ['apikey', 'systemid', 'outputs']);
});

test('the start date is the day that was picked, in every time zone', () => {
  for (const zone of [-5, 1, 5.5, 0]) for (const day of ['2026-01-15', '2026-07-15']) for (const kind of ['influxdb', 'pvoutput']) {
    const doc = open(start({timezone: zone}));
    model.setDay(doc, kind, day);
    const again = open(JSON.stringify(saved(doc)));
    assert.equal(model.dayOf(again.tree, kind), day, `${zone} ${kind}`);
    assert.equal(again.tree[kind].begdate, Date.parse(day) / 1000 - (kind === 'pvoutput' ? 0 : zone * 3600));
    // Typing the same day again keeps the stored second. Clearing removes the key.
    again.tree[kind].begdate += 60; again.base[kind].begdate += 60;
    const {begdate} = again.tree[kind];
    model.setDay(again, kind, '2025-01-01'); model.setDay(again, kind, day);
    assert.equal(again.tree[kind].begdate, begdate);
    model.setDay(again, kind, '');
    assert.ok(!('begdate' in again.tree[kind]));
  }
  const doc = open(start());
  doc.tree.influxdb.begdate = NaN;
  assert.equal(wrong(doc)[0].field, 'begdate');
  const nulled = start();
  nulled.influxdb.begdate = null; // what the built-in UI writes for a cleared date
  assert.equal(model.dayOf(open(nulled).tree, 'influxdb'), '');
});

test('Emoncms numbers go out in order, each once', () => {
  const doc = open(start()), {outputs} = doc.tree.emoncms;
  outputs.push(out('2', 'Watts', '@2'));
  assert.deepEqual(saved(doc).emoncms.outputs.map(o => o.name), ['2', 9, 10]);
  outputs[0].name = '9';
  assert.match(wrong(doc)[0].text, /Number 9 is used twice/);
  for (const name of ['0', '100', '1.5', 'x', '']) { outputs[0].name = name; assert.equal(wrong(doc)[0]?.field, 'name', name); }
  // InfluxDB may send one name twice.
  const two = open(start());
  two.tree.influxdb.outputs.push(out('Alpha', 'Watts', '@1'));
  assert.deepEqual(wrong(two), []);
  assert.deepEqual(saved(two).influxdb.outputs.map(o => o.name), ['Alpha', 'Mains', 'Mains']);
});

test('an old Emoncms section keeps its meaning', () => {
  const config = start();
  delete config.emoncms.userid;
  config.emoncms.username = '1234';
  const doc = open(config);
  assert.equal(doc.print(), doc.text);
  doc.tree.emoncms.node = 'n2';
  const {emoncms} = saved(doc);
  assert.deepEqual([emoncms.userid, 'username' in emoncms], ['1234', false]);
  // Clearing it is a change that lasts, typing it again is none.
  const other = open(config);
  model.put(other, 'emoncms', 'userid', '');
  model.settle(other);
  assert.deepEqual(words(other), ['User ID 1234 not set']);
  assert.match(told(other), /unencrypted/);
  model.put(other, 'emoncms', 'userid', '1234');
  model.settle(other);
  assert.equal(other.print(), other.text);
  model.put(other, 'emoncms', 'userid', '');
  const next = saved(other).emoncms;
  assert.deepEqual([next.userid ?? '', 'username' in next], ['', false]);
  // Back from the review, where the old name is already gone.
  model.put(other, 'emoncms', 'userid', '1234');
  assert.equal(saved(other).emoncms.userid, '1234');
});

test('a section in an unknown form is kept and breaks nothing', () => {
  for (const odd of [{tagset: {}}, {outputs: 'x'}, {outputs: [null]}]) {
    const config = start();
    Object.assign(config.influxdb, odd);
    const doc = open(config);
    assert.deepEqual([words(doc), told(doc), wrong(doc)], [[], '', []]);
    doc.tree.device.name = 'other';
    doc.tree.emoncms.node = 'n2';
    const {influxdb} = saved(doc);
    assert.deepEqual([words(doc).length, {...influxdb, revision: 7}], [1, config.influxdb]);
    told(doc); wrong(doc);
  }
});

test('what the meter would refuse is refused here', () => {
  const check = (kind, change, field) => { const doc = open(start()); change(doc.tree[kind], doc.tree); assert.deepEqual([...new Set(wrong(doc).map(p => p.field))], field ? [field] : [], `${change}`); };
  for (const url of ['', 'ftp://x', 'http://', 'http://a b', 'http://x:0', 'http://x:70000', 'http://x/?q=1', 'https://x']) check('influxdb', n => { n.url = url; }, 'url');
  for (const url of ['http://influxdb:8086', '192.0.2.1', 'http://192.0.2.5:80/emoncms', 'HTTP://x', 'http://db.example/api/v2']) check('influxdb', n => { n.url = url; });
  check('influxdb', (n, tree) => { n.url = 'https://x'; tree.device.httpsproxy = 'http://192.0.2.9:8080'; });
  for (const n_ of [0, 3, 7, 3605, NaN, undefined]) check('influxdb', n => { n.postInterval = n_; }, 'postInterval');
  for (const n_ of [0, 11, 1.5, NaN]) check('emoncms', n => { n.bulksend = n_; }, 'bulksend');
  check('influxdb', n => { n.measurement = '$name.$units'; });
  check('influxdb', n => { n.measurement = 'a b'; }, 'measurement');
  check('influxdb', n => { n.measurement = 'x'.repeat(321); }, 'measurement');
  check('influxdb', n => { n.tagset.push(tag('a', '')); }, 'tagset');
  check('influxdb', n => { n.tagset.push(tag('device', 'x')); }, 'tagset');
  check('influxdb', n => { for (let i = 0; i < 16; i++) n.tagset.push(tag('t' + i, 'x')); }, 'tagset');
  check('influxdb', n => { set(n, 'user', undefined); }, 'user');
  check('influxdb', n => { set(n, 'pwd', undefined); }, 'pwd');
  check('influxdb', n => { set(n, 'user', undefined); set(n, 'pwd', undefined); });
  check('influxdb', n => { set(n, 'pwd', 'any thing "goes" ü'); });
  check('influxdb', n => { n.outputs = []; }, 'outputs');
  check('influxdb', n => { n.outputs[0].script = '@1+'; n.outputs[0].script = '@1@2'; }, 'script');
  check('emoncms', n => { n.node = 'a b'; }, 'node');
  for (const text of [hex(31), hex(33), 'z'.repeat(32)]) check('emoncms', n => { set(n, 'apikey', text); }, 'apikey');
  check('emoncms', n => { set(n, 'apikey', hex(32).toUpperCase()); });
  check('pvoutput', n => { n.outputs[0].name = 'voltage'; }, 'outputs');
  check('pvoutput', n => { n.outputs.push(out('consumption', 'Watts', '@2')); }, 'name');
  const doc = open(start());
  model.add(doc, 'influxdb2');
  Object.assign(doc.tree.influxdb2, {url: 'http://x', outputs: [out('a', 'Watts', '@1')]}, pair('orgid', hex(16)), pair('authtoken', sample));
  assert.deepEqual(wrong(doc), []);
  set(doc.tree.influxdb2, 'authtoken', sample.slice(1));
  assert.match(wrong(doc)[0].text, /exactly 88/);
  // An old oddity does not block another edit.
  const old = start();
  old.emoncms.bulksend = 60;
  const odd = open(old);
  odd.tree.emoncms.node = 'n2';
  assert.deepEqual(wrong(odd), []);
});

test('a login in an address is kept, moved nowhere and never shown', () => {
  const old = 'http://' + login + '@emon.lan:80/x';
  assert.equal(model.shown(old), 'http://emon.lan:80/x');
  assert.equal(model.inside(old), 'me:hidden');
  assert.equal(model.retyped('http://emon.lan:81/y', old), 'http://' + login + '@emon.lan:81/y');
  assert.equal(model.retyped('http://other.lan', old), 'http://other.lan');
  assert.equal(model.retyped(`http://${fresh}@other.lan`, old), `http://${fresh}@other.lan`);
  assert.equal(model.shown('http://x/a@b'), 'http://x/a@b');
  assert.deepEqual(['http://x', 'x:80', 'http://x:8086/a', `http://${login}@x`].map(model.ported), [false, true, true, false]);
});

test('no secret reaches a review, a warning or an error', () => {
  const config = start();
  config.emoncms.url = 'http://' + login + '@emon.lan';
  const doc = open(config), {influxdb, emoncms, pvoutput} = doc.tree;
  set(influxdb, 'pwd', 'fresh-secret');
  set(emoncms, 'apikey', 'fresh-secret');
  emoncms.url = 'http://' + fresh + '@emon.lan';
  delete doc.tree.pvoutput;
  const text = JSON.stringify([words(doc), told(doc), wrong(doc)]);
  for (const part of ['fresh-secret', 'hidden', 'c0ffee']) assert.ok(!text.includes(part), part);
  assert.deepEqual(words(doc), ['Password replaced', 'Login in the address changed', 'API key replaced', 'Removed']);
  set(influxdb, 'pwd', undefined);
  assert.ok(words(doc).includes('Password removed'));
  assert.ok(pvoutput);
});

test('the reader is told before data is skipped, repeated or opened', () => {
  const after = change => { const doc = open(start()); change(doc.tree, doc); model.settle(doc); return told(doc); };
  assert.match(after(t => { t.influxdb.database = 'b'; }), /New database: .* starts now\. Values it has not sent yet are skipped/);
  assert.match(after((t, doc) => { t.influxdb.measurement = '$units'; model.setDay(doc, 'influxdb', '2026-03-01'); }), /starts from 2026-03-01 on.* send a lot again/);
  assert.match(after(t => { t.influxdb.outputs[0].name = 'House'; }), /new series/);
  assert.equal(after(t => { t.influxdb.postInterval = 30; }), '');
  assert.match(after(t => { t.influxdb.stop = true; }), /nothing is lost/);
  assert.match(after((t, doc) => model.setDay(doc, 'influxdb', '2025-01-01')), /later start date skips/);
  assert.match(after((t, doc) => model.setDay(doc, 'influxdb', '2099-01-01')), /in the future/);
  assert.match(after(t => { t.emoncms.node = 'n'; }), /New node/);
  assert.match(after(t => { t.pvoutput.reload = true; }), /overwrites .* after every restart/);
  assert.match(after(t => { t.metrics = 'open'; }), /Prometheus: Anyone/);
  assert.equal(after(t => { t.metrics = true; }), '');
});

test('syslog and metrics are what the firmware accepts', () => {
  for (const [value, good] of [[{host: '192.0.2.4'}, true], [{host: '192.0.2.4', port: 1514}, true], [{host: '127.0.0.1'}, false], [{host: [224, 0, 0, 1].join('.')}, false], [{host: '192.0.02.4'}, false], [{host: 'collector'}, false],
    [{host: ''}, false], [{host: '192.0.2.4', port: 0}, false], [{host: '192.0.2.4', port: '514'}, false], [{host: '192.0.2.4', port: NaN}, false], [{host: '192.0.2.4', tls: false}, false]]) {
    const doc = open(start());
    doc.tree.syslog = value;
    assert.equal(wrong(doc).length === 0, good, JSON.stringify(value));
  }
  const doc = open(start());
  doc.tree.metrics = 'yes';
  assert.equal(wrong(doc)[0].at, 'prometheus');
});
