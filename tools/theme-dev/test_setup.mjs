// Setup's rules without a browser: what a save keeps, how it can fail, and what
// scripts and phases mean. A small meter stands in for the network.
import assert from 'node:assert/strict';
import test from 'node:test';
import {createHash} from 'node:crypto';
import {readFileSync, readdirSync} from 'node:fs';
import {join} from 'node:path';
import {isDeepStrictEqual} from 'node:util';

const kit = join(import.meta.dirname, '../../themes/_kit/');
const fixtures = join(import.meta.dirname, '../../themes/_fixtures/');
const load = path => JSON.parse(readFileSync(join(fixtures, path), 'utf8'));
const scenarios = readdirSync(join(fixtures, 'scenarios'));
const rows = name => readFileSync(join(fixtures, 'scenarios', name, 'routes.jsonl'), 'utf8').trim().split('\n').map(JSON.parse);
const body = (name, path) => rows(name).find(r => r.path === path && r.status === 200)?.body;
const configs = scenarios.map(name => [name, body(name, '/config.txt')]).filter(([, c]) => c);
const tables = body('mains-72', '/tables.txt');

globalThis.window = globalThis;
globalThis.location = {origin: 'http://meter.test', href: 'http://meter.test/', pathname: '/', hash: ''};
globalThis.document = {hidden: false, addEventListener() {}, removeEventListener() {}};

const {parse: parseJson} = await import(kit + 'config-json.js');
const {openConfig, startConfig, save} = await import(kit + 'config.js');
const {restart} = await import(kit + 'restart.js');
const {first, says} = await import(kit + 'setup-start.js');
const flash = await import('../../recovery/steadfast-api.v1.js');
const script = await import(kit + 'script.js');
const phases = await import(kit + 'phases.js');
const {wiring, direct, explain} = await import(kit + 'setup-phases.js');
const model = await import(kit + 'setup-model.js');
const zones = await import(kit + 'setup-zones.js');
const extras = await import(kit + 'setup-extras.js');
const board = await import(kit + 'setup-burden.js');
const calibrate = await import(kit + 'setup-calibrate.js');
const {effects} = await import(kit + 'setup-effect.js');
const session = await import(kit + 'setup-session.js');
const {parsed, hint} = await import(kit + 'setup-ui.js');
const {reader} = await import(kit + 'api.js');
const {readings, wiring: seen} = await import(kit + 'power.js');

const hash = text => createHash('sha256').update(text).digest('base64').replaceAll('+', '-').replaceAll('/', '_');
const text = value => typeof value === 'string' ? value : JSON.stringify(value);

// ---- A meter ----

const BURDEN = '/esp_spiffs/config/device/burden.txt';

