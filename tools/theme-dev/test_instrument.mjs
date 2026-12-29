import assert from 'node:assert/strict';
import test, {mock} from 'node:test';
import {order} from '../../themes/instrument/src/table.js';
import {blamed, conditions} from '../../themes/_kit/health.js';
import {createFeed} from '../../themes/instrument/src/feed.js';
import {follow} from '../../themes/instrument/src/logs.js';
import {follow as board} from '../../themes/board/src/logs.js';

const h = {heap: 31000, rssi: -52, tier: 0, pd: 0, log_age: 3, ntp: 1};
const flags = (change = {}, stats = {}, inputs = []) =>
  conditions({frame: {h: {...h, ...change}}, stats, model: {inputs}, device: {info: {}}}).map(flag => flag.id);

test('a healthy meter raises nothing, and an unread value is not a fault', () => {
  assert.deepEqual(flags(), []);
  assert.deepEqual(conditions({frame: {}, stats: null, model: {inputs: []}, device: {info: {}}}), []);
});

test('each fault is named', () => {
  assert.deepEqual(flags({log_age: 61}), ['log']);
  assert.deepEqual(flags({heap: 9000}), ['heap']);
  assert.deepEqual(flags({rssi: -75}), ['rssi']);
  assert.deepEqual(flags({}, {sd_ok: false}), ['sd']);
  assert.deepEqual(flags({}, {log_failed: true}), ['log']);
  assert.deepEqual(flags({}, {}, [{ch: 1, name: 'A', fault: 2}, {ch: 2, name: 'B', fault: 2}]), ['input']);
});

test('sorting keeps channel order for ties and missing readings last', () => {
  const rows = [[3, null], [2, 5], [1, 5], [4, -9]].map(([ch, value]) => ({ch, value}));
  const by = sort => order(rows, sort).map(row => row.ch);
  assert.deepEqual(by({by: 'watts', down: true}), [1, 2, 4, 3]);
  assert.deepEqual(by({by: 'watts', down: false}), [4, 1, 2, 3]);
});

test('the worst clock problem is named, once', () => {
  const up = {runseconds: 7200}, name = stats => conditions({frame: {}, stats, model: {inputs: []}, device: {info: {}}}).map(flag => flag.label);
  const all = {time_valid: false, log_ahead: true, time_conflict: true, rtc_ok: false, ntp_synced: false, log_age_s: 4000};
  assert.deepEqual(name({...up, ...all}), ['Clock not set']);
  assert.deepEqual(name({...up, ...all, time_valid: true}), ['Log ahead of clock']);
  assert.deepEqual(name({...up, time_conflict: true, rtc_ok: false}), ['Clock conflict']);
  assert.deepEqual(name({...up, rtc_ok: false, ntp_synced: false}), ['Clock chip fault']);
  assert.deepEqual(name({...up, ntp_synced: false}), ['Clock not synced']);
  assert.deepEqual(name({runseconds: 90, ntp_synced: false}), []);
  assert.deepEqual(name({...up, time_valid: true, ntp_synced: true, rtc_ok: true}), []);
});

test('an output is blamed on the faulted input it uses', () => {
  const inputs = [{ch: 1, name: 'A', fault: 2}, {ch: 2, name: 'B'}];
  assert.deepEqual(blamed({feeds: [1, 2]}, inputs), ['A']);
  assert.deepEqual(blamed({feeds: [2]}, inputs), []);
  assert.deepEqual(blamed({}, inputs), []);
});

// A meter without a network: answer(path) returns a body or a status code.
let answer;
const asked = [];
Object.assign(globalThis, {
  document: Object.assign(new EventTarget(), {hidden: false}),
  location: {origin: 'http://meter.test'},
  addEventListener() {}, removeEventListener() {},
  async fetch(url) {
    const path = decodeURIComponent(url.pathname + url.search), body = await answer(path);
    asked.push(path);
    return typeof body === 'number' ? new Response('Unavailable', {status: body}) : new Response(JSON.stringify(body));
  }
});
async function pass(seconds) {
  for (let i = 0; i < seconds * 2; i++) {
    mock.timers.tick(500);
    for (let n = 0; n < 6; n++) await new Promise(resolve => setImmediate(resolve));
  }
}
const start = (at, run) => async () => {
  asked.length = 0;
  mock.timers.enable({apis: ['setTimeout', 'setInterval', 'Date'], now: Date.parse(at)});
  try { await run(); } finally { mock.timers.reset(); }
};

