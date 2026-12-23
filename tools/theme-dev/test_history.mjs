// What a page may ask of the meter, and what it may conclude from the answer.
process.env.TZ = 'America/New_York';
import assert from 'node:assert/strict';
import test from 'node:test';

const page = Object.assign(new EventTarget(), {hidden: false});
const drawer = new Map();
Object.assign(globalThis, {document: page, location: {origin: 'http://meter.test'},
  addEventListener() {}, removeEventListener() {},
  sessionStorage: {getItem: name => drawer.get(name) ?? null, setItem: (name, value) => drawer.set(name, value)}});
const {LIMITS, column, createHistory, plan, stepFor} = await import('../../themes/_kit/history.js');
const {cost, tariff} = await import('../../themes/_kit/energy.js');
const {follow} = await import('../../themes/board/src/logs.js');
const {energy, reader} = await import('../../themes/_kit/api.js');
const {pieces, scale, stacked, summary} = await import('../../themes/_kit/plot.js');
LIMITS.pause = 0;

const DAY = 86400;
let NOW = Date.UTC(2026, 11, 18, 17) / 1000; // noon in New York
const zone = t => -60 * new Date(t * 1000).getTimezoneOffset();
const local = text => text.length === 10 && !text.includes('-') ? Number(text)
  : (([y, m, d]) => new Date(y, m - 1, d).getTime() / 1000)(text.split('-').map(Number));

// Answers like the firmware: one row per group, null where nothing was logged.
function meter({value = () => 100, stop = Infinity} = {}) {
  const asked = [];
  let busy = 0;
  globalThis.fetch = async (url, {signal} = {}) => {
    assert.equal(busy++, 0, 'requests overlap');
    const q = url.searchParams;
    const ids = q.get('select').slice(1, -1).split(',');
    const [, count, unit] = /^(\d+)([sd])$/.exec(q.get('group')) || [0, 0, 'all'];
    const begin = q.get('begin') === 'd' ? new Date(NOW * 1000).setHours(0, 0, 0, 0) / 1000
      : q.get('begin') === 'M' ? new Date(2026, new Date(NOW * 1000).getMonth(), 1) / 1000 : local(q.get('begin'));
    const end = q.get('end') === 's' ? Math.floor(NOW / 5) * 5 : local(q.get('end'));
    const rows = [];
    let t = begin;
    while (t < end && rows.length < Number(q.get('limit') || 1e9) && rows.length < stop) {
      let next = unit === 'all' ? end : t + count * (unit === 'd' ? DAY : 1);
      if (unit === 'd') next += zone(t) - zone(next);
      const at = t;
      rows.push(ids.map(id => id === 'time.utc.unix' ? at : id === 'time.local.unix' ? at + zone(at)
        : id === 'time.iso' ? new Date((at + zone(at)) * 1000).toISOString().slice(0, 19) : value(id, at)));
      t = Math.min(next, end);
    }
    asked.push({ids, rows: rows.length, begin, end, path: url.search});
    await new Promise(resolve => setTimeout(resolve, 2));
    busy--;
    signal?.throwIfAborted();
    const body = q.get('header') ? {range: [begin, end], data: rows, ...t < end && {limit: t}} : rows;
    return new Response(JSON.stringify(body));
  };
  return asked;
}
const history = version => createHistory({clock: () => NOW, version});

test('a plan covers what is missing, once, within the limits', () => {
  const need = new Map(Array.from({length: 14}, (_, i) => [`s${i}`, Array.from({length: 366}, (_, n) => n).filter(n => i < 13 || n % 50)]));
  const seen = new Set();
  for (const {from, count, ids} of plan(need)) {
    assert.ok(count <= LIMITS.rows && ids.length + 2 <= LIMITS.columns);
    for (const id of ids) for (let i = from; i < from + count; i++) {
      assert.ok(need.get(id).includes(i) && !seen.has(`${id} ${i}`));
      seen.add(`${id} ${i}`);
    }
  }
  assert.equal(seen.size, [...need.values()].flat().length);
});

