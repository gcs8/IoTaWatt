// What a page may ask of the meter, and what it may conclude from the answer.
process.env.TZ = 'America/New_York';
import assert from 'node:assert/strict';
import test from 'node:test';

const page = Object.assign(new EventTarget(), {hidden: false});
// Like the browser's: entries are properties, methods are not.
const drawer = Object.create({getItem(name) { return this[name] ?? null; }, setItem(name, value) { this[name] = value; },
  removeItem(name) { delete this[name]; }});
Object.assign(globalThis, {document: page, location: {origin: 'http://meter.test'},
  addEventListener() {}, removeEventListener() {},
  sessionStorage: drawer});
const {LIMITS, column, createHistory, plan, stepFor} = await import('../../themes/_kit/history.js');
const {cost, tariff} = await import('../../themes/_kit/energy.js');
const {follow} = await import('../../themes/board/src/logs.js');
const {wiring} = await import('../../themes/_kit/power.js');
const {energy, reader} = await import('../../themes/_kit/api.js');
const {pieces, scale, stacked, summary} = await import('../../themes/_kit/plot.js');
LIMITS.pause = 0;

const DAY = 86400;
let NOW = Date.UTC(2026, 11, 18, 17) / 1000; // noon in New York
// The meter keeps New York time, whatever the zone of the browser.
const wall = new Intl.DateTimeFormat('en-US', {timeZone: 'America/New_York', timeZoneName: 'longOffset'});
const known = new Map();
function zone(t) {
  const hour = Math.floor(t / 3600);
  if (!known.has(hour)) known.set(hour, 3600 * Number(/GMT([+-]\d\d)/.exec(wall.format(hour * 3600000))[1]));
  return known.get(hour);
}
const utc = local => local - zone(local - zone(local));
const instant = text => /^\d{10}$/.test(text) ? Number(text) : text === 's' ? Math.floor(NOW / 5) * 5 : text === 's-5s' ? Math.floor(NOW / 5) * 5 - 5
  : text === 'd' ? utc(Math.floor((NOW + zone(NOW)) / DAY) * DAY)
  : text === 'M' ? utc(Date.parse(new Date((NOW + zone(NOW)) * 1000).toISOString().slice(0, 7) + '-01') / 1000) : utc(Date.parse(text) / 1000);
async function from(browser, job) {
  process.env.TZ = browser;
  try { return await job(); } finally { process.env.TZ = 'America/New_York'; }
}