test('status is retried, read again after a restart and kept fresh; a silent meter is stale', start('2026-01-10T17:00:00Z', async () => {
  let stats = 503, up = 1000, live = true;
  answer = path => path === '/api/v1/info' ? {api: 1, api_min: 1, caps: ['live', 'meta'], level: 'user'}
    : path.startsWith('/api/v1/live') ? live ? {t: Date.now() / 1000, up: up++, cfg: 'a', in: [], out: [], h: {}, ...path.includes('meta') && {meta: {in: [], out: []}}}
      : new Promise(resolve => setTimeout(resolve, 14000, 503))
    : path === '/status?stats' ? stats : {};
  const reads = () => asked.filter(path => path === '/status?stats').length;
  const labels = () => conditions(feed).map(flag => flag.label);
  const feed = createFeed(() => 2000);
  feed.start();
  await pass(4);
  assert.equal(feed.stats, null);
  await pass(20);
  assert.deepEqual(labels(), ['Status not read']);
  stats = {stats: {sd_ok: true}};
  await pass(60);
  assert.deepEqual(labels(), []);
  // A restart soon after a read. The first answer after it is a refusal.
  stats = 503;
  up = 1;
  await pass(4);
  assert.equal(feed.stats, null);
  stats = {stats: {sd_ok: false}};
  await pass(20);
  assert.deepEqual(labels(), ['SD card fault']);
  const before = reads();
  stats = {stats: {sd_ok: true, log_failed: true}};
  await pass(310);
  assert.equal(reads(), before + 1);
  assert.deepEqual(labels(), ['Logging stopped']);
  let told = 0;
  feed.watch(() => told++);
  live = false;
  await pass(12);
  assert.match(labels()[0], /^Stale since/);
  assert.ok(told);
  feed.stop();
  await pass(10); // Let the request in flight end. The queue is shared.
}));

// Local midnight on the meter is at 05:00 UTC, whatever zone the test runs in.
// Each test has its own day, because the kit spaces its requests by the clock.
const zone = -5 * 3600;
let midnight;
const rows = count => Array.from({length: count}, (_, i) => ({ch: i + 1, name: 'C' + (i + 1), value: 100, role: 'grid'}));
function meter(wh) {
  return path => {
    const query = new URLSearchParams(path.split('?')[1]), now = Math.floor(Date.now() / 1000);
    const ids = query.get('select').slice(1, -1).split(',').slice(2);
    const row = t => [t, t + zone, ...ids.map(() => wh)];
    if (query.get('group') !== 'all') {
      const step = parseInt(query.get('group')), first = Number(query.get('begin')), end = Number(query.get('end'));
      return {data: Array.from({length: Math.ceil((end - first) / step)}, (_, i) => row(first + i * step))};
    }
    const given = query.get('begin'), begin = given > 0 ? Number(given) : given === 'M' ? midnight - 10 * 86400 : now < midnight ? midnight - 86400 : midnight;
    const end = query.get('end') === 's' ? now - now % 5 : Number(query.get('end'));
    const data = end > begin ? [row(begin)] : [];
    return query.has('header') ? {range: [begin, end], data} : data;
  };
}
function open(count, day, inputs = rows(count)) {
  midnight = Date.parse(day + 'T05:00:00Z') / 1000;
  const log = follow({clock: () => Date.now() / 1000, version: 'v', inputs, selected: inputs.filter(row => !row.vt)});
  log.show = data => { log.data = data; };
  log.active(true);
  return log;
}