test('no period, however long, makes a request larger', async () => {
  const asked = meter();
  const ids = ['Main.watts', 'Solar.watts'];
  for (const span of [3600, DAY, 30 * DAY, 365 * DAY, 6 * 365 * DAY]) {
    const step = stepFor(span), log = history('long' + span);
    asked.length = 0;
    const range = {ids, step, begin: NOW - span, end: NOW};
    await log.load(range);
    assert.ok(asked.length <= (span > 365 * DAY ? 7 : 3), `${asked.length} requests for ${span} s`);
    for (const {rows, ids: columns, begin, end} of asked) {
      assert.ok(rows <= 144 && columns.length <= 8 && end - begin <= 371 * DAY);
    }
    assert.ok(log.view('Main.watts', step, NOW - span, NOW).every(cell => cell.v === 100));
    asked.length = 0;
    await log.load(range);
    assert.equal(asked.length, 0, 'finished cells were read again');
  }
});

test('a gap stays a gap and a short answer is resumed', async () => {
  const hole = NOW - 7200;
  const asked = meter({value: (id, t) => t >= hole && t < hole + 1800 ? null : -250, stop: 20});
  const log = history('gap');
  await log.load({ids: ['Solar.watts'], step: 300, begin: NOW - 4 * 3600, end: NOW});
  const cells = log.view('Solar.watts', 300, NOW - 4 * 3600, NOW);
  assert.equal(asked.length, 3); // 48 cells, 20 at a time
  assert.equal(cells.filter(cell => cell.v === null).length, 6);
  assert.deepEqual(new Set(cells.map(cell => cell.v)), new Set([null, -250]));
  assert.equal(pieces(cells).length, 2);
  assert.deepEqual(summary(cells).max, -250);
  assert.ok(log.view('Solar.watts', 300, NOW - 5 * 3600, NOW - 4 * 3600).every(cell => cell.v === undefined));
});

test('a cancelled load stops, keeps what it has and goes on later', async () => {
  const asked = meter();
  const log = history('cancel'), stop = new AbortController();
  const range = {ids: ['Main.watts'], step: 300, begin: NOW - DAY, end: NOW};
  await assert.rejects(log.load({...range, signal: stop.signal, progress: () => { if (asked.length) stop.abort(); }}), {kind: 'cancelled'});
  assert.equal(asked.length, 1);
  await log.load(range);
  assert.equal(asked.length, 2);
});

test('a hidden page asks nothing', async () => {
  const asked = meter();
  page.hidden = true;
  const load = history('hidden').load({ids: ['Main.watts'], step: 300, begin: NOW - 3600, end: NOW});
  await new Promise(resolve => setTimeout(resolve, 50));
  assert.equal(asked.length, 0);
  page.hidden = false;
  page.dispatchEvent(new Event('visibilitychange'));
  await load;
  assert.equal(asked.length, 1);
});

test('days follow the calendar of the meter across a clock change', async () => {
  const asked = meter();
  const log = history('days');
  const [begin, end] = [new Date(2026, 9, 30), new Date(2026, 10, 4)].map(d => d / 1000);
  await log.load({ids: ['Main.watts'], step: DAY, begin, end});
  assert.match(asked[0].path, /begin=2026-10-30&end=2026-11-04&group=1d/);
  assert.deepEqual(log.view('Main.watts', DAY, begin, end).map(cell => (cell.next - cell.t) / 3600), [24, 24, 25, 24, 24]);
});