// Answers like the firmware: one row per group, null where nothing was logged.
function meter({value = () => 100, stop = Infinity, pause = 2} = {}) {
  const asked = [];
  let busy = 0;
  globalThis.fetch = async (url, {signal} = {}) => {
    assert.equal(busy++, 0, 'requests overlap');
    const q = url.searchParams;
    const ids = q.get('select').slice(1, -1).split(',');
    const [, count, unit] = /^(\d+)([sd])$/.exec(q.get('group')) || [0, 0, 'all'];
    const begin = instant(q.get('begin')), end = instant(q.get('end'));
    if (end < begin) { busy--; return new Response('{}', {status: 400}); }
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
    await new Promise(resolve => pause ? setTimeout(resolve, pause) : resolve());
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

test('a graph reaching back before Current needs minute rows', () => {
  assert.equal(stepFor(3600, NOW - 7200, NOW), 60);
  assert.equal(stepFor(3600, NOW - 1800, NOW), 60);
  assert.equal(stepFor(3600, NOW, NOW), 10);
  assert.equal(stepFor(DAY, NOW - DAY, NOW), 300);
});

test('no period, however long, makes a request larger', async () => {
  const asked = meter();
  const ids = ['Main.watts', 'Solar.watts'];
  for (const span of [3600, DAY, 30 * DAY, 365 * DAY, 6 * 365 * DAY]) {
    const step = stepFor(span), log = history('long' + span);
    asked.length = 0;
    const range = {ids, step, begin: NOW - span, end: NOW};
    await log.load(range);
    // The first question about days asks for the meter's date, without a log.
    if (step > 3600) assert.equal(asked.shift().path.includes('[time.local.unix]'), true);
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
  assert.match(asked[1].path, /begin=2026-10-30&end=2026-11-04&group=1d/);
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
  assert.deepEqual(day.values, [0, 0]);
  assert.equal(day.since, midnight + 3);
  assert.deepEqual(await energy(['Main', 'Solar'], 'day'), [0, 0]);
}));

test('a split total needs both endpoints, not a partial reply or an empty nonzero span', async () => {
  const ids = many.map(name => name + '.wh');
  for (const reply of [{data: []}, {range: [NOW - DAY, NOW], data: []}, {range: [NOW, NOW], data: [], limit: NOW}]) {
    globalThis.fetch = async () => new Response(JSON.stringify(reply));
    await assert.rejects(history('short total').totals(ids, 'd', 's'), {kind: 'invalid'});
  }
});

test('a split Board total reports one gap from the UTC range without another request', async () => {
  const calls = [];
  const start = NOW - 25 * 3600;
  globalThis.fetch = async url => {
    calls.push(url.searchParams.get('coverage'));
    const row = [start, start + zone(start), ...url.searchParams.get('select').split(',').slice(2).map(() => 0)];
    return new Response(JSON.stringify(calls.length === 1 ? {range: [start, NOW], data: [row], measuredSeconds: 22 * 3600} : [row]));
  };
  const result = await history('gap').totals(many.map(name => name + '.wh'), 'd', 's', undefined, true);
  assert.deepEqual(calls, ['yes', null]);
  assert.equal(result.gap, 3 * 3600);
  assert.deepEqual(result.values, many.map(() => 0));
});

test('totals never add one day to another', () => at(midnight - 10, async () => {
  // Midnight passes while the first part is answered.
  const value = (id, t) => { NOW = midnight + 60; return t < midnight ? 5000 : 7; };
  const asked = meter({value});
  const {since, values} = await history('turn').totals(many.map(name => name + '.wh'), 'd', 's');
  assert.deepEqual(asked.map(({begin, end}) => [begin, end]), [[midnight - DAY, midnight - 10], [midnight - DAY, midnight - 10]]);
  assert.equal(since, midnight - DAY);
  assert.deepEqual(new Set(values), new Set([5000]));
  NOW = midnight - 10;
  assert.deepEqual(await energy(many, 'day'), many.map(() => 5));
  assert.deepEqual(asked.slice(2).map(({begin, end}) => [begin, end]), [[midnight - DAY, midnight - 10], [midnight - DAY, midnight - 10]]);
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

test('a clock change does not wipe today for a browser in another zone', () => from('UTC', () => at(Date.UTC(2026, 10, 1, 15) / 1000, async () => {
  meter({value: () => 5000}); // 10 AM on the day New York leaves summer time
  let shown;
  const inputs = [{ch: 1, name: 'Main'}];
  const log = follow({clock: () => NOW, version: 'dst', inputs, selected: inputs, update: next => { shown = next; }});
  try {
    log.active(true);
    for (let i = 0; i < 100 && shown?.month == null; i++) await new Promise(resolve => setTimeout(resolve, 10));
    for (let i = 0; i < 5; i++) {
      log.live([{ch: 1, value: 100}]);
      assert.deepEqual([shown.day, shown.month], [5, 5]);
    }
  } finally { log.close(); }
})));

test('a remote browser never asks for the day after the meter\'s', () => from('UTC', () => at(Date.UTC(2026, 11, 19, 2) / 1000, async () => {
  const asked = meter(); // 9 PM on the 18th at the meter
  const range = {ids: ['Main.watts'], step: DAY, begin: NOW - 365 * DAY, end: NOW};
  const log = history('remote');
  await log.load(range); // the fake answers a reversed period with 400
  assert.ok(asked.length <= 4 && asked.every(({begin, end}) => begin <= end));
  assert.equal(log.view('Main.watts', DAY, NOW - DAY, NOW).at(-1).v, 100);
  log.close();
  asked.length = 0;
  await history('remote').load(range); // the same after a reload
  assert.ok(asked.length <= 1); // the current day at most
  // Two-hour cells sit on the meter's even hours from the start.
  asked.length = 0;
  await history('hours').load({...range, step: 7200, begin: NOW - 30 * DAY});
  assert.ok(asked.reduce((sum, {rows}) => sum + rows, 0) <= 363);
})));

test('a year cut short leaves days unread, not empty', () => from('UTC', async () => {
  const stop = new AbortController();
  const asked = meter({stop: 50});
  const log = history('cut'), begin = NOW - 200 * DAY;
  await assert.rejects(log.load({ids: ['Main.watts'], step: DAY, begin, end: NOW, signal: stop.signal,
    progress: () => { if (asked.length > 2) stop.abort(); }}));
  const values = new Set(log.view('Main.watts', DAY, begin, NOW).map(cell => cell.v));
  assert.deepEqual(values, new Set([undefined, 100]));
}));

test('rows are not shown for another configuration, meter or log', async () => {
  const range = {ids: ['Total.watts'], step: 300, begin: NOW - 3600, end: NOW};
  const config = {device: {name: 'A'}, inputs: [{name: 'Main', cal: 10}], outputs: [{name: 'Total', script: '@0'}]};
  const marks = [config, {...config, outputs: [{name: 'Total', script: '@0*2'}]}, {...config, inputs: [{name: 'Main', cal: 20}]},
    {...config, device: {name: 'B'}}].map(tree => wiring(tree).mark);
  assert.equal(new Set(marks).size, 4);
  assert.equal(wiring(structuredClone(config)).mark, marks[0]);
  meter();
  const log = history(marks[0]);
  await log.load(range);
  log.close();
  assert.ok(history(marks[0]).view('Total.watts', 300, NOW - 3600, NOW - 300).every(cell => cell.v === 100));
  assert.ok(history(marks[1]).view('Total.watts', 300, NOW - 3600, NOW - 300).every(cell => cell.v === undefined));
  // The other version also cleared what the first had stored.
  assert.equal(history(marks[0]).size(), 0);
});

test('two pages of a theme add to one cache', async () => {
  const asked = meter();
  const board = history('shared'); // open all the time, like the dashboard's
  await board.load({ids: ['Main.watts'], step: 300, begin: NOW - 12 * 3600, end: NOW});
  board.save();
  const hour = {ids: ['Main.watts', 'Kiln.watts'], step: 10, begin: NOW - 3600, end: NOW};
  const graph = history('shared');
  await graph.load(hour);
  graph.close();
  board.save(); // leaving the dashboard again must not drop the graph's rows
  asked.length = 0;
  const again = history('shared');
  await again.load({...hour, end: NOW - 60});
  await again.load({ids: ['Main.watts'], step: 300, begin: NOW - 12 * 3600, end: NOW - 600});
  assert.equal(asked.length, 0, 'finished rows were read again');
  // However often they take turns, the saved part stays within the limits.
  for (let day = 1; day < 12; day++) {
    const page = history('shared');
    await page.load({ids: ['Main.watts'], step: 300, begin: NOW - (day + 1) * DAY, end: NOW - day * DAY});
    page.close();
  }
  const saved = JSON.parse(sessionStorage.getItem('sf.history.shared')).cells;
  assert.ok(saved.every(([, cells]) => cells.length <= LIMITS.kept));
});

test('after the clock is set back, time is read again when it comes', () => at(NOW + 3600, async () => {
  meter({value: (id, t) => t < NOW - 3600 ? 100 : null}); // the hour ahead has no records
  const log = history('ahead'), range = {ids: ['Main.watts'], step: 300, begin: NOW - 7200, end: NOW};
  await log.load(range);
  NOW -= 3600;
  assert.ok(log.view('Main.watts', 300, NOW - 3600, NOW).every(cell => cell.v !== null));
  NOW += 3600;
  meter();
  await log.load(range);
  assert.ok(log.view('Main.watts', 300, NOW - 7200, NOW).every(cell => cell.v === 100));
}));

test('thirty days on one page take no more memory than two', async () => {
  const noon = NOW;
  meter({pause: 0});
  const inputs = [1, 2, 3].map(ch => ({ch, name: 'CT' + ch})), ids = inputs.map(i => i.name + '.watts');
  const board = follow({clock: () => NOW, version: 'month', inputs, selected: inputs, update() {}});
  const log = history('month'), stored = [], held = [];
  try {
    for (let quarter = 0; quarter < 30 * 96; quarter++) {
      NOW += 900;
      // The computer sleeps from midnight to six, which skips cells.
      const asleep = quarter % 96 < 24;
      for (let i = 0; i < 3 && !asleep; i++) board.live(inputs.map(({ch}) => ({ch, value: 100 + i})));
      await log.load({ids, step: 300, begin: NOW - 43200, end: NOW});
      if (quarter % 4 === 0) await log.load({ids, step: 10, begin: NOW - 3600, end: NOW});
      if (quarter % 96 === 95) {
        log.save();
        stored.push(drawer['sf.history.month'].length);
        held.push(log.size() + board.size());
      }
    }
  } finally {
    board.close();
    NOW = noon;
  }
  for (const list of [stored, held]) assert.ok(Math.max(...list.slice(2)) <= 1.05 * Math.max(...list.slice(0, 5)), `${list}`);
  assert.ok(stored.at(-1) < 200000);
});

test('a full cache never drops the columns in use', async () => {
  meter({pause: 0});
  const log = history('full'), max = LIMITS.cells, ids = Array.from({length: 12}, (_, i) => `C${i}.watts`);
  const day = {ids, step: 300, begin: NOW - DAY, end: NOW};
  try {
    await log.load(day);
    await log.load({ids, step: 10, begin: NOW - 3600, end: NOW});
    // The day is now the oldest. Extending it must evict the hour, not itself.
    LIMITS.cells = 12 * 400;
    await log.load({...day, begin: NOW - DAY - 6 * 3600});
    for (const id of ids) assert.ok(log.view(id, 300, day.begin, NOW).every(cell => cell.v === 100), id);
    assert.ok(log.view(ids[0], 10, NOW - 3600, NOW).every(cell => cell.v === undefined));
  } finally { LIMITS.cells = max; }
});

test('the meter is asked for its date when only the browser changed its clock', () => from('Europe/London', () => at(Date.UTC(2026, 2, 29, 0, 55) / 1000, async () => {
  const asked = meter();
  const log = history('spring');
  await log.load({ids: ['a.watts'], step: 300, begin: NOW - 3600, end: NOW});
  NOW += 600; // London is an hour ahead from 01:00 UTC. New York is not.
  assert.equal(log.settled(NOW), false);
  await log.load({ids: ['a.watts'], step: 7200, begin: NOW - DAY, end: NOW});
  assert.equal(log.offset(NOW), zone(NOW));
  assert.ok(asked.some(({path}) => path.includes('s-5s')));
})));

test('an average counts the first and last cell by their part of the period', () => {
  // 23 hours at 100 W, then five minutes of a new day at 1200 W.
  const cells = [{t: 0, next: DAY, v: 100}, {t: DAY, next: 2 * DAY, v: 1200}];
  const {mean, max} = summary(cells, 3600, DAY + 300);
  assert.equal(mean, (23 * 3600 * 100 + 300 * 1200) / (23 * 3600 + 300));
  assert.equal(max, 1200);
});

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