test('energy of yesterday is never shown as today', start('2026-01-11T04:57:00Z', async () => {
  answer = meter(5000);
  const log = open(1, '2026-01-11');
  await pass(20);
  assert.equal(log.data.today.kwh, 5);
  answer = () => 503;
  await pass(165);
  log.live(rows(1));
  assert.equal(log.data.today, null);
  assert.equal(log.data.month.kwh, 5);
  log.close();
}));

test('a day that has no record yet is zero so far', start('2026-01-12T04:58:00Z', async () => {
  answer = path => path.includes('begin=d') && Date.now() / 1000 >= midnight && Date.now() / 1000 < midnight + 30 ? [] : meter(5000)(path);
  const log = open(1, '2026-01-12');
  await pass(122);
  log.live(rows(1));
  await pass(10);
  assert.equal(log.data.today.kwh, 0);
  await pass(90);
  assert.equal(log.data.today.kwh, 5);
  log.close();
}));

test('channels read on both sides of midnight are not added up', start('2026-01-13T04:59:55Z', async () => {
  let first = true;
  answer = path => {
    // The first answer is still for the old day and arrives just before it ends.
    if (path.includes('begin=d') && first) {
      first = false;
      mock.timers.tick(11000);
      return {range: [midnight - 86400, midnight - 5], data: [[midnight - 86400, midnight - 86400 + zone, ...Array(6).fill(9000)]]};
    }
    return meter(5)(path);
  };
  const log = open(8, '2026-01-13');
  await pass(20);
  assert.equal(log.data.today, null);
  for (let i = 0; i < 9; i++) {
    log.live(rows(8));
    await pass(8);
  }
  assert.equal(log.data.today.kwh, 0.04);
  log.close();
}));

const queries = () => asked.filter(path => path.startsWith('/query')).length;
test('a refused query is not asked again', start('2026-01-14T17:00:00Z', async () => {
  answer = () => 400;
  const log = open(1, '2026-01-15');
  await pass(200);
  log.zoom(true);
  log.active(false);
  log.active(true);
  await pass(200);
  assert.equal(queries(), 1);
  assert.match(log.data.note, /refused/);
  log.close();
}));

test('coming back does not shorten a wait', start('2026-01-15T17:00:00Z', async () => {
  answer = () => 503;
  const log = open(1, '2026-01-16');
  await pass(10);
  assert.equal(queries(), 1);
  log.active(false);
  log.active(true);
  await pass(30);
  assert.equal(queries(), 1);
  await pass(40);
  assert.equal(queries(), 2);
  log.close();
}));

test('a faulted channel leaves a gap and no string of queries', start('2026-01-16T17:00:00Z', async () => {
  answer = path => {
    const reply = meter(100)(path);
    // The log has nothing for the last ten minutes.
    if (reply.data) reply.data = reply.data.filter(row => row[0] < Date.now() / 1000 - 700);
    return reply;
  };
  const log = open(1, '2026-01-17');
  log.zoom(true);
  await pass(20);
  const before = queries();
  for (let i = 0; i < 100; i++) {
    log.live([{...rows(1)[0], value: null}]);
    await pass(1);
  }
  assert.ok(queries() - before <= 1, `${queries() - before} queries`);
  assert.equal(log.data.total.at(-1).v, null);
  log.close();
}));

test('a meter with only a voltage input has a voltage trend and no energy', start('2026-01-17T17:00:00Z', async () => {
  answer = meter(120);
  const log = open(0, '2026-01-18', [{ch: 0, name: 'V', vt: true, value: 120}]);
  await pass(20);
  assert.ok(queries() && asked.every(path => path.includes(',V.volts]')), String(asked));
  assert.equal(log.data.trends.get(0)[0].v, 120);
  assert.deepEqual([log.data.note, log.data.today, log.data.total], ['', null, []]);
  log.close();
}));