test('totals keep zero, sign and missing apart', async () => {
  const values = {'Main.wh': 1234, 'Solar.wh': -500, 'Idle.wh': 0, 'Lost.wh': null};
  meter({value: id => values[id]});
  const {values: result} = await history('totals').totals(Object.keys(values), 'd', 's');
  assert.deepEqual(result, [1234, -500, 0, null]);
  const price = tariff({rate: 0.2, currency: 'USD'});
  assert.equal(cost(10, price), 2);
  assert.equal(cost(-10, price), null);
  assert.equal(cost(null, price), null);
  assert.equal(cost(-10, tariff({rate: 0.2, export: 0.05, currency: 'USD'})), -0.5);
  for (const setting of [undefined, {}, {rate: '0.2', currency: 'USD'}, {rate: 0.2}]) assert.equal(tariff(setting), null);
});

// Midnight, New York, on the first of a month.
const midnight = Date.UTC(2027, 0, 1, 5) / 1000;
const many = Array.from({length: 8}, (_, i) => `CT${i}`);
async function at(time, job) {
  const noon = NOW;
  NOW = time;
  try { return await job(); } finally { NOW = noon; }
}

test('a day that has just begun is zero, not a failure', () => at(midnight + 3, async () => {
  meter();
  const day = await history('new day').totals(['Main.wh', 'Solar.wh'], 'd', 's');
  assert.deepEqual(day, {since: midnight + 3, values: [0, 0]});
  assert.deepEqual(await energy(['Main', 'Solar'], 'day'), [0, 0]);
}));

test('totals never add one day to another', () => at(midnight - 10, async () => {
  // Midnight passes while the first part is answered.
  const value = (id, t) => { NOW = midnight + 60; return t < midnight ? 5000 : 7; };
  meter({value});
  const {since, values} = await history('turn').totals(many.map(name => name + '.wh'), 'd', 's');
  assert.equal(since, midnight - DAY);
  assert.deepEqual(new Set(values), new Set([5000]));
  NOW = midnight - 10;
  assert.deepEqual(await energy(many, 'day'), many.map(() => 0.007));
}));

test('yesterday\'s energy does not stay up as today\'s', t => at(midnight - 600, async () => {
  meter({value: () => 5000});
  let shown;
  const inputs = [{ch: 1, name: 'Main'}];
  const log = follow({clock: () => NOW, version: 'board', inputs, selected: inputs, update: next => { shown = next; }});
  t.after(() => log.close()); // or its timer would keep a failed run alive
  log.active(true);
  for (let i = 0; i < 100 && shown?.month == null; i++) await new Promise(resolve => setTimeout(resolve, 10));
  assert.deepEqual([shown.day, shown.month, shown.today.get(1)], [5, 5, 5]);
  NOW = midnight + 2;
  log.live([{ch: 1, value: 100}]);
  assert.deepEqual([shown.day, shown.month, shown.today.has(1)], [null, null, false]);
}));

test('older firmware says that the card is gone', async () => {
  globalThis.fetch = async () => new Response(JSON.stringify({inputs: [], outputs: [], stats: {sd_ok: false}}));
  assert.equal((await reader({live: false})()).stats.sd_ok, false);
});

test('a column asks for the unit it shows', () => {
  // Without a method the firmware reports watts, even for an output in amps.
  assert.equal(column('Total_Amps', 'Amps'), 'Total_Amps.amps');
  assert.equal(column('Input_0', 'Volts'), 'Input_0.volts');
  assert.equal(column('Meter', 'kWh'), null);
  assert.equal(column('a,b', 'Watts'), null);
});

test('an axis does not turn a wobble into a swing', () => {
  const height = (values, unit) => { const {low, high} = scale(values, unit); return (Math.max(...values) - Math.min(...values)) / (high - low); };
  assert.ok(height([3200, 3232], 'Watts') < 0.02);
  assert.ok(height([122.1, 122.9], 'Volts') < 0.1);
  assert.ok(scale([-740, 1200], 'Watts').marks.includes(0));
});

test('a stack has a gap where one part is unknown', () => {
  const list = [[100, 100, 100], [50, null, -20]].map(values => ({points: values.map((v, t) => ({t, next: t + 1, v}))}));
  assert.deepEqual(stacked(list).map(s => s.points.map(p => p.v)), [[100, null, 100], [150, null, -20]]);
});