// fault(path, method) may return a Response, 'drop' (never arrived) or
// 'lost' (done, but the answer got lost).
function meter(config, fault = () => {}) {
  const m = {config, files: new Map(), log: [], writes: 0};
  globalThis.fetch = async (url, {method = 'GET', body: form, headers = {}} = {}) => {
    const {pathname, searchParams} = new URL(url);
    const file = form?.get?.('file'), target = file ? '/' + file.name.replace(/^\//, '') : pathname;
    m.log.push(`${method} ${target}`);
    const wrong = fault(target, method, m);
    if (wrong instanceof Response) return wrong;
    if (wrong === 'drop') throw new TypeError('network');
    let reply;
    if (pathname === BURDEN && method === 'GET') reply = m.files.has(BURDEN) ? new Response(m.files.get(BURDEN)) : new Response('', {status: 404});
    else if (pathname === '/config.txt') reply = new Response(m.config, {headers: {'X-configSHA256': hash(m.config)}});
    else if (pathname === '/list') reply = Response.json([...m.files.keys()].map(name => ({type: 'file', name: name.slice(8)})));
    else if (pathname === '/api/v1/info') reply = m.caps ? Response.json({api: 1, api_min: 1, caps: m.caps}) : new Response('', {status: 404});
    else if (method === 'DELETE' || (method === 'POST' && pathname === '/api/v1/remove' && m.caps?.includes('remove'))) {
      reply = m.files.delete(searchParams.get('path')) ? new Response('') : new Response('BAD PATH', {status: 400});
    }
    else if (target === '/config+1.txt') {
      if (headers['X-configSHA256'] !== hash(m.config)) return new Response('Config not current', {status: 409});
      m.config = await file.text();
      m.writes++;
      m.loaded = m.files.get(BURDEN); // the only moment at which the meter reads it
      reply = new Response('OK');
    } else if (method === 'POST') { m.files.set(target, await file.text()); reply = new Response('OK'); }
    else reply = new Response('', {status: 404});
    if (wrong === 'lost') throw new TypeError('network');
    return reply;
  };
  return m;
}
// The flash client remembers what the firmware offers.
const firmware = async (m, caps) => { m.caps = caps; await flash.info(true); m.log.length = 0; return m; };
const quick = async run => { // no waiting for the retry delays
  const real = globalThis.setTimeout;
  globalThis.setTimeout = (done, ms, ...rest) => real(done, ms > 5000 ? ms : 0, ...rest);
  try { return await run(); } finally { globalThis.setTimeout = real; }
};

// ---- JSON ----

test('an edit changes one value and keeps every other byte', () => {
  const source = '{ "a" : 1.50, "big":12345678901234567890,\n "s":"\\u0040\\/1", "n":[1, 2.0 ,{"x":1e3}], "__proto__": {"y":0}, "gone":1 }';
  const doc = parseJson(source);
  assert.equal(doc.print(), source);
  doc.root.n[2].z = 'new';
  delete doc.root.gone;
  const out = doc.print();
  for (const kept of ['1.50', '12345678901234567890', '"\\u0040\\/1"', '2.0', '"x":1e3', '"__proto__":{"y":0}']) assert.ok(out.includes(kept), kept);
  assert.ok(out.includes('"z":"new"') && !out.includes('gone'));
  assert.throws(() => parseJson('{"a":1,"a":2}'), {kind: 'damaged'});
  assert.throws(() => parseJson('{"a":'), SyntaxError);
});

test('moved, removed and replaced members keep their own text', () => {
  const doc = parseJson('{"o":[{"n":"a","v":1.0},{"n":"b","v":2.0},{"n":"c","v":3.0}]}');
  const [a, b, c] = doc.root.o;
  doc.root.o = [c, a];
  a.n = 'A';
  assert.equal(doc.print(), '{"o":[{"n":"c","v":3.0},{"n":"A","v":1.0}]}');
  doc.root.o.push(b);
  assert.ok(doc.print().endsWith('{"n":"b","v":2.0}]}'));
});

// Mark every object and value of a configuration, then edit everything the
// pages can edit. No mark may be lost.
function mark(node, path = '') {
  if (Array.isArray(node)) node.forEach((x, i) => mark(x, `${path}/${i}`));
  else if (node && typeof node === 'object') {
    for (const [name, child] of Object.entries(node)) mark(child, `${path}/${name}`);
    node['x-future'] = path || '/';
  }
}
const marks = (node, found = []) => {
  if (Array.isArray(node)) node.forEach(x => marks(x, found));
  else if (node && typeof node === 'object') for (const [name, x] of Object.entries(node)) name === 'x-future' ? found.push(x) : marks(x, found);
  return found.sort();
};
function overlay(node, extra) {
  for (const [name, value] of Object.entries(extra)) {
    if (value === null) continue;
    if (typeof value === 'object') overlay(node[name] ??= Array.isArray(value) ? [] : {}, value);
    else node[name] = value;
  }
}

test('unknown keys survive every edit on every captured configuration', async () => {
  for (const [name, config] of configs) {
    const start = structuredClone(typeof config === 'string' ? JSON.parse(config) : config);
    if (name !== 'big') { mark(start); if (start.outputs?.length) overlay(start, load('config-sentinels.json')); }
    const m = meter(JSON.stringify(start));
    const doc = await openConfig(), {tree} = doc;
    assert.equal(doc.print(), m.config, name);
    const burden = tree.device.burden;
    tree.device.name = 'Renamed1';
    model.set(tree.device, 'service', 'three');
    tree.device.phase_labels = ['L1', 'L2', 'L3'];
    zones.useZone(tree, 'Europe/Paris');
    zones.useOffset(tree, 5.75);
    zones.useRule(tree, 'Europe');
    zones.useRule(tree, '');
    const ct = tree.inputs.find(x => x?.type === 'CT');
    ct.name = 'Renamed_CT';
    model.useModel(ct, tables.CT.find(x => x.model === 'SCT013-000'), burden[ct.channel]);
    model.useModel(ct, undefined, burden[ct.channel]);
    model.setTurns(ct, 1234, burden[ct.channel]);
    for (const [key, value] of [['reverse', true], ['double', true], ['signed', true], ['role', 'solar'], ['phase_tag', 'B'], ['vphase', 120], ['vmult', 2]]) { model.set(ct, key, value); model.set(ct, key, undefined); model.set(ct, key, value); }
    model.useModel(tree.inputs[0], tables.VT[0], 0);
    if (tree.outputs.length > 1) {
      tree.outputs.push(tree.outputs.shift());
      tree.outputs[0].name = 'Moved';
      tree.outputs[0].units = 'VA';
    }
    tree.outputs.push({name: 'Added', units: 'Watts', script: '@1+@2'});
    if (name === 'big') { // already close to the limit
      while (doc.print().length <= 16384) tree.outputs.push({name: 'More', units: 'Watts', script: '@1'});
      assert.equal((await save(doc)).step, 'check');
      assert.equal(m.writes, 0);
      continue;
    }
    const result = await save(doc);
    assert.equal(result.state, 'saved', `${name}: ${result.reason}`);
    const stored = JSON.parse(m.config);
    assert.deepEqual(marks(stored).filter(x => x !== '/dstrule' && !x.startsWith('/dstrule/')), marks(start).filter(x => !x.startsWith('/dstrule')), name);
    for (const [key, value] of Object.entries(start)) if (!['device', 'inputs', 'outputs', 'timezone', 'dstrule'].includes(key)) assert.deepEqual(stored[key], value);
    // Changing the type of an input is the one edit that drops keys, and only its own.
    const again = result.doc, input = again.tree.inputs.findLast(Boolean);
    model.changeType(input, input.type === 'CT' ? 'VT' : 'CT');
    assert.equal(input['x-future'], `/inputs/${input.channel}`);
  }
});

// ---- Saving ----

const plain = JSON.stringify(configs.find(([n]) => n === 'mains-72')[1]);
async function attempt(fault, change = doc => { doc.tree.inputs[1].name = 'Grid_L1'; }) {
  const m = meter(plain, fault), doc = await openConfig();
  change(doc, m);
  const draft = doc.print();
  return {m, doc, draft, result: await quick(() => save(doc))};
}
const isConfig = path => path === '/config+1.txt';
const refuse = (status, message = '') => () => new Response(message, {status});

test('a save copies the old configuration first and reads the new one back', async () => {
  const {m, draft, result} = await attempt();
  assert.equal(result.state, 'saved');
  assert.equal(m.config, draft);
  assert.equal(result.doc.text, draft);
  assert.deepEqual([...m.files.values()], [plain]);
  assert.ok(m.files.has(result.backup));
  const at = what => m.log.findIndex(x => x.startsWith(what));
  assert.ok(at('POST /backup/') < at('POST /config+1.txt') && m.log.lastIndexOf('GET /config.txt') > at('POST /config+1.txt'));
});

test('nothing is written if nothing changed', async () => {
  const {m, result} = await attempt(undefined, doc => { doc.tree.inputs[1].name = doc.tree.inputs[1].name + ''; });
  assert.ok(result.same);
  assert.deepEqual(m.log, ['GET /config.txt']);
});

test('a configuration that changed meanwhile is never overwritten', async () => {
  const other = plain.replace('Main_Phase_1', 'Someone_Else');
  const early = await attempt(undefined, (doc, m) => { doc.tree.inputs[1].name = 'Mine'; m.config = other; });
  assert.equal(early.result.state, 'conflict');
  assert.equal(early.m.config, other);
  assert.equal(early.m.files.size, 0);
  // Or between the check and the upload.
  const late = await attempt((path, method, m) => { if (isConfig(path)) m.config = other; });
  assert.equal(late.result.state, 'conflict');
  assert.equal(late.m.config, other);
});

test('every failure ends in a state that matches the meter', async () => {
  const cases = [
    ['no copy on the card', p => p.startsWith('/backup/') ? refuse(500, 'Upload write failed')() : undefined, 'unchanged', 'backup'],
    ['copy never arrives', p => p.startsWith('/backup/') ? 'drop' : undefined, 'unchanged', 'backup'],
    ['login needed', p => p.startsWith('/backup/') ? refuse(401)() : undefined, 'unchanged', 'backup'],
    ['meter refuses the file', p => isConfig(p) ? refuse(400, 'Invalid settings file')() : undefined, 'unchanged', 'save'],
    ...[403, 423, 428].map(n => [`meter answers ${n}`, p => isConfig(p) ? refuse(n, 'Protected')() : undefined, 'unchanged', 'save']),
    ['name bound to passwords', p => isConfig(p) ? refuse(409, 'Remove passwords before changing the device name.')() : undefined, 'unchanged', 'save'],
    ['too large for the meter', p => isConfig(p) ? refuse(413)() : undefined, 'unchanged', 'save'],
    ['upload never arrives', p => isConfig(p) ? 'drop' : undefined, 'unchanged', 'save'],
    ['write error', p => isConfig(p) ? refuse(500, 'Upload write failed')() : undefined, 'unchanged', 'save'],
    ['answer lost after storing', p => isConfig(p) ? 'lost' : undefined, 'saved', 'save'],
  ];
  for (const [name, fault, state, step] of cases) {
    const {m, draft, result} = await attempt(fault);
    assert.equal(result.state, state, name);
    assert.equal(result.step, step, name);
    assert.equal(m.config, state === 'saved' ? draft : plain, name);
    assert.equal(m.log.filter(x => x === 'POST /config+1.txt').length, step === 'save' ? 1 : 0, `${name}: never sent twice`);
    if (step === 'save') assert.ok(m.files.has(result.backup), name);
    if (name.startsWith('meter answers')) assert.ok(result.kind === 'forbidden' && !result.again, `${name}: a clear refusal needs no second look`);
  }
});

test('a read-back that fails, differs or never comes is reported as such', async () => {
  // Unreadable once, then fine.
  let reads = 0;
  const once = await attempt((p, method, m) => p === '/config.txt' && m.writes && !reads++ ? 'drop' : undefined);
  assert.equal(once.result.state, 'saved');
  // The upload succeeded but Setup cannot open the read-back without a checksum.
  let missing = true;
  const unchecked = await attempt((p, method, m) => p === '/config.txt' && m.writes && missing ? new Response(m.config) : undefined);
  assert.equal(unchecked.result.state, 'unknown');
  assert.ok(unchecked.result.written && unchecked.m.files.has(unchecked.result.backup));
  missing = false;
  assert.equal((await unchecked.result.again()).state, 'saved');
  assert.equal(unchecked.m.writes, 1);
  // The meter stored something else.
  const wrong = await attempt((p, method, m) => { if (p === '/config.txt' && m.writes) m.config = '{}'; });
  assert.equal(wrong.result.state, 'different');
  assert.ok(wrong.result.backup);
  // Silence after the upload, then an answer.
  let silent = true;
  const gone = await attempt((p, method, m) => isConfig(p) ? 'lost' : p === '/config.txt' && m.writes && silent ? 'drop' : undefined);
  assert.equal(gone.result.state, 'unknown');
  silent = false;
  assert.equal((await gone.result.again()).state, 'saved');
  assert.equal(gone.m.writes, 1);
});

// ---- Old copies ----

const removals = m => m.log.filter(x => /^DELETE|\/remove$/.test(x));
const copies = m => [...m.files.keys()].filter(p => /^\/backup\/config-\d{14}-[\da-f]{8}\.txt$/.test(p)).sort();
const five = [1, 2, 3, 4, 5].map(i => `/backup/config-2020010100000${i}-0000000${i}.txt`);
const news = ['themes', 'gz', 'etag', 'remove'];
for (const [name, caps, route] of [['new', news, 'POST /api/v1/remove'], ['earlier', news.slice(0, 3), 'DELETE /edit'], ['old', null, 'DELETE /edit']]) {
  test(`${name} firmware: files are removed with ${route}`, async () => {
    const m = await firmware(meter(plain), caps);
    m.files.set('/user/a b.txt', 'x');
    await flash.remove('/user/a b.txt');
    assert.equal(m.files.size, 0);
    assert.deepEqual(m.log, [route]);
    await assert.rejects(flash.remove('/user/a b.txt'), {kind: 'http', status: 400});
    await assert.rejects(flash.remove('/config.txt'), {kind: 'forbidden', status: 0});
    for (const status of [403, 423, 428]) { // older firmware, protected, header missing
      const {fetch} = globalThis;
      globalThis.fetch = async () => new Response('Protected', {status});
      await assert.rejects(flash.send('/user/a.txt'), {kind: 'forbidden', status}).finally(() => { globalThis.fetch = fetch; });
    }
  });

  test(`${name} firmware: five copies stay, removed after the read-back`, async () => {
    const m = await firmware(meter(plain), caps);
    for (const path of [...five, '/backup/mine.txt']) m.files.set(path, 'old');
    let doc = await openConfig();
    for (let i = 0; i < 12; i++) {
      m.log.length = 0;
      doc.tree.inputs[1].name = 'Try_' + i;
      const result = await save(doc);
      assert.equal(result.state, 'saved');
      assert.ok(m.files.has(result.backup), 'the newest copy is gone');
      assert.equal(copies(m).length, 5);
      assert.deepEqual(removals(m), [route]);
      assert.ok(m.log.indexOf(route) > m.log.lastIndexOf('GET /config.txt'), 'removed before the read-back');
      ({doc} = result);
    }
    assert.ok(m.files.has('/backup/mine.txt'));
  });

  // What the intrusion protection does: the removal arrives and is answered,
  // then nothing else gets through.
  test(`${name} firmware: a cut right after the removal leaves the save alone`, async () => {
    for (const how of ['answered', 'lost']) {
      let cut = false;
      const m = await firmware(meter(plain, (path, method) => {
        if (cut) return 'drop';
        if (method !== 'DELETE' && path !== '/api/v1/remove') return;
        cut = true;
        return how === 'lost' ? 'lost' : undefined;
      }), caps);
      for (const path of ['/backup/config-20190101000000-00000000.txt', ...five]) m.files.set(path, 'old');
      const doc = await openConfig();
      doc.tree.inputs[1].name = 'Grid_L1';
      const result = await save(doc);
      assert.equal(result.state, 'saved');
      assert.equal(m.config, doc.print());
      assert.equal(m.writes, 1);
      assert.equal(removals(m).length, how === 'lost' ? 1 : 2, 'stops at the first request that gets no answer');
      assert.equal(copies(m).length, 6);
      cut = false; // the block ends, but every removal cuts again
      let next = result.doc;
      for (let i = 0; i < 4; i++) {
        next.tree.inputs[1].name = 'Again_' + i;
        const again = await save(next);
        assert.equal(again.state, 'saved');
        next = again.doc;
        cut = false;
      }
      assert.ok(copies(m).length <= 6, 'copies pile up');
    }
  });
}

test('no copy is removed before the new configuration is confirmed', async () => {
  for (const fault of [(p, method, m) => isConfig(p) ? 'drop' : undefined, p => isConfig(p) ? refuse(400)() : undefined,
    (p, method, m) => { if (p === '/config.txt' && m.writes) m.config = '{}'; }]) {
    const m = await firmware(meter(plain, fault), news);
    for (const path of five) m.files.set(path, 'old');
    const doc = await openConfig();
    doc.tree.inputs[1].name = 'Grid_L1';
    assert.notEqual((await quick(() => save(doc))).state, 'saved');
    assert.deepEqual(removals(m), []);
    assert.ok(five.every(path => m.files.has(path)));
  }
});

test('a copy the meter will not remove does not keep the others', async () => {
  const m = meter(plain), {fetch} = globalThis;
  globalThis.fetch = (url, init) => String(url).includes('/remove') && String(url).includes('00000001') ?
    (m.log.push('POST /api/v1/remove'), Promise.resolve(new Response('Unsafe SD delete', {status: 409}))) : fetch(url, init);
  await firmware(m, news);
  for (const path of five) m.files.set(path, 'old');
  let doc = await openConfig();
  for (let i = 0; i < 8; i++) {
    doc.tree.inputs[1].name = 'Try_' + i;
    const result = await save(doc);
    assert.equal(result.state, 'saved');
    ({doc} = result);
  }
  assert.ok(copies(m).length <= 6, `${copies(m).length} copies`);
  assert.ok(m.files.has(five[0]));
});

test('configurations that can not be edited safely are refused', async () => {
  for (const [bad, why] of [['{"inputs":[', /JSON/], ['[]', /settings object/], ['{"inputs":[{"channel":3}]}', /channel/],
    ['{"device":{},"device":{}}', /twice/], ['{"device":{"name":"M\uFFFDter"}}', /UTF-8/], ['{"outputs":{}}', /unexpected/]]) {
    meter(bad);
    await assert.rejects(openConfig(), e => e.kind === 'damaged' && why.test(e.message), bad);
  }
  meter('');
  assert.equal(await openConfig(), null);
});

// ---- Scripts ----

function scripts(node, found = []) {
  if (Array.isArray(node)) node.forEach(x => scripts(x, found));
  else if (node && typeof node === 'object') for (const [name, x] of Object.entries(node)) name === 'script' ? found.push(x) : scripts(x, found);
  return found;
}
let seed = 7;
const random = n => (seed = seed * 48271 % 2147483647) % n;
const pick = list => list[random(list.length)];
function generate(depth = 0) {
  const parts = [];
  for (let i = 0, n = 1 + random(4); i < n; i++) {
    if (i) parts.push(pick([...'+-*/<>']));
    else if (!random(6)) parts.push('-');
    parts.push(depth < 3 && !random(4) ? `(${generate(depth + 1)})` : pick([() => '@' + random(15), () => '#' + pick(['0', '1.50', '-2', '.5', '007', '1e3', '3.']),
      () => '!' + pick(['', '+', '-']) + 'Grid_net', () => '~0'])());
    if (!random(6)) parts.push('|');
  }
  return parts.join('');
}

test('every captured and generated script prints back byte for byte', () => {
  const all = configs.flatMap(([, c]) => scripts(c));
  assert.ok(all.length > 300);
  for (const s of all) assert.equal(script.print(script.parse(s).tokens), s);
  for (let i = 0; i < 3000; i++) {
    const s = generate(), {tokens} = script.parse(s);
    assert.equal(script.print(tokens), s);
    const errors = script.check(tokens, {integrators: [{name: 'Grid_net'}]}).filter(p => p.level === 'error' && !/numbers in one/.test(p.text));
    assert.deepEqual(errors, [], s);
  }
});

test('a script the editor can not model stays in the file untouched', async () => {
  const odd = ['@1+@2=junk', ' @1 + @2', '@1+#0x1F', '@', '#', '5', '@1\u00d7@2', [{oper: 'input', value: 1}]];
  for (const s of odd) assert.equal(script.parse(s).tokens, null, text(s));
  const m = meter(JSON.stringify({device: {}, inputs: [], outputs: odd.map((s, i) => ({name: 'o' + i, units: 'Watts', script: s}))}));
  const doc = await openConfig();
  assert.deepEqual(model.problems(doc, model.support()), []);
  doc.tree.outputs[0].name = 'Renamed';
  doc.tree.outputs.reverse();
  assert.equal((await save(doc)).state, 'saved');
  assert.deepEqual(JSON.parse(m.config).outputs.map(o => o.script), odd.toReversed());
});

test('the result matches what the meter reports for the same reading', () => {
  let compared = 0;
  for (const name of ['mains-72', 'three-wye', 'three-direct', 'main-73']) {
    const config = body(name, '/config.txt'), status = body(name, '/status?inputs&outputs');
    const frame = {legacy: true, meta: {in: status.inputs.map(i => ({ch: i.channel, t: 'Vrms' in i ? 'V' : 'P', n: config.inputs[i.channel].name})), out: []},
      in: status.inputs.map(i => [i.channel, i.Vrms ?? i.Watts, i.Hz, undefined, i.Pf])};
    const {inputs} = readings(frame, seen(config));
    const read = script.channels(inputs, n => ({vt: config.inputs[n].vchan ?? 0, scale: phases.voltageScale(config.inputs[n])}));
    for (const [i, o] of (config.outputs ?? []).entries()) {
      const {units: unit, value} = status.outputs[i], mine = script.evaluate(script.parse(o.script).tokens, unit, read);
      assert.ok(Math.abs(mine - value) <= Math.max(0.06, 0.02 * Math.abs(value)), `${o.name}: ${mine} instead of ${value}`);
      compared++;
    }
  }
  assert.ok(compared >= 8);
});

test('evaluation follows the meter: left to right, abs on the last value, division by zero', () => {
  const read = n => ({main: [120, 100, -50, 25][n], second: [60, 125, 50, 25][n], volts: 120, hz: 60});
  const run = (s, unit = 'Watts') => script.evaluate(script.parse(s).tokens, unit, read);
  for (const [s, want] of [['#2+#3*#4', 20], ['#2+(#3*#4)', 14], ['@1+@2|', 150], ['(@1+@2)|', 50], ['-@1', -100], ['@1/#0', 0], ['@2>#0', 0], ['@1<#30+@3', 55], ['@1-(@3-(@2))', 25]]) assert.equal(run(s), want, s);
  assert.equal(run('@1', 'VA'), 125);
  assert.equal(run('@1', 'VAR'), 75);
  assert.equal(run('@1', 'PF'), 0.8);
  assert.equal(run('@1', 'Amps'), 125 / 120);
  assert.equal(run('@1', 'Hz'), 60);
  assert.equal(run('!Grid+@1'), null);
  assert.equal(script.evaluate(script.parse('@1').tokens, 'Watts', () => ({main: null})), null);
});

test('errors name the problem and where it is', () => {
  const errors = (s, more) => script.check(script.parse(s).tokens, {inputs: [], ...more}).filter(p => p.level === 'error').map(p => p.at);
  for (const [s, at] of [['', 0], ['@1@2', 1], ['@1+', 1], ['@1+*@2', 2], ['*@1', 0], ['()', 1], ['(@1', 0], ['@1)', 1], ['@1(@2)', 1], ['@1+(@2-)', 5], ['|@1', 0], ['@15', 0], ['!none', 0], ['~32', 0], ['@1+#1e39', 2], ['#-4e38', 0], ['#1e-50', 0]]) {
    assert.ok(errors(s).includes(at), `${s}: ${errors(s)}`);
  }
  assert.deepEqual(errors('~31+#3.4e38'), []);
  assert.ok(errors('(((((((((@1)))))))))').includes(8));
  assert.ok(errors(Array(32).fill('#1').join('+')).length);
});

test('typing builds the script the keys say', () => {
  const type = (...keys) => script.print(keys.reduce((s, k) => typeof k === 'number' ? script.insert(s, script.make.input(k)) : script.press(s, k), {tokens: [], at: 0}).tokens);
  assert.equal(type(1, 2, 3), '@1+@2+@3');
  assert.equal(type(1, '-', '/', '1', '0', '.', '5'), '@1/#10.5');
  assert.equal(type(1, '*', '5', 'sign', 'back', '3'), '@1*#3');
  assert.equal(type(1, '+', 2, 'left', 'left', 'back', 'right', 'end', '|'), '+@2|');
  assert.equal(type(1, '3', '.', '5', '|', '2'), '@1+#3.5|+#2');
  assert.equal(type('(', 1, '+', 2, ')', '<', '0', '7'), '(@1+@2)<#7');
});

// ---- Phases ----

test('inference follows the table for every reference, shift and scale', () => {
  const {infer} = phases, next = (p, n) => 'ABC'[('ABC'.indexOf(p) + n) % 3];
  for (const svc of ['three']) for (const P of 'ABC') {
    const vt = {type: 'VT', phase_tag: P}, at = (vphase, vmult) => infer(svc, {vphase, vmult}, vt);
    for (const turn of [-360, 0, 360]) for (const off of [-12, 0, 12]) {
      for (const [shift, step] of [[0, 0], [120, 1], [240, 2], [180, 0], [300, 1], [60, 2]]) {
        assert.equal(at(shift + turn + off), next(P, step), `${P} ${shift}`);
        assert.equal(at(shift + turn + off, 1.732), [330, 90, 210].includes(shift) ? 'never' : 'unknown');
      }
      for (const [shift, step] of [[330, 0], [90, 1], [210, 2]]) {
        const pair = {AB: 'AB', BC: 'BC', CA: 'CA'}[next(P, step) + next(P, step + 1)];
        assert.equal(at(shift + turn + off, 1.732), pair);
        assert.equal(at(shift + turn + off, 1), 'unknown');
      }
      assert.equal(at(15 + turn), 'unknown');
    }
    assert.equal(at(0, 1.5), 'unknown');
  }
  for (const P of 'AB') {
    const vt = {type: 'VT', phase_tag: P}, other = P === 'A' ? 'B' : 'A';
    for (const [ct, want] of [[{}, P], [{vphase: 180}, other], [{vphase: -170}, other], [{vphase: 90}, 'unknown'], [{double: true}, 'AB'], [{double: true, vphase: 180}, 'AB'], [{vmult: 2}, 'unknown'],
      [{reverse: true}, P], [{phase_tag: 'AB', vphase: 77}, 'AB']]) assert.equal(infer('split', ct, vt), want);
  }
  // Delta: a clamp can be on one line or on one load, so only the owner knows.
  for (const P of ['A', 'AB', 'CA']) for (const vphase of [0, 120, 240, 90]) for (const vmult of [1, 1.732]) assert.equal(infer('three_delta', {vphase, vmult}, {type: 'VT', phase_tag: P}), 'unknown');
  assert.equal(infer('three_delta', {phase_tag: 'BC'}, {type: 'VT'}), 'BC');
  assert.equal(infer('split', {}, {type: 'VT'}), 'unknown');
  assert.equal(infer(undefined, {}, {type: 'VT', phase_tag: 'A'}), 'none');
  assert.equal(infer('single', {}, {type: 'VT'}), 'A');
});

const A = {type: 'VT', channel: 0, name: 'V', phase_tag: 'A'};
const applied = (svc, ct, vt = A) => ({...ct, ...wiring(svc, ct, vt).settings});

test('#87 M1: a half turn is never undone or added behind the owner\'s back', () => {
  for (const ct of [
    {phase_tag: 'B', reverse: true}, // the second main of a split service
    {phase_tag: 'B', vphase: 180}, {phase_tag: 'B', vphase: -180}, {phase_tag: 'B', vmult: -1},
    {phase_tag: 'A', vphase: 180}, {phase_tag: 'A', reverse: true}, {phase_tag: 'B'}, {phase_tag: 'AB', double: true, reverse: true}]) {
    const w = wiring('split', ct, A);
    assert.ok(w.line && !w.settings, JSON.stringify(ct));
  }
  assert.equal(wiring('split', {phase_tag: 'B', reverse: true}, A).flipped, false);
  assert.equal(wiring('split', {phase_tag: 'B'}, A).flipped, true);
  for (const [ct, assist, svc = 'split'] of [[{phase_tag: 'B'}, null], [{phase_tag: 'B', vphase: 180}, 'shift'], [{phase_tag: 'B', reverse: true}, 'reverse'], [{vphase: 300}, 'shift', 'three'], [{vphase: 120}, null, 'three']]) assert.equal(wiring(svc, ct, A).assist, assist);
  assert.equal(wiring('three', {phase_tag: 'A', vphase: 180}, A).settings, undefined);
  // Moving a CT to another line keeps the sign it was given.
  for (const [ct, vphase] of [[{phase_tag: 'B'}, 120], [{phase_tag: 'B', vphase: 180}, -60], [{phase_tag: 'C', vphase: 300}, 60], [{phase_tag: 'B', reverse: true, vphase: 240}, 120], [{phase_tag: 'C', vphase: 120}, 240]]) {
    const next = applied('three', ct);
    assert.equal(next.vphase, vphase, JSON.stringify(ct));
    assert.equal(next.reverse, ct.reverse);
  }
});

test('#87 L3: settings that mean the same are not "corrected"', () => {
  for (const ct of [{phase_tag: 'B', vphase: -240}, {phase_tag: 'B', vphase: 118}, {phase_tag: 'CA', vphase: 210, vmult: 1.73}, {phase_tag: 'CA', vphase: -150, vmult: 1.732}, {phase_tag: 'BC', vphase: 90, vmult: 0.866, double: true}]) {
    assert.equal(wiring('three', ct, A).settings, undefined, JSON.stringify(ct));
  }
  assert.equal(wiring('split', {phase_tag: 'AB', vmult: 2}, A).settings, undefined);
  assert.deepEqual(wiring('three', {phase_tag: 'CA', vphase: 210}, A).settings, {vphase: 210, vmult: 1.732, double: false});
  assert.deepEqual(wiring('split', {phase_tag: 'A', double: true}, A).settings, {vphase: 0, vmult: 1, double: false});
});

test('whatever is suggested fits, and is not suggested again', () => {
  for (const svc of ['single', 'split', 'three', 'three_delta']) for (const P of phases.refs(svc)) for (const phase_tag of phases.tags(svc)) {
    for (let vphase = -360; vphase <= 360; vphase += 30) for (const vmult of [1, -1, 1.732, 2, 3]) for (const reverse of [true, false]) for (const double of [true, false]) {
      const ct = {phase_tag, vphase, vmult, reverse, double}, vt = {...A, phase_tag: P};
      const first = wiring(svc, ct, vt), next = applied(svc, ct, vt), w = wiring(svc, next, vt);
      // Nothing to offer: a delta line, or a 240 V load at an odd voltage.
      const open = svc === 'three_delta' ? phase_tag.length === 1 : svc === 'split' && phase_tag === 'AB' && ![1, 2].includes(Math.abs(vmult * (double ? 2 : 1)));
      if (open) { assert.ok(!first.line && !w.settings && !first.both, JSON.stringify(ct)); continue; }
      assert.ok(w.line && !w.settings, JSON.stringify({svc, P, ct, next}));
      // On one or two lines a half turn can mean the sign or the other line,
      // and the table has no reversed row for line-to-line references.
      const read = turn => phases.infer(svc, {...next, vmult: Math.abs(next.vmult), vphase: next.vphase + turn, phase_tag: undefined}, vt);
      if (svc === 'three') assert.ok(read(0) === phase_tag || (phase_tag.length === 2 && read(180) === phase_tag), JSON.stringify(next));
    }
  }
});

test('advice stops where the wiring is not known', () => {
  const say = (svc, ct, vt = A) => explain(svc, ct, vt, phases.services[svc]);
  // Both conductors through one CT, or two CTs combined: no Double needed.
  const pair = wiring('split', {phase_tag: 'AB'}, A);
  assert.ok(pair.both && pair.line && !pair.settings);
  assert.equal(phases.suggestion('split', {phase_tag: 'AB'}, A), null);
  assert.match(say('split', {phase_tag: 'AB'}), /both wires .* or if two CTs .* Double/);
  assert.doesNotMatch(say('split', {phase_tag: 'AB'}), /do not fit|wrong/);
  // Delta with a reference between two lines, or of unknown wiring.
  const AB = {...A, phase_tag: 'AB'};
  assert.ok(wiring('three_delta', {phase_tag: 'AB'}, AB).line);
  assert.deepEqual(wiring('three_delta', {phase_tag: 'BC'}, AB).settings, {vphase: 120, vmult: 1, double: false});
  for (const [ct, vt] of [[{phase_tag: 'AB'}, A], [{phase_tag: 'BC', vphase: 90, vmult: 1.732}, A], [{phase_tag: 'B'}, AB], [{}, A], [{phase_tag: 'AB'}, {type: 'VT', name: 'V'}]]) {
    assert.equal(wiring('three_delta', ct, vt).settings, undefined);
    assert.equal(phases.suggestion('three_delta', ct, vt), null);
    assert.match(say('three_delta', ct, vt), /not known whether these settings fit/);
  }
  assert.match(say('split', {phase_tag: 'B'}, {type: 'VT', name: 'V'}), /Set the phase of that voltage input/);
});

test('a 240 V load needs a shift of 0° or 180°, doubled or not', () => {
  const say = ct => explain('split', ct, A, ['L1', 'L2']);
  for (const more of [{}, {reverse: true}, {double: true}, {vmult: 2}, {vmult: 1.732}]) for (const vphase of [90, 120, -120, 240, 30]) {
    const ct = {phase_tag: 'AB', vphase, ...more}, w = wiring('split', ct, A);
    assert.ok(!w.both && !w.line, JSON.stringify(ct)); // so nothing offers Double alone
    assert.match(say(ct), /only 0° and 180° fit/);
    assert.doesNotMatch(say(ct), /is right|one line|Double/);
    // The first fix changes the shift and nothing else.
    assert.deepEqual(w.settings, {vphase: 0, vmult: more.vmult ?? 1, double: Boolean(more.double)});
    assert.equal(wiring('split', {...ct, ...w.settings}, A).settings, undefined);
  }
  for (const vphase of [0, 180, -180, 10]) {
    assert.ok(wiring('split', {phase_tag: 'AB', vphase}, A).both);
    assert.equal(phases.suggestion('split', {phase_tag: 'AB', vphase}, A), null);
  }
  for (const vphase of [90, 120, 240]) for (const reverse of [false, true]) {
    assert.deepEqual(phases.suggestion('split', {phase_tag: 'AB', vphase, reverse}, A), {vphase: 0, vmult: 1, double: false});
  }
});

test('two half turns are said to cancel, one is said to be needed only if it is', () => {
  const say = (svc, ct) => explain(svc, ct, A, phases.services[svc]);
  for (const [svc, ct] of [['single', {vphase: 180, reverse: true}], ['split', {phase_tag: 'A', vphase: 180, reverse: true}], ['three', {phase_tag: 'A', vphase: 180, reverse: true}],
    ['three', {phase_tag: 'B', vphase: 300, reverse: true}], ['split', {phase_tag: 'A', vmult: -1, reverse: true}]]) {
    assert.match(say(svc, ct), /cancel each other out/, JSON.stringify(ct));
    assert.doesNotMatch(say(svc, ct), /needs/);
  }
  assert.match(say('split', {phase_tag: 'B', reverse: true}), /Reverse supplies the half turn that this phase needs/);
  assert.doesNotMatch(say('split', {phase_tag: 'B', vphase: 180, reverse: true}), /needs|cancel/);
});

test('the sentence says phase, reference and shift', () => {
  const say = (ct, svc = 'split', names = ['L1', 'L2']) => explain(svc, ct, A, names);
  assert.equal(say({vphase: 180}), 'This CT is on L2 and uses the L1 reference with a 180° shift.');
  assert.match(say({vphase: 120}, 'three', ['A', 'B', 'C']), /on B and uses the A reference with a \+120° shift/);
  assert.equal(direct('split', {phase_tag: 'B'}, [A, {type: 'VT', channel: 4, phase_tag: 'B'}]).channel, 4);
  assert.equal(direct('three', {phase_tag: 'B', vchan: 0}, [A, {type: 'VT', channel: 4, phase_tag: 'B'}]).channel, 4);
});

// ---- Rules ----

test('older firmware does not get a shift it would replace with 0', async () => {
  for (const [info, ok] of [[{caps: []}, false], [{fw: '02_08_03', caps: []}, false], [{fw: '26_12_00', caps: []}, true], [{fw: '27_01_00', caps: []}, true], [{caps: ['phases']}, true]]) {
    meter(plain);
    const doc = await openConfig();
    doc.tree.inputs[1].vphase = 120;
    assert.equal(model.problems(doc, model.support(info), doc.tree.device.burden).length, ok ? 0 : 1);
  }
});

test('the preview predicts scale and sign, or says that it can not', () => {
  const saved = {type: 'CT', turns: 1000}, to = (more, from = saved) => model.preview({}, from, {...from, ...more}, 20, -100);
  assert.deepEqual(to({turns: 2000}), {value: 200});
  assert.deepEqual(to({reverse: true}), {value: 100});
  const signed = {...saved, signed: true};
  assert.deepEqual(to({}, signed), {value: -100});
  assert.deepEqual(to({reverse: true}, signed), {value: 100});
  assert.deepEqual(to({reverse: true, vphase: 180}, signed), {value: -100});
  assert.deepEqual(to({double: true}, signed), {value: -200});
  assert.deepEqual(to({signed: true}), {value: 100, sign: true});
  assert.ok(to({vphase: 120}).reason && to({vchan: 4}).reason);
});

test('renames, removals and reordering are told apart', async () => {
  meter(plain);
  const doc = await openConfig(), {tree} = doc;
  assert.deepEqual([model.changes(doc), model.entities(doc)], [[], []]);
  tree.outputs.push(tree.outputs.shift());
  assert.deepEqual(model.changes(doc).map(c => c.what), ['New order']);
  assert.deepEqual(model.entities(doc), []);
  tree.outputs.at(-1).name = 'Frequency';
  tree.inputs[1].name = 'Grid_L1';
  tree.outputs.shift();
assert.deepEqual(model.entities(doc).map(e => [e.what, e.from, e.to]), [['label', 'Main_Phase_1', 'Grid_L1'], ['renamed', 'iottawatt_1_Hz', 'Frequency'], ['removed', 'Phase_1_Amps', undefined]]);
  assert.deepEqual(model.users(tree, 1).filter(u => u.kind === 'output').map(u => u.name), ['Phase_1_VA', 'Total_Amps', 'Total_Power']);
});

test('Home Assistant: channel and unit identify an input, the name an output', async () => {
  const after = async change => {
    meter(plain);
    const doc = await openConfig();
    change(doc.tree, name => doc.tree.outputs.findIndex(o => o.name === name));
    return model.entities(doc).map(({what, ids, reload}) => [what, ids, Boolean(reload)]);
  };
  const main = ['sensor.main_phase_1', 'sensor.main_phase_1_wh'], total = ['sensor.total_power', 'sensor.total_power_wh'];
  assert.deepEqual(await after(t => { t.inputs[1].name = 'Grid'; }), [['label', main, false]]);
  assert.deepEqual(await after(t => { t.inputs[0].name = 'Mains_V'; }), [['label', ['sensor.input_0'], false]]);
  assert.deepEqual(await after(t => model.changeType(t.inputs[1], 'VT')), [['type', main, true]]);
  assert.deepEqual(await after(t => { t.inputs[1] = null; }), [['removed', main, false]]);
  assert.deepEqual(await after((t, at) => { t.outputs[at('Total_Power')].name = 'Sum'; }), [['renamed', total, false]]);
  assert.deepEqual(await after((t, at) => { t.outputs[at('Phase_1_VA')].name = 'Apparent'; }), [['renamed', ['sensor.phase_1_va'], false]]);
  assert.deepEqual(await after((t, at) => { t.outputs[at('Total_Power')].units = 'VA'; }), [['unit', total.slice(1), true]]);
  // The same name exists again, so its sensor goes on.
  assert.deepEqual(await after((t, at) => { const [old] = t.outputs.splice(at('Total_Power'), 1); t.outputs.push({...old, script: '@1'}); }), []);
  assert.deepEqual(await after(t => { t.inputs[1] = {...t.inputs[1], cal: 1}; }), []);
});

test('a flat price is edited, everything else in ui stays', async () => {
  const start = ui => { meter(JSON.stringify({device: {}, inputs: [], outputs: [], ...(ui !== undefined && {ui})})); return openConfig(); };
  const price = {rate: 0.1432, currency: 'USD', credit: undefined};
  const what = doc => model.changes(doc).map(c => [c.what, c.from, c.to]);
  let doc = await start();
  model.setTariff(doc, price);
  assert.deepEqual(doc.tree.ui, {tariff: {rate: 0.1432, currency: 'USD'}});
  assert.deepEqual(what(doc), [['Price per kWh', 'not set', '0.1432'], ['Currency', 'not set', 'USD']]);
  assert.deepEqual(model.problems(doc, model.support()), []);
  model.setTariff(doc, {...price, rate: undefined});
  assert.equal(doc.print(), doc.text, 'no trace of a price that was typed and removed');
  // Unknown keys at both levels, with and without a price.
  doc = await start({future: 1, t: {other: {x: 1}}, tariff: {rate: 0.2, currency: 'EUR', export: 0.05, plan: 'A'}});
  model.setTariff(doc, {rate: 0.3, currency: 'EUR', credit: 0});
  assert.deepEqual(doc.tree.ui, {future: 1, t: {other: {x: 1}}, tariff: {rate: 0.3, currency: 'EUR', export: 0, plan: 'A'}});
  const saved = await save(doc);
  assert.equal(saved.state, 'saved');
  assert.deepEqual(saved.doc.base.ui, doc.tree.ui);
  model.setTariff(doc, {...price, rate: undefined});
  assert.deepEqual(doc.tree.ui, {future: 1, t: {other: {x: 1}}, tariff: {plan: 'A'}});
  // Periods, parts and other forms are not flat: never touched, never judged.
  for (const ui of ['x', null, [], {tariff: 0.2}, {tariff: {periods: [{from: 0, rate: 0.1}], currency: 'USD'}}, {tariff: {rate: 0.2, currency: 'USD', weekend: {rate: 0.1}}},
    {tariff: {peak: 0.3, offpeak: 0.1}}, {tariff: {rate: '0.2', currency: 'USD'}}]) {
    doc = await start(ui);
    assert.ok(!model.flat(doc.base), JSON.stringify(ui));
    model.setTariff(doc, price);
    assert.equal(doc.print(), doc.text);
    assert.deepEqual([model.changes(doc), model.problems(doc, model.support())], [[], []]);
  }
  for (const wrong of [{rate: NaN}, {rate: -1}, {rate: Infinity}, {currency: undefined}, {currency: 'usd'}, {credit: NaN}, {credit: -0.1}]) {
    doc = await start({});
    model.setTariff(doc, {...price, ...wrong});
    assert.equal(model.problems(doc, model.support()).length, 1, JSON.stringify(wrong));
  }
});

// ---- Device: time servers, interval, roaming, pages from the card ----

test('the interval is what the firmware makes of it', () => {
  // timeSynchInterval in setConfig.cpp
  for (const [stored, used] of [[undefined, 3600], [0, 3600], ['0', 3600], [null, 3600], ['x', 3600], [1, 300], [-5, 300], [300, 300], [450.9, 450], ['900', 900], [86400, 86400], [90000, 86400]]) {
    assert.equal(extras.interval(stored), used, `${stored}`);
  }
});

test('time servers, interval and switches are stored as the built-in UI stores them', async () => {
  const start = device => { meter(JSON.stringify({device: {name: 'Meter1', future: {x: 1}, ...device}, inputs: [], outputs: []})); return openConfig(); };
  const what = doc => model.changes(doc).map(c => [c.what, c.from, c.to]);
  let doc = await start();
  extras.setServers(doc, ' 192.0.2.1, pool.example.org ');
  extras.setInterval(doc, 7.5);
  extras.setFlag(doc, 'roam', true);
  extras.setFlag(doc, 'sdwebui', true);
  assert.deepEqual(doc.tree.device, {name: 'Meter1', future: {x: 1}, ntp: '192.0.2.1, pool.example.org', ntpinterval: 450, roam: true, sdwebui: true});
  assert.deepEqual(what(doc), [['Time servers', 'automatic', '192.0.2.1, pool.example.org'], ['Time sync interval', '60 minutes', '7.5 minutes'],
    ['Move to the strongest access point', 'off', 'on'], ['Built-in pages from the SD card', 'off', 'on']]);
  assert.deepEqual(model.problems(doc, model.support()), []);
  for (const undo of [() => extras.setServers(doc, ''), () => extras.setInterval(doc, undefined), () => extras.setFlag(doc, 'roam', false), () => extras.setFlag(doc, 'sdwebui', false)]) undo();
  assert.equal(doc.print(), doc.text, 'no trace of settings that were tried');
  // Other forms of the same value keep their bytes, and off is a missing key.
  const odd = {ntp: ' a.example ;b.example', ntpinterval: '600', roam: 1, sdwebui: 'true'};
  doc = await start(odd);
  extras.setServers(doc, 'x');
  extras.setServers(doc, 'a.example ;b.example');
  extras.setInterval(doc, 11);
  extras.setInterval(doc, 10);
  for (const name of ['roam', 'sdwebui']) { extras.setFlag(doc, name, false); assert.ok(!(name in doc.tree.device)); extras.setFlag(doc, name, true); }
  assert.equal(doc.print(), doc.text);
  assert.deepEqual(what(doc), []);
});

test('what the meter would skip or change is refused, what was there before is not', async () => {
  const count = async (change, device = {}) => { meter(JSON.stringify({device, inputs: [], outputs: []})); const doc = await openConfig(); change(doc); return model.problems(doc, model.support()).length; };
  for (const good of ['', 'time.example.org', '192.0.2.1 192.0.2.2;ntp_1', 'a,b,c', 'x'.repeat(79)]) assert.equal(await count(d => extras.setServers(d, good)), 0, good);
  for (const bad of ['a,b,c,d', 'http://a', 'a/b', '2001:db8::1', ',', 'x'.repeat(80), 'zeit.\u00e9']) assert.equal(await count(d => extras.setServers(d, bad)), 1, bad);
  for (const good of [5, 60, 1440, undefined, 5.5]) assert.equal(await count(d => extras.setInterval(d, good)), 0, `${good}`);
  for (const bad of [0, 4.9, 1441, -60, NaN]) assert.equal(await count(d => extras.setInterval(d, bad)), 1, `${bad}`);
  // An old file with odd values can still be saved after another edit.
  assert.equal(await count(d => { d.tree.timezone = 1; }, {ntp: 'a,b,c,d,e', ntpinterval: 60}), 0);
});

test('burden values are read as the firmware does', () => {
  const rest = n => Array(15 - n).fill(24), of = (...lists) => { const {known, burdens} = model.burdensOf(...lists); return [known, burdens]; };
  assert.deepEqual(of([0, null, '20', 20.5, 'x', {}], [0, 33]), [6, [0, 0, 20, 20.5, 0, 0, ...rest(6)]]);
  assert.deepEqual(of([0, 20], [0, 33, 33]), [2, [0, 20, ...rest(2)]], 'a short list is not completed from the other');
  assert.deepEqual(of([], [0, 33]), [0, [0, ...rest(1)]]);
  // Missing or damaged in flash: the list in the configuration, else 24, never on input 0.
  for (const none of [null, undefined, {}]) assert.deepEqual([of(none, [0, '33']), of(none, undefined)], [[2, [0, 33, ...rest(2)]], [0, [0, ...rest(1)]]]);
});

test('a save corrects a burden list that is not the one of the meter', async () => {
  const flash = [0, ...Array(14).fill(20)], guess = [0, ...Array(14).fill(24)];
  const stored = (burden, ...lists) => (async () => {
    const list = lists.length ? lists[0] : flash;
    const tree = JSON.parse(text(body('mains-72', '/config.txt')));
    if (burden === undefined) delete tree.device.burden; else tree.device.burden = burden;
    const m = meter(JSON.stringify(tree)), doc = await openConfig(), stale = model.staleBurdens(doc, list);
    doc.tree.device.name = 'Meter2';
    model.correctBurdens(doc, list);
    assert.deepEqual(model.changes(doc).filter(c => /burden/i.test(c.what)), []);
    assert.equal((await save(doc)).state, 'saved');
    return [stale, JSON.parse(m.config).device.burden];
  })();
  assert.deepEqual(await stored(guess), [true, flash]);
  assert.deepEqual(await stored(flash), [false, flash]);
  assert.deepEqual(await stored(undefined), [false, undefined], 'not added');
  assert.deepEqual(await stored(flash.map(String)), [false, flash.map(String)], 'the same values, so the text stays');
  for (const none of [null, undefined]) assert.deepEqual(await stored(guess, none), [false, guess], 'nothing known better');
});

test('a blank card gets its first configuration, and only one', async () => {
  const m = meter(''), doc = await startConfig(first('Meter1'));
  assert.equal(m.writes, 0);
  assert.deepEqual(model.problems(doc, model.support()), []);
  const result = await save(doc);
  assert.equal(result.state, 'saved');
  assert.equal(m.files.size, 0, 'there was nothing to copy');
  const {inputs, outputs, device, format} = JSON.parse(m.config);
  assert.deepEqual([inputs.length, inputs[0], outputs, device.name, format], [15, {channel: 0, name: 'Input_0', type: 'VT', model: 'generic', phase: 2, cal: 10}, [], 'Meter1', 2]);
  await assert.rejects(startConfig(first()), {kind: 'conflict'});
  // Someone else was faster.
  const late = meter(''), mine = await startConfig(first());
  late.config = '{}';
  assert.equal((await save(mine)).state, 'conflict');
  assert.equal(late.config, '{}');
});

test('under the old name the page says that its own address stops working', () => {
  const {hostname} = location;
  for (const [host, stops] of [['meter1.local', true], ['METER1', true], ['meter1.lan', true], ['192.0.2.72', false], ['other.local', false], ['meter10.local', false]]) {
    location.hostname = host;
    assert.equal(/stops working/.test(says('Meter2', 'Meter1', true)), stops, host);
    assert.equal(/Until then the meter stays at/.test(says('Meter2', 'Meter1', false)), stops, `${host}, older firmware`);
  }
  location.hostname = hostname;
});

test('a restart is sent once, and believed only if the meter ran for less time', async () => {
  const run = async (answer, follow) => {
    const sent = [];
    let asked = 0;
    globalThis.fetch = async (url, {headers}) => {
      const {pathname, search} = new URL(url);
      sent.push(pathname + search);
      assert.equal(headers['X-IotaWatt-Request'], '1');
      return answer(pathname, asked += pathname === '/status');
    };
    const {state} = await quick(() => restart(follow));
    assert.equal(sent.filter(x => x === '/command?restart').length, 1);
    return [state, asked];
  };
  const up = runseconds => Response.json({stats: {runseconds}}), gone = () => { throw new TypeError('network'); };
  assert.deepEqual(await run((path, n) => path === '/command' ? new Response('ok') : n < 3 ? gone() : up(0)), ['back', 3]);
  assert.deepEqual(await run((path, n) => path === '/command' ? gone() : up(0)), ['back', 1], 'the answer got lost');
  assert.deepEqual(await run((path, n) => path === '/command' ? new Response('ok') : new Response('', {status: 401})), ['back', 1]);
  // A lost command and a 401 say nothing, until the meter was away in between.
  const locked = () => new Response('', {status: 401});
  assert.deepEqual(await run(path => path === '/command' ? gone() : locked()), ['same', 3]);
  assert.deepEqual(await run((path, n) => path === '/command' || n === 1 ? gone() : locked()), ['back', 2]);
  // From an address that ends with the restart nobody waits for an answer.
  assert.deepEqual(await run(path => path === '/command' ? new Response('ok') : gone(), false), ['sent', 0]);
  assert.deepEqual(await run(path => path === '/command' ? new Response('no', {status: 401}) : up(0), false), ['refused', 0]);
  assert.deepEqual(await run(path => path === '/command' ? new Response('ok') : up(5000)), ['same', 3]);
  assert.deepEqual(await run(path => path === '/command' ? new Response('no', {status: 401}) : up(0)), ['refused', 0]);
  assert.deepEqual(await run(path => path === '/command' ? new Response('ok') : gone()), ['silent', 36]);
});

// ---- Burden resistors ----

// Setup's state around an open document, as setup.js keeps it.
async function bench(config = plain, fault) {
  const m = meter(config, fault), doc = await openConfig(), fitted = [0, ...Array(14).fill(20)];
  m.files.set(BURDEN, JSON.stringify(fitted));
  return {m, s: {doc, tables, fitted, burdens: [...fitted], problems: [], inputs: undefined}};
}
const issues = s => [...model.problems(s.doc, {turn: 360}, s.burdens), ...board.burdenProblems(s)].map(p => [p.at, p.text]);

test('a damaged burden list can be stored again without changing any values', async () => {
  const {s, m} = await bench();
  m.files.set(BURDEN, '[0,2');
  Object.assign(s, {known: 15, damaged: true});
  assert.equal(board.plan(s), undefined);
  assert.deepEqual(issues(s), []);
  s.checkedBurdens = true;
  assert.deepEqual(board.burdenChanges(s).map(c => [c.from, c.to]), [['damaged', 'stored again']]);
  const result = await save(s.doc, board.plan(s));
  assert.equal(result.state, 'saved');
  assert.deepEqual(JSON.parse(m.loaded), s.burdens);
  Object.assign(s, model.storedBurdens(s));
  assert.ok(!s.damaged && !s.checkedBurdens && !board.plan(s));
  assert.deepEqual(s.flash, s.burdens);
});

test('an edit cannot promote assumed burdens without checking every input', async () => {
  const {s} = await bench();
  s.flash = [0, 20];
  Object.assign(s, model.burdensOf(s.flash));
  s.fitted = [...s.burdens];
  assert.deepEqual(issues(s), []);
  assert.equal(board.plan(s), undefined);
  board.setBurden(s, 1, 21);
  assert.ok(issues(s).some(([at]) => at === 'burden'));
  assert.equal(board.plan(s), undefined);
  s.checkedBurdens = true;
  board.setBurden(s, 1, 20);
  assert.deepEqual(issues(s), []);
  assert.deepEqual(board.burdenChanges(s).map(c => [c.what, c.from, c.to]),
    Array.from({length: 13}, (_, i) => [`Input ${i + 2}`, '24 Ω, assumed', '24 Ω']));
  assert.deepEqual(s.doc.tree.device.burden, board.plan(s).now);
  assert.equal(model.storedBurdens(s).known, 15);
});

test('a refused save never puts assumed burdens in flash', async () => {
  for (const flash of [null, undefined, [0, 20]]) {
    const {m, s} = await bench(plain, path => isConfig(path) ? refuse(400)() : undefined);
    Object.assign(s, model.burdensOf(flash), {flash, damaged: flash === undefined, checkedBurdens: true});
    s.fitted = [...s.burdens];
    if (flash === null) m.files.delete(BURDEN);
    else m.files.set(BURDEN, flash ? JSON.stringify(flash) : '[0,2');
    board.setBurden(s, 1, 21);
    const result = await save(s.doc, board.plan(s));
    assert.deepEqual([result.state, result.burden], ['unchanged', flash ? undefined : 'left']);
    assert.deepEqual(JSON.parse(m.files.get(BURDEN)), flash ?? s.burdens);
    assert.equal(m.log.filter(line => line === 'POST ' + BURDEN).length, flash ? 2 : 1);
  }
});

test('a list left in flash by a failed save is replaced, also by the old values', async () => {
  let sent = 0, dead = true;
  const {m, s} = await bench(plain, (path, method) => dead && (isConfig(path) || path === BURDEN && method === 'POST' && sent++) ? new Response('Busy', {status: 503}) : undefined);
  board.setBurden(s, 1, 24);
  const failed = await quick(() => save(s.doc, board.plan(s)));
  assert.deepEqual([failed.state, failed.burden, JSON.parse(m.files.get(BURDEN))[1]], ['unchanged', 'left', 24]);
  s.owed = model.owes(s, failed);
  dead = false;
  board.setBurden(s, 1, 20);
  s.doc.tree.inputs[1].name = 'Other';
  assert.equal(board.burdenChanges(s).length, 1);
  assert.equal((await save(s.doc, board.plan(s))).state, 'saved');
  assert.deepEqual([JSON.parse(m.loaded)[1], JSON.parse(m.config).device.burden[1]], [20, 20]);
  Object.assign(s, model.storedBurdens(s));
  assert.equal(board.plan(s), undefined);
});

test('discarding after a failed save keeps a change that puts the old list back', async () => {
  const {s} = await bench(), was = [...s.fitted], left = was.with ? was.with(1, 24) : [was[0], 24, ...was.slice(2)];
  assert.equal(board.before(s), undefined);
  s.owed = true;
  assert.deepEqual(board.before(s), was);
  // What a load finds then.
  Object.assign(s, {touch() {}, owed: false, flash: left, fitted: [...left], burdens: [...left]});
  board.putBack(s, was);
  assert.deepEqual([board.plan(s).now, s.doc.tree.device.burden, board.burdenChanges(s).length], [was, was, 1]);
  // Nothing to do if another page has put them back already.
  Object.assign(s, {owed: false, flash: [...was]});
  board.putBack(s, was);
  assert.ok(!s.owed);
});

test('negative zero is not a burden change', async () => {
  const {s} = await bench();
  board.setBurden(s, 0, -0);
  assert.deepEqual(board.burdenChanges(s), []);
});

test('a burden changes the calibration that depends on it, and trying one leaves no trace', async () => {
  const {s} = await bench(), {tree, base} = s.doc;
  board.setBurden(s, 1, 25);
  assert.equal(tree.inputs[1].cal, 160); // 4000 turns
  assert.deepEqual(tree.device.burden, [0, 25, ...Array(13).fill(20)]);
  assert.deepEqual(board.burdenChanges(s).map(c => [c.what, c.from, c.to]), [['Input 1', '20 Ω', '25 Ω']]);
  assert.deepEqual(issues(s), []);
  // On the way to another number, and back.
  for (const step of [undefined, NaN, 0, 0.5, 2, 20]) board.setBurden(s, 1, step);
  assert.equal(s.doc.print(), s.doc.text);
  assert.equal(board.plan(s), undefined);
  assert.deepEqual(base.inputs[1], tree.inputs[1]);
});

test('a burden that does not fit its input is refused', async () => {
  const {s} = await bench(), {tree} = s.doc;
  for (const [value, text] of [[NaN, /Write decimals/], [-1, /0 or more/], [Infinity, /0 or more/], [undefined, /burden of input 1/]]) {
    board.setBurden(s, 1, value);
    assert.match(issues(s).find(([at]) => at === 'burden')[1], text);
  }
  // Without a resistor the turns mean nothing, and the old factor would be wrong.
  board.setBurden(s, 1, 0);
  assert.deepEqual(issues(s), [[1, 'Enter a calibration above 0.']]);
  model.useModel(tree.inputs[1], tables.CT.find(m => m.model === 'SCT013-050'), 0);
  assert.deepEqual(issues(s), []);
  // And the other way around.
  s.fitted[1] = 0;
  board.setBurden(s, 1, 20);
  assert.ok(issues(s).some(([at, text]) => at === 1 && /has a burden now/.test(text)));
  model.useModel(tree.inputs[1], tables.CT.find(m => m.model === 'SCT013-000'), 20);
  assert.deepEqual(issues(s), []);
});

test('a CT restored beside a different burden cannot keep its old factor', async () => {
  const {s} = await bench(), x = s.doc.tree.inputs[1], old = s.doc.base.inputs[1];
  board.setBurden(s, 1, 0);
  model.restore(x, old);
  const zero = issues(s);
  board.setBurden(s, 1, 24);
  model.restore(x, old);
  assert.deepEqual([zero, issues(s)].map(list => list.some(([at]) => at === 1)), [true, true]);
});

test('turns the built-in UI left on an input without a burden do not block other changes', async () => {
  const {s} = await bench(), x = s.doc.tree.inputs[1];
  s.fitted[1] = s.burdens[1] = 0;
  x.name = 'Other';
  assert.deepEqual(issues(s), []);
  x.turns = 100;
  assert.ok(issues(s).some(([at]) => at === 1));
});

test('typing the old turns again uses the new burden', async () => {
  const {s} = await bench(), x = s.doc.tree.inputs[1];
  board.setBurden(s, 1, 24);
  model.setTurns(x, 4000, 24, s.doc.base.inputs[1], 20);
  assert.equal(x.cal, 166.7);
});

test('burdens must fit a meter float', async () => {
  const {s} = await bench();
  assert.deepEqual([1e39, 1e-46].map(value => {
    board.setBurden(s, 4, value);
    return issues(s).some(([at]) => at === 'burden');
  }), [true, true]);
});

test('review shows the stored burden even below a hundredth of an ohm', async () => {
  const {s} = await bench();
  for (const value of [24.125, 0.004]) {
    board.setBurden(s, 4, value);
    assert.equal(board.burdenChanges(s)[0].to, `${board.plan(s).now[4]} Ω`);
  }
});

test('turns far from the usual are allowed with a warning, but not for models from the list', () => {
  const warn = (turns, burden, name = 'generic') => Boolean(board.turnsWarning({type: 'CT', model: name, turns}, burden));
  for (const [turns, burden, odd] of [[100, 20, false], [99, 20, true], [18000, 20, false], [18001, 20, true], [2000, 24, false], [2000, 2.4, false], [2000, 0.24, true]]) assert.equal(warn(turns, burden), odd, `${turns} ${burden}`);
  assert.equal(warn(40000, 20, 'ECS120-2000'), false);
});

test('new burden values are in place before the meter loads the configuration', async () => {
  const {m, s} = await bench();
  board.setBurden(s, 1, 24);
  const result = await save(s.doc, board.plan(s));
  assert.equal(result.state, 'saved');
  assert.deepEqual(JSON.parse(m.loaded), s.burdens);
  const at = what => m.log.indexOf(what);
  assert.ok(at('POST ' + BURDEN) < at('GET ' + BURDEN) && at('GET ' + BURDEN) < at('POST /config+1.txt'));
  // The configuration can say the new value already. The meter must still load it.
  const same = await bench(plain.replace('"burden":[0,20,', '"burden":[0,24,'));
  same.s.burdens[1] = 24;
  assert.notEqual(same.s.doc.text, plain);
  assert.equal((await save(same.s.doc, board.plan(same.s))).state, 'saved');
  assert.deepEqual([same.m.writes, same.m.loaded], [1, JSON.stringify(same.s.burdens)]);
  assert.deepEqual(JSON.parse(same.m.config), JSON.parse(same.s.doc.text));
});

test('a second page can replace the burden between verification and loading', async () => {
  for (const reply of [undefined, 'lost']) {
    const {m, s} = await bench(plain, (path, method, meter) => {
      if (isConfig(path)) {
        meter.files.set(BURDEN, '[0,33]');
        return reply;
      }
    });
    board.setBurden(s, 1, 24);
    const result = await quick(() => save(s.doc, board.plan(s)));
    assert.equal(m.loaded, '[0,33]');
    assert.equal(m.files.get(BURDEN), m.loaded);
    assert.deepEqual([result.state, result.step, result.stored], ['different', 'burden', [0, 33]]);
  }
});

test('a failed save never puts the old burden over another page’s values', async () => {
  let reads = 0;
  const {m, s} = await bench(plain, (path, method, meter) => {
    if (path === BURDEN && method === 'GET' && !reads++) meter.files.set(BURDEN, '[0,33]');
  });
  board.setBurden(s, 1, 24);
  const result = await save(s.doc, board.plan(s));
  assert.equal(result.state, 'unchanged');
  assert.equal(m.writes, 0);
  assert.equal(m.files.get(BURDEN), '[0,33]');
  assert.equal(m.log.filter(line => line === 'POST ' + BURDEN).length, 1);
});

test('a missing final burden read is checked again without another write', async () => {
  let offline = true;
  const {m, s} = await bench(plain, (path, method, meter) => {
    if (offline && path === BURDEN && meter.writes) return 'drop';
  });
  board.setBurden(s, 1, 24);
  const result = await save(s.doc, board.plan(s));
  assert.equal(result.state, 'unknown');
  offline = false;
  assert.equal((await result.again()).state, 'saved');
  assert.equal(m.writes, 1);
  assert.equal(m.log.filter(line => line === 'POST ' + BURDEN).length, 1);
});

test('if the configuration does not follow, the old burden values go back', async () => {
  const isBurden = p => p === BURDEN;
  const once = refusal => { let sent = 0; return (p, method) => isBurden(p) && method === 'POST' && !sent++ ? refusal : undefined; };
  const cases = [ // fault, state, step, burden flag, stored values are the old ones
    [once(new Response('no', {status: 401})), 'unchanged', 'burden', undefined, true],
    [once('drop'), 'unchanged', 'burden', undefined, true],
    [once('lost'), 'saved', undefined, undefined, false],
    [p => p.startsWith('/backup/') ? 'drop' : undefined, 'unchanged', 'backup', undefined, true],
    [p => isConfig(p) ? refuse(400, 'Invalid settings file')() : undefined, 'unchanged', 'save', undefined, true],
    [p => isConfig(p) ? 'drop' : undefined, 'unchanged', 'save', undefined, true],
    [p => isConfig(p) ? 'lost' : undefined, 'saved', 'save', undefined, false],
    // It can't be put back either: say so.
    [(p, method, m) => isConfig(p) ? refuse(400)() : isBurden(p) && method === 'POST' && m.log.includes('POST /config+1.txt') ? 'drop' : undefined, 'unchanged', 'save', 'left', false],
    // Someone else's configuration loaded the new values. The old ones go back,
    // but the meter runs on the new ones until it restarts.
    [(p, method, m) => { if (isConfig(p)) { m.config = '{}'; return 'drop'; } }, 'different', 'save', 'loaded', true],
    [(p, method, m) => { if (isBurden(p) && method === 'GET' && m.config === plain) m.config = '{}'; }, 'conflict', undefined, 'loaded', true],
    // The same, but the old ones can't be stored.
    [(p, method, m) => { if (isBurden(p) && m.config === '{}' && method === 'POST') return 'drop'; if (isConfig(p)) { m.config = '{}'; return 'drop'; } }, 'different', 'save', 'new', false],
    // The other page stored burden values of its own. Those stay.
    [(p, method, m) => { if (isConfig(p)) { m.config = '{}'; m.files.set(BURDEN, '[0,33]'); return 'drop'; } }, 'different', 'save', undefined, false],
    // The other page saved the same values first. They belong to its configuration.
    [(p, method, m) => { if (isConfig(p)) m.config = plain.replace('"burden":[0,20,', '"burden":[0,24,'); }, 'conflict', 'save', undefined, false],
  ];
  for (const [i, [fault, state, step, flag, old]] of cases.entries()) {
    const {m, s} = await bench(plain, fault), was = JSON.stringify(s.fitted);
    board.setBurden(s, 1, 24);
    const result = await quick(() => save(s.doc, board.plan(s)));
    assert.deepEqual([result.state, result.step, result.burden], [state, step, flag], `case ${i}`);
    assert.equal(m.files.get(BURDEN) === was, old, `case ${i}: ${m.files.get(BURDEN)}`);
    if (!['different', 'conflict'].includes(state)) assert.equal(m.config === plain, state !== 'saved', `case ${i}`);
  }
  // Nothing is touched if someone else saved first.
  const {m, s} = await bench();
  board.setBurden(s, 1, 24);
  m.config = '{}';
  assert.equal((await save(s.doc, board.plan(s))).state, 'conflict');
  assert.ok(!m.log.includes('POST ' + BURDEN));
});

// ---- Calibration ----

test('readings count once they are steady. No voltage and no answer are told apart', () => {
  const g = calibrate.gauge();
  assert.equal(g.state, 'waiting');
  for (let i = 0; i < 7; i++) g.add(120, 10);
  assert.ok(!g.steady);
  g.add(120.6, 10);
  assert.equal(g.state, 'steady');
  assert.ok(Math.abs(g.mean - 12.0075) < 1e-9);
  g.add(125, 10); // a jump
  assert.equal(g.state, 'waiting');
  for (let i = 0; i < 12; i++) g.add(125, 10);
  assert.equal(g.mean, 12.5);
  for (let i = 0; i < 4; i++) g.add(-1, 10);
  assert.equal(g.state, 'steady');
  for (const odd of [-1, undefined]) g.add(odd, 10);
  assert.equal(g.state, 'failed');
  g.add(120, 10);
  assert.equal(g.state, 'waiting');
  g.add(0, 10);
  assert.deepEqual([g.state, g.count, g.steady], ['silent', 0, false]);
  g.add(120, 10);
  assert.equal(g.state, 'waiting');
});

test('empty voltage answers are not samples of zero volts', () => {
  const g = calibrate.gauge();
  for (const value of [null, '', ' ']) g.add(value, 10);
  assert.equal(g.count, 0);
});

test('old readings do not count, whether the meter was away or the page was', () => {
  let now = 0;
  const g = calibrate.gauge(() => now), fill = n => { for (let i = 0; i < n; i++) { now += 1000; g.add(120, 10); } };
  fill(8);
  now += 10000;
  assert.ok(g.steady, 'one lost answer is no outage');
  now += 1;
  assert.deepEqual([g.steady, g.count, g.mean, g.state], [false, 0, NaN, 'waiting']);
  fill(7);
  assert.ok(!g.steady, 'it starts over');
  fill(1);
  assert.ok(g.steady);
  now += 60000;
  g.add(120, 10);
  assert.equal(g.count, 1, 'also if nobody looked in between');
});

test('the factor comes from both readings, and a strange one needs a second look', () => {
  const {solve} = calibrate, mean = 122.4 / 10.64;
  assert.deepEqual(solve(121, mean, {listed: 10.79, stored: 10.64}), {factor: 10.52});
  assert.deepEqual([solve(undefined, mean), solve(121, NaN)], [{}, {}]);
  for (const bad of [NaN, 0, -120, 49.9, 601, 1210]) assert.ok(solve(bad, mean).reason, `${bad}`);
  assert.match(solve(NaN, mean).reason, /Write decimals/);
  assert.match(solve(120, 0.3).reason, /would need a factor of 400/);
  assert.match(solve(240, mean, {listed: 10.79}).odd, /93 % more than usual for this model\. About double/);
  assert.match(solve(61, mean, {stored: 10.64}).odd, /50 % less than before\. About double or half/);
  assert.match(solve(100, mean, {listed: 10.79}).odd, /^This is 19 % less than usual for this model\. Check/);
  assert.equal(solve(240, mean, {}).odd, undefined, 'nothing to compare a new generic transformer with');
});

test('typed factors far from the usual are pointed out in the review', async () => {
  const warn = async (cal, name) => { const {s} = await bench(), vt = s.doc.tree.inputs[0]; vt.cal = cal; if (name) vt.model = name; return calibrate.calibrationWarnings(s).length; };
  for (const [cal, count] of [[10.64, 0], ['10.64', 0], [10.5, 0], [12.3, 0], [12.5, 1], [21, 1], [4, 1], [301, 1]]) assert.equal(await warn(cal), count, `${cal}`);
  assert.equal(await warn(20.5, 'generic240V'), 0);
  assert.equal(await warn(20, 'generic'), 0);
});

test('the effect on every reading and output is what the meter would then report', async () => {
  const {s} = await bench(), {tree} = s.doc, status = body('mains-72', '/status?inputs&outputs');
  const frame = {legacy: true, meta: {in: status.inputs.map(i => ({ch: i.channel, t: 'Vrms' in i ? 'V' : 'P', n: tree.inputs[i.channel].name})), out: []}, in: status.inputs.map(i => [i.channel, i.Vrms ?? i.Watts, i.Hz, undefined, i.Pf])};
  assert.deepEqual(effects(s), [], 'nothing read yet');
  ({inputs: s.inputs} = readings(frame, seen(s.doc.base)));
  assert.deepEqual(effects(s), []);
  const digits = text => Number(text.replace(/[^\d.-]/g, '')), get = name => { const row = effects(s).find(r => r.name === name); return row && digits(row.to) / digits(row.from); };
  const near = (a, b) => assert.ok(Math.abs(a - b) < 0.01, `${a} instead of ${b}`);
  tree.inputs[0].cal = 10.64 * 1.1; // power follows, current does not
  for (const name of ['Input_0', 'Main_Phase_1', 'Main_Phase_2', 'Total_Power', 'Phase_1_VA']) near(get(name), 1.1);
  assert.equal(get('Phase_1_Amps'), undefined);
  assert.equal(get('iottawatt_1_Hz'), undefined);
  board.setBurden(s, 1, 40); // half the amps per volt
  near(get('Main_Phase_1'), 0.55);
  near(get('Phase_1_Amps'), 0.5);
  near(get('Main_Phase_2'), 1.1);
  tree.inputs[0].cal = s.doc.base.inputs[0].cal;
  near(get('Main_Phase_1'), 0.5);
  assert.equal(get('Main_Phase_2'), undefined);
  // Reverse on the voltage input: signed CTs change their sign, the rest does not.
  board.setBurden(s, 1, 20);
  for (const t of [tree, s.doc.base]) Object.assign(t.inputs[1], {signed: true}), delete t.inputs[2].signed;
  assert.deepEqual(effects(s), []);
  tree.inputs[0].reverse = !s.doc.base.inputs[0].reverse;
  const flipped = name => { const row = effects(s).find(r => r.name === name); return row && [row.from, row.to].map(text => Number(text.replace('−', '-').replace(/[^\d.-]/g, ''))); };
  const [from, to] = flipped('Main_Phase_1');
  assert.ok(from > 0 && to === -from, `${from} to ${to}`);
  for (const name of ['Input_0', 'Main_Phase_2', 'Phase_1_VA', 'Phase_1_Amps']) assert.equal(flipped(name), undefined, name);
  assert.ok(flipped('Total_Power')[1] < flipped('Total_Power')[0]);
  tree.inputs[0].cal = 10.64 * 2;
  assert.ok(Math.abs(flipped('Main_Phase_1')[1] + 2 * from) <= 1);
});

test('earlier factors come from the copies on the card', async () => {
  const {m, s} = await bench();
  for (const [day, cal] of [[1, 9], [2, 11], [3, 11], [4, 10.64], [5, 12], [6, 13]]) m.files.set(`/backup/config-2026010${day}000000-0000000${day}.txt`, plain.replace('"cal":10.64', `"cal":${cal}`));
  m.files.set('/backup/config-20260107000000-00000007.txt', '{broken');
  m.files.set('/backup/mine.txt', 'x');
  const {fetch} = globalThis;
  globalThis.fetch = (url, init) => { const path = new URL(url).pathname; return path.startsWith('/backup/') ? Promise.resolve(new Response(m.files.get(path))) : fetch(url, init); };
  assert.equal(s.doc.base.inputs[0].cal, 10.64);
  assert.deepEqual((await calibrate.earlier(0)).map(f => [f.cal, f.until.toISOString().slice(0, 10)]), [[13, '2026-01-06'], [12, '2026-01-05'], [10.64, '2026-01-04'], [11, '2026-01-03']]);
  assert.deepEqual(await calibrate.earlier(1), [], 'a CT has none');
  assert.deepEqual(calibrate.replaced(s.doc.base, {inputs: [{type: 'VT', name: 'V', cal: 12}]}), [{channel: 0, name: 'V', cal: 10.64, now: 12}]);
});

// What setConfig.cpp does with each number: turns uint16_t, the rest float.
test('numbers the meter would cut, wrap or replace are refused', async () => {
  const count = async (change, burden) => {
    meter(plain);
    const doc = await openConfig();
    change(doc.tree, doc.base);
    return model.problems(doc, model.support({fw: '26_12_00'}), burden ?? doc.tree.device.burden).length;
  };
  const input = (name, value, burden) => count(t => { t.inputs[1][name] = value; }, burden);
  for (const [name, bad, good] of [['turns', [0, -1, 0.5, 1000.5, 65536, 70000, NaN, undefined, Infinity], [1, 65535]], ['phase', [91, NaN, -90.5], [90, -90, undefined]],
    ['vphase', [361, NaN, Infinity], [360, -360, undefined]], ['vmult', [0, NaN, Infinity, 1e39, 3e38, 1e-50], [-1, 1.732, undefined]], ['vchan', [1, 2, 14, 15, -1, 0.5], [0]]]) {
    for (const value of bad) assert.equal(await input(name, value), 1, `${name} ${value}`);
    for (const value of good) assert.equal(await input(name, value), 0, `${name} ${value}`);
  }
  const free = Array(15).fill(0); // no burden: the calibration counts
  for (const value of [0, -5, NaN, 1e39, 1e-50, undefined]) assert.equal(await count(t => { delete t.inputs[1].turns; t.inputs[1].cal = value; }, free), 1, `cal ${value}`);
  for (const value of [-12.25, 14.25, 5.1, NaN, undefined]) assert.equal(await count(t => { t.timezone = value; }), 1, `timezone ${value}`);
  for (const value of [-3.5, 5.75, 14]) assert.equal(await count(t => { t.timezone = value; }), 0, `timezone ${value}`);
  // Clearing the turns is an error, typing them again is no change.
  await count((t, base) => {
    const x = t.inputs[1], old = base.inputs[1];
    model.setTurns(x, NaN, 20, {...old, turns: undefined});
    assert.ok(Number.isNaN(x.turns), 'text is kept until it is corrected');
    model.setTurns(x, undefined, 20, old);
    assert.equal(x.turns, undefined);
    model.setTurns(x, 4000, 20, old);
    assert.deepEqual(x, old);
  });
});

test('names of integrators are taken too', async () => {
  meter(JSON.stringify({device: {}, inputs: [], outputs: [{name: 'A1', units: 'Watts', script: '#1'}], integrators: [{name: 'Net', script: '#1'}]}));
  const doc = await openConfig();
  doc.tree.outputs[0].name = 'net';
  assert.equal(model.problems(doc, model.support()).length, 1);
});

test('the clock keeps an offset, a stored rule and a zone name', async () => {
  const rule = '{"adj":30, "utc":false,"begin":{"month":10,"weekday":1,"instance":1,"time":120},"end":{"month":4,"weekday":1,"instance":1,"time":120},"x":1}';
  meter(`{"device":{"tz":"Etc/Own"},"timezone":10.5,"dstrule":${rule}}`);
  const doc = await openConfig(), {tree} = doc;
  assert.equal(zones.zoneOf(tree), undefined);
  zones.useRule(tree, 'Europe', doc.rule);
  zones.useRule(tree, 'own', doc.rule);
  assert.equal(zones.ruleOf(tree), 'own');
  assert.ok(doc.print().includes(rule), 'the stored rule, byte for byte');
  meter('{"device":{"tz":"UTC"},"timezone":0}');
  const other = await openConfig();
  zones.useZone(other.tree, 'Atlantic/Reykjavik');
  assert.deepEqual(model.changes(other).map(c => [c.what, c.from, c.to]), [['Time zone', 'UTC', 'Iceland']]);
});

// ---- A save that outlives the page ----

test('the outcome of a save reaches whichever page is open, once', async () => {
  const result = (state, more) => ({state, ...more}), base = {device: {name: 'A'}};
  let end, renewed = 0;
  const start = () => session.launch(() => new Promise(done => { end = done; }), () => { renewed++; });
  const finish = async value => { const run = start(); end(value); await run; };
  const draft = {doc: {base}, tables: 1};
  session.remember(draft);
  // Left while it ran, never came back in time: unknown is kept.
  const run = start();
  assert.ok(session.busy());
  assert.equal(start(), run, 'a second save does not start');
  end(result('unknown', {again() {}}));
  await run;
  assert.equal(session.recall().settling.state, 'unknown');
  assert.equal(session.recall().doc, draft.doc);
  const heard = [];
  let leave = session.attach(r => heard.push(r.state));
  assert.deepEqual(heard, ['unknown']);
  leave();
  session.attach(r => heard.push(r.state))();
  assert.deepEqual(heard, ['unknown'], 'told twice');
  // Settled while away: nothing stays locked and the new document counts.
  const doc = {base: {device: {name: 'B'}}};
  await finish(result('saved', {doc}));
  assert.equal(session.recall().settling, undefined);
  assert.equal(session.recall().doc, doc);
  let news;
  leave = session.attach(r => { news = r; });
  assert.ok(news.renamed);
  // Opened again while the next one runs.
  leave();
  const again = start();
  leave = session.attach(r => heard.push(r.state));
  end(result('unchanged'));
  await again;
  assert.deepEqual(heard, ['unknown', 'unchanged']);
  assert.equal(renewed, 2, 'the page rereads names unless nothing changed');
  leave();
  // A save that throws does not block the next one.
  await session.launch(async () => { throw new Error('unexpected'); });
  assert.ok(!session.busy());
  assert.equal(session.recall().settling.state, 'unknown');
  // The meter refused the login: no document comes back.
  const last = start();
  session.forget();
  end(result('saved', {doc}));
  await last;
  assert.equal(session.recall(), undefined);
});

test('forget() makes a reader fetch the names again, with a new version', async () => {
  let name = 'Old', during;
  globalThis.fetch = async url => {
    const {pathname, search} = new URL(url);
    if (pathname === '/status') { during?.(); during = undefined; return Response.json(search === '?device' ? {device: {name: 'M'}} : {inputs: [{channel: 0, Vrms: 120, Hz: 60}], outputs: []}); }
    return Response.json({series: [{name}]});
  };
  const read = reader({live: false, name: 'M'});
  const first = await read();
  name = 'New';
  assert.equal((await read()).cfg, first.cfg);
  assert.equal((await read()).meta.in[0].n, 'Old');
  // Even if a read was under way.
  during = read.forget;
  const next = await read();
  assert.equal(next.meta.in[0].n, 'New');
  assert.notEqual(next.cfg, first.cfg);
});

test('a change made elsewhere reaches a reader: another tab at once, another computer within a minute', async () => {
  const {now} = Date, {fetch} = globalThis;
  let list = [{name: 'Old'}, {name: 'Sum'}], time = 1e12, status = 200, log = [], heard = new Set();
  globalThis.fetch = async url => {
    const {pathname, search} = new URL(url);
    log.push(pathname + search);
    if (pathname === '/status') return Response.json(search === '?device' ? {device: {name: 'M'}} : {inputs: [{channel: 0, Vrms: 120, Hz: 60}], outputs: [{name: 'Sum', units: 'Watts', value: 1}]});
    return status === 200 ? Response.json({series: list}) : new Response('', {status});
  };
  Date.now = () => time;
  const store = new Map();
  globalThis.localStorage = {getItem: k => store.get(k) ?? null, setItem: (k, v) => store.set(k, v)};
  globalThis.addEventListener = (type, fn) => { if (type === 'storage') heard.add(fn); };
  globalThis.removeEventListener = (type, fn) => { heard.delete(fn); };
  const say = (name, newValue) => heard.forEach(fn => fn(Object.fromEntries([['key', name], ['newValue', newValue]])));
  const poll = ['/status?inputs&outputs'], both = [...poll, '/query?show=series'];
  try {
    reader({live: false, name: 'M'});
    const read = reader({live: false, name: 'M'});
    assert.equal(heard.size, 1, 'an earlier reader still listens');
    const step = async (later, requests, name) => {
      time += later;
      log = [];
      const frame = await read();
      assert.deepEqual(log, requests);
      assert.equal(frame.meta.in[0].n, name);
      return frame.cfg;
    };
    const first = await step(0, both, 'Old');
    list = [{name: 'New'}, {name: 'Sum'}];
    assert.equal(await step(59000, poll, 'Old'), first);
    // Found: the readings of this poll are used, with no request more.
    const next = await step(1000, both, 'New');
    assert.notEqual(next, first, 'derived names and history belong to the old one');
    // Unchanged, a short or empty list, no answer: nothing starts over.
    assert.equal(await step(61000, both, 'New'), next);
    for (const odd of [[], [{name: 'New'}], [{}, {name: 'Sum'}], undefined]) {
      list = odd;
      assert.equal(await step(61000, both, 'New'), next);
    }
    for (status of [500, 503, 404]) assert.equal(await step(61000, both, 'New'), next);
    // A refused login must stop the page from asking, not wait a minute.
    for (const [code, kind] of [[401, 'auth'], [403, 'forbidden'], [423, 'forbidden'], [428, 'forbidden']]) {
      status = code;
      time += 61000;
      await assert.rejects(read(), {kind});
    }
    // Another tab saved. The meter still answers with the old name, then loads the file.
    status = 200;
    list = [{name: 'New'}, {name: 'Sum'}];
    await step(61000, both, 'New');
    say('theme', 'light');
    say('sf.round', null);
    assert.equal(await step(1000, poll, 'New'), next);
    say('sf.round', ' 5');
    const early = await step(1000, ['/status?device', ...both], 'New');
    assert.notEqual(early, next);
    list = [{name: 'Newer'}, {name: 'Sum'}];
    await step(2000, poll, 'New');
    assert.notEqual(await step(5000, both, 'Newer'), early);
    await step(59000, poll, 'Newer');
    // And this one tells the others.
    read.forget();
    assert.match(store.get('sf.round'), /^ \d+$/);
    // Storage can be switched off.
    globalThis.localStorage = {get getItem() { throw Error('denied'); }, get setItem() { throw Error('denied'); }};
    say('sf.round', ' 6');
    read.forget();
    await step(0, ['/status?device', ...both], 'Newer');
  } finally {
    Date.now = now;
    globalThis.fetch = fetch;
    delete globalThis.localStorage;
    delete globalThis.addEventListener;
    delete globalThis.removeEventListener;
  }
});

test('typed numbers: a comma can be a decimal point, but not before three digits', () => {
  for (const [raw, value] of [['', undefined], ['  ', undefined], ['0,15', .15], ['1,5', 1.5], ['1,50', 1.5], ['1,7321', 1.7321], ['2000,5', 2000.5], [',5', .5], ['5,', 5],
    ['1.732', 1.732], ['1.500', 1.5], ['1500', 1500], ['+3', 3], [' −120 ', -120], ['–3,5', -3.5], ['－2', -2], ['‑1', -1], ['−1e−3', -.001], ['007', 7]]) {
    assert.equal(parsed(raw), value, raw);
  }
  for (const raw of ['1,732', '10,125', '1,250', '0,150', '+1,500', '01,500', '-12,000', '−1,500', '1500,000', '1,500,000', '1,500.5', '1,5,5', '1.5.5', '1,500e3',
    '0x10', '0b10', '0o10', 'Infinity', 'NaN', '1 500', '1e', '-', ',', '.', 'abc', '1.5 A']) assert.ok(Number.isNaN(parsed(raw)), raw);
  for (const [raw, value] of [['', undefined], ['2000', 2000], [' +2000 ', 2000]]) assert.equal(parsed(raw, true), value, raw);
  for (const raw of ['2,000', '+2,000', '02,000', '2.000', '2000.0', '2,5', '-5', '2e3', '0x10']) assert.ok(Number.isNaN(parsed(raw, true)), raw);
});

test('a refused number says what to type, with the digits that were typed', () => {
  for (const [raw, whole, expected] of [['1,732', false, 'Write a decimal point: 1.732. Or write 1732 if you mean that.'], ['−1,500', false, 'Write a decimal point: -1.500. Or write -1500 if you mean that.'],
    ['0,150', false, 'Write a decimal point: 0.150.'], ['1,500,000', false, 'Write a decimal point, and no comma between thousands.'],
    ['2,000', true, 'Write the whole number without a point or comma: 2000.'], ['2.000', true, 'Write the whole number without a point or comma: 2000.'],
    ['1,5', false, undefined], ['', false, undefined], ['abc', false, undefined], ['2,5', true, undefined]]) assert.equal(hint(raw, whole), expected, raw);
});

test('every number that can be typed in Setup says how to write decimals', async () => {
  meter(plain);
  const doc = await openConfig(), {tree} = doc, ct = tree.inputs.find(x => x?.type === 'CT'), vt = tree.inputs.find(x => x?.type === 'VT');
  tree.timezone = vt.cal = ct.phase = ct.vphase = ct.vmult = ct.turns = NaN;
  model.setTariff(doc, {rate: NaN, currency: 'USD', credit: NaN});
  const found = model.problems(doc, {turn: 360}, tree.inputs.map(x => x?.type === 'CT' ? 24 : 0)).map(p => p.text);
  for (const what of [/UTC offset/, /the price as/, /export rate/, /calibration/, /sensor phase/i, /shift/, /multiplier/]) {
    assert.match(found.find(t => what.test(t)) ?? `no message for ${what}`, /Write decimals with a point\.$/);
  }
  assert.ok(found.includes('Enter the turns as a whole number from 1 to 65535.'));
});

test('time zones: the stored settings are recognised, and choosing one stores what the built-in UI stores', () => {
  for (const [, config] of configs) assert.equal(zones.zoneOf(typeof config === 'string' ? JSON.parse(config) : config)[0], 'America/New_York');
  for (const [id, , hours, rule] of zones.zones) {
    const tree = {dstrule: {own: 1}};
    zones.useZone(tree, id);
    assert.ok(isDeepStrictEqual(tree, {device: {tz: id}, timezone: hours, ...(rule && {dstrule: zones.rules[rule]})}));
    assert.equal(zones.zoneOf(tree)[0], id);
  }
});