test('history follows a new name even if cfg stays, and the start of the log', start('2026-01-18T17:00:00Z', async () => {
  let name = 'A', began = 1;
  answer = path => path === '/api/v1/info' ? {api: 1, api_min: 1, caps: ['live', 'meta'], level: 'user'}
    : path.startsWith('/api/v1/live') ? {t: Date.now() / 1000, up: 9, cfg: 'a', in: [[1, 5]], out: [], h: {}, meta: {in: [{ch: 1, n: name, t: 'CT'}], out: []}}
    : path === '/status?stats' ? {stats: {sd_ok: true}} : {datalogs: [['Current', Date.now()], ['History', began]].map(([id, at]) => Object.fromEntries([['id', id], ['firstkey', at]]))};
  const seen = new Set(), feed = createFeed(() => 2000);
  let resets = 0;
  feed.watch(reset => { if (reset) resets++; });
  feed.start();
  await pass(10);
  seen.add(feed.version());
  assert.equal(resets, 1);
  let closed = 0;
  const drawer = globalThis.sessionStorage = Object.create({setItem(id, value) { this[id] = value; }, removeItem(id) { delete this[id]; }});
  feed.log = {live() {}, close() { closed++; drawer.setItem('sf.history.x', 'rows'); }};
  await pass(310);
  seen.add(feed.version());
  assert.equal(seen.size, 1); // The Current log has moved on.
  assert.ok(feed.log && !closed);
  began = 2;
  await pass(310);
  seen.add(feed.version());
  assert.deepEqual([feed.log, closed, Object.keys(drawer)], [null, 1, []]); // Its rows are gone.
  delete globalThis.sessionStorage;
  feed.frame.meta.in[0].n = name = 'B';
  await pass(10);
  assert.equal(resets, 2);
  seen.add(feed.version());
  assert.equal(seen.size, 3);
  feed.stop();
  await pass(10);
}));

test('a log list that comes late does not cost the rows', start('2026-01-20T17:00:00Z', async () => {
  let late = true;
  answer = path => path === '/api/v1/info' ? {api: 1, api_min: 1, caps: ['live', 'meta'], level: 'user'}
    : path.startsWith('/api/v1/live') ? {t: Date.now() / 1000, up: 9, cfg: 'a', in: [[1, 5]], out: [], h: {}, meta: {in: [{ch: 1, n: 'A', t: 'CT'}], out: []}}
    : path.startsWith('/status?device') ? {} : late ? 503 : path === '/status?stats' ? {stats: {sd_ok: true}} : {datalogs: [Object.fromEntries([['id', 'History'], ['firstkey', 1]])]};
  const feed = createFeed(() => 2000);
  let closed = 0;
  feed.start();
  await pass(10);
  assert.ok(feed.frame && !feed.logs);
  feed.log = {live() {}, close() { closed++; }};
  late = false;
  await pass(310);
  assert.ok(feed.logs && feed.log && !closed);
  feed.stop();
  await pass(10);
}));

// Tasks without a question must not end a backoff: 0, 1, 3 and 7 minutes.
const volts = [{ch: 0, name: 'V', vt: true, value: 120}];
for (const [name, day, begin] of [
  ['Instrument', 14, () => open(0, '2026-02-15', volts)],
  ['Board', 15, () => {
    const log = board({clock: () => Date.now() / 1000, version: 'v', inputs: volts, selected: [], update(data) { log.data = data; }});
    log.data = null;
    return log;
  }]]) test(`${name} with only a voltage input asks a busy meter less and less often`, start(`2026-02-${day}T17:00:00Z`, async () => {
  answer = () => 503;
  const log = begin();
  log.active(true);
  for (let i = 0; i < 14 * 6; i++) {
    log.live(volts);
    await pass(10);
    if (i > 0) assert.match(log.data.note, /busy/);
  }
  assert.equal(queries(), 4);
  answer = meter(120);
  await pass(120);
  assert.equal(log.data.note, '');
  log.close();
}));

test('ten minutes already filled by live readings do not end a backoff', start('2026-02-16T17:00:00Z', async () => {
  answer = meter(100);
  const log = open(1, '2026-02-17');
  const live = async seconds => {
    for (let i = 0; i < seconds; i += 5) {
      log.live(rows(1));
      await pass(5);
    }
  };
  await live(620);
  log.zoom(true);
  answer = () => 503;
  await live(300);
  const before = queries();
  await live(14 * 60);
  assert.ok(queries() - before <= 4, `${queries() - before} queries`);
  log.close();
}));
