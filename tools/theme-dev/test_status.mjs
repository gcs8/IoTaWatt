// What the meter reports besides its readings, and the warnings both themes share.
import assert from 'node:assert/strict';
import test from 'node:test';
import {conditions, vitals} from '../../themes/_kit/health.js';
import {docs, since, span, statusReader} from '../../themes/_kit/status.js';
import {savedLogs} from '../../themes/_kit/status-files.js';

const T = 1.8e12, admin = {admin: true, info: {}}, viewer = {admin: false, info: {}};
const inputs = [{ch: 3, name: 'Dryer'}, {ch: 4, name: 'Oven'}];
const listed = (more = {}) => conditions({frame: {in: []}, stats: {}, model: {inputs}, device: admin, ...more});

// A meter without a network, and a clock that only moves when told.
async function meter(run, answers = {}) {
  const real = Date.now, asked = [];
  let now = T;
  Date.now = () => now;
  const reply = {stats: {stats: {sd_ok: true, runseconds: 100, currenttime: T / 1000 + 50}}, more: {}, ...answers};
  const status = statusReader(async path => {
    asked.push(path);
    const body = path.startsWith('/status?stats') ? reply.stats : path.startsWith('/query') ? reply.local : reply.more;
    if (body instanceof Error) throw body;
    return body;
  });
  try {
    await run({status, asked, reply, later: async (seconds, data = {in: [1]}, device = admin) => { now += 1000 * seconds; await status.read(data, device); }});
  } finally { Date.now = real; }
}

test('set-aside sizes are serial, only on Status, hourly and slower on failure', async t => {
  t.mock.timers.enable({apis: ['Date'], now: T});
  const asked = [], results = [], root = '/list?dir=%2Fiotawatt';
  let fail = false, leave;
  const read = savedLogs(async path => {
    asked.push(path);
    if (fail) throw Object.assign(new Error(), {kind: 'busy'});
    return [{type: 'file', name: 'iotalog.log.damaged-1'}, {type: 'file', name: 'histlog.log.damaged-2'},
      {type: 'dir', name: 'iotalog.log.damaged-3'}, {type: 'file', name: 'iotalog.log'}];
  }, async (path, signal) => {
    asked.push(path);
    if (leave) { await read(false); assert.ok(signal.aborted); }
    return {size: 42, headers: new Headers({'Content-Length': '42'})};
  });
  const check = () => read(true, result => results.push(result)), hour = 3600000;
  await read(false);
  assert.deepEqual(asked, []);
  await Promise.all([check(), check()]);
  assert.equal(results[0].total, 84);
  t.mock.timers.tick(hour - 1);
  await check();
  assert.deepEqual(asked, [root, '/iotawatt/iotalog.log.damaged-1?download=true', '/iotawatt/histlog.log.damaged-2?download=true']);
  t.mock.timers.tick(1);
  fail = true;
  await check();
  t.mock.timers.tick(hour);
  await check();
  await read(false);
  t.mock.timers.tick(hour);
  await check();
  await check();
  assert.equal(asked.length, 5);
  assert.deepEqual([results.length, results[3]], [4, {count: 0, listed: false}], 'a new visit hears once that nothing is known');
  fail = false;
  leave = true;
  t.mock.timers.tick(hour);
  await check();
  assert.equal(asked.length, 7, 'no second size request after leaving');
  assert.equal(results.length, 4, 'no result after leaving');
});

test('two requests every five minutes, none in between', () => meter(async ({asked, later}) => {
  await later(0);
  assert.deepEqual(asked, ['/status?stats', '/status?wifi&datalogs&passwords']);
  for (let i = 0; i < 59; i++) await later(5);
  assert.equal(asked.length, 2);
  await later(5);
  assert.equal(asked.length, 4);
}));

test('a failure is repeated with a growing pause, a refusal is not', () => meter(async ({status, asked, reply, later}) => {
  reply.stats = Object.assign(new Error(), {kind: 'busy', retryAfter: 1});
  const times = [], count = () => asked.filter(path => path === '/status?stats').length;
  for (let t = 0; t < 400; t += 5) { const before = count(); await later(5); if (count() > before) times.push(t); }
  assert.deepEqual(times, [0, 15, 45, 105, 225]);
  assert.equal(status.missed, 5);
  assert.deepEqual(listed({stats: null, missed: 2}).map(c => c.id), ['stats']);
  reply.stats = Object.assign(new Error(), {kind: 'auth'});
  await later(400);
  const before = count();
  for (let i = 0; i < 10; i++) await later(400);
  assert.equal(count(), before);
}));

test('a restart, and a card that comes or goes, are looked at at once', () => meter(async ({status, asked, later}) => {
  await later(0, {in: [1], up: 500});
  await later(5, {in: [1], up: 505});
  assert.equal(asked.length, 2);
  await later(5, {in: [1], up: 3});
  assert.equal(asked.length, 4);
  await later(5, {in: [], up: 8});
  assert.equal(asked.length, 6);
  await later(5, {in: [], up: 13, stats: {sd_ok: false}});
  assert.equal(asked.length, 6);
  assert.equal(status.stats.sd_ok, false);
}));

test('network names and protection are kept for an admin only', () => meter(async ({status, asked, later}) => {
  await later(0, {in: [1]}, viewer);
  assert.equal(asked[1], '/status?wifi&datalogs');
  assert.deepEqual([status.signal, status.network, status.unlocked], [-52, null, false]);
  await later(300);
  assert.deepEqual([status.signal, status.network?.channel, status.unlocked], [-52, 11, true]);
  status.forget();
  assert.deepEqual([status.network, status.stats, status.unlocked], [null, null, false]);
}, {more: {wifi: {RSSI: -52, channel: 11}, passwords: {admin: false}}}));

test('the update policy comes with the statistics', () => meter(async ({status, reply, later}) => {
  await later(0);
  assert.equal(status.trust, null);
  reply.stats = {...reply.stats, update_warning: 'x', update_persistent_unsigned: false};
  await later(300);
  assert.equal(status.trust, 'once');
  reply.stats = {...reply.stats, update_persistent_unsigned: true};
  await later(300);
  assert.equal(status.trust, 'always');
}));

// Channel 3 with these watts. Older firmware says with each reading what it turned around.
const reading = (watts, turned = true, fault) => ({in: [[3, watts, undefined, fault, 0.9], [4, 800, undefined, undefined, 1]], turned: turned ? [3] : []});

test('a clamp may be reversed after two minutes of clear negative readings', () => meter(async ({status, later}) => {
  for (let t = 0; t < 120; t += 5) { await later(5, reading(900)); assert.deepEqual(status.turned(), [], `${t} s`); }
  await later(5, reading(900));
  assert.deepEqual(status.turned(), [3]);
  // The load is off for a while: nothing new. Then it reads right.
  for (let t = 0; t < 600; t += 5) await later(5, reading(0, false));
  assert.deepEqual(status.turned(), [3]);
  await later(5, reading(900, false));
  assert.deepEqual(status.turned(), []);
}));

test('no false alarm: noise, standby, faults, single and alternating readings, gaps', () => meter(async ({status, later}) => {
  const never = async (what, seconds, at) => {
    for (let i = 0; i < 1800 / seconds; i++) { await later(seconds, at(i)); assert.deepEqual(status.turned(), [], `${what}, reading ${i}`); }
    await later(5, reading(900, false));
  };
  await never('noise', 5, () => reading(4));
  await never('inverter at night', 5, () => reading(25));
  await never('fault', 5, () => reading(900, true, 2));
  for (const every of [2, 3, 4, 5, 13]) await never(`one in ${every}`, 5, i => reading(900, i % every === 0));
  for (const every of [2, 6, 20]) await never(`all but one in ${every}`, 5, i => reading(900, i % every !== 0));
  await never('drops to nothing in between', 5, i => i % 8 ? reading(900) : reading(1, false));
  await never('looks a minute apart', 60, () => reading(900));
}));

test('an input that may go negative is not reversed', () => meter(async ({status, later}) => {
  for (let i = 0; i < 100; i++) await later(5, reading(-900, false));
  assert.deepEqual(status.turned(), []);
}));

const live = {...admin, live: true}, turned = (on, watts = '900') => ({inputs: [{channel: 3, Watts: watts, ...on && {reversed: true}}, {channel: 4, Watts: '20'}]});
const passing = later => { let up = 0; return async (seconds, device = live) => { for (let i = 0; i < seconds; i += 5) await later(5, {in: [1], up: up += 5}, device); }; };
const closer = asked => asked.filter(path => path === '/status?inputs').length;

test('where the live reading does not say it, the page looks closer until it is clear', () => meter(async ({status, asked, reply, later}) => {
  const go = passing(later);
  await go(5);
  assert.equal(asked[1], '/status?wifi&datalogs&passwords&inputs');
  await go(115);
  assert.deepEqual(status.turned(), []);
  await go(5);
  assert.deepEqual([status.turned(), closer(asked)], [[3], 6]);
  await go(600);
  assert.deepEqual([status.turned(), closer(asked)], [[3], 6], 'known: the look every five minutes is enough');
  // Turned around and saved: known at the next reading, not after five minutes.
  reply.more = turned(false);
  status.changed();
  assert.deepEqual(status.turned(), []);
  const {length} = asked;
  await go(5);
  assert.deepEqual(asked.slice(length), ['/status?wifi&datalogs&passwords&inputs']);
  // One negative sample every five minutes.
  for (let i = 0; i < 3; i++) {
    const before = closer(asked);
    reply.more = turned(true);
    for (const {length} = asked; !asked.slice(length).some(path => path.includes('datalogs'));) await go(5);
    reply.more = turned(false);
    await go(290);
    assert.deepEqual([status.turned(), closer(asked) - before], [[], 1]);
  }
}, {more: turned(true)}));

test('the closer looks are for an admin, and stop when they fail', () => meter(async ({status, asked, reply, later}) => {
  const go = passing(later);
  await go(280, {...viewer, live: true});
  assert.deepEqual(asked, ['/status?stats', '/status?wifi&datalogs']);
  status.forget();
  asked.length = 0;
  await go(5);
  reply.more = Object.assign(new Error(), {kind: 'busy', retryAfter: 60});
  await go(280);
  assert.equal(closer(asked), 1);
  assert.deepEqual(status.turned(), []);
}, {more: turned(true)}));

test('an input that is gone is forgotten, and not asked for again', () => meter(async ({status, asked, reply, later}) => {
  const live = {admin: true, live: true, info: {}}, negative = {channel: 3, Watts: 500, reversed: true};
  reply.more = {inputs: [negative]};
  await later(0, {in: [1]}, live);
  reply.more = {inputs: []};
  for (let t = 0; t < 200; t += 5) await later(5, {in: [1]}, live);
  assert.equal(asked.filter(path => path === '/status?inputs').length, 1);
  assert.deepEqual(status.turned(), []);
}));

test('a viewer is told nothing about clamps on older firmware either', () => meter(async ({status, later}) => {
  for (let i = 0; i < 60; i++) await later(5, reading(900), viewer);
  assert.deepEqual(status.turned(), []);
}));

test('the second request is repeated soon if it fails alone', () => meter(async ({status, asked, reply, later}) => {
  const second = () => asked.filter(path => path.includes('datalogs')).length, more = {...reply.more};
  reply.more = Object.assign(new Error(), {kind: 'busy', status: 503, retryAfter: 1});
  await later(0);
  assert.equal(status.unlocked, false);
  await later(10);
  assert.equal(second(), 1);
  reply.more = more;
  await later(5);
  assert.deepEqual([second(), status.unlocked, status.signal], [2, true, -52]);
  assert.equal(asked.filter(path => path === '/status?stats').length, 1);
  // A growing pause, and none after a refused login or on firmware without it.
  for (const [error, expected] of [[{kind: 'busy', status: 503}, 5], [{kind: 'auth', status: 401}, 1], [{kind: 'http', status: 404}, 1]]) {
    status.forget();
    reply.more = Object.assign(new Error(), error);
    const before = second();
    for (let t = 0; t < 290; t += 5) await later(5);
    assert.equal(second() - before, expected, error.kind);
  }
}, {more: {wifi: {RSSI: -52}, passwords: {admin: false}}}));

test('the second request does not wait for statistics the meter refuses', () => meter(async ({status, asked, reply, later}) => {
  reply.stats = Object.assign(new Error(), {kind: 'busy', status: 503});
  const second = () => asked.filter(path => path.includes('datalogs')).length;
  await later(0);
  assert.deepEqual([second(), status.unlocked, status.signal, status.stats], [1, true, -52, null]);
  for (let t = 0; t < 290; t += 5) await later(5);
  assert.equal(second(), 1, 'every five minutes, however often the statistics are tried');
  await later(10);
  assert.equal(second(), 2);
}, {more: {wifi: {RSSI: -52}, passwords: {admin: false}}}));

test('a restart forgets a reversed clamp', () => meter(async ({status, later}) => {
  for (let i = 0; i < 30; i++) await later(5, {...reading(900), up: 100 + i});
  assert.deepEqual(status.turned(), [3]);
  await later(5, {...reading(0, false), up: 1});
  assert.deepEqual(status.turned(), []);
}));

test('warnings about memory and Wi-Fi do not come and go', () => meter(async ({status, later}) => {
  const shown = async (heap, rssi) => {
    const h = {heap, rssi};
    await later(2, {in: [1], h});
    return listed({frame: {in: [], h}, trouble: status.trouble}).map(c => c.id).join(' ');
  };
  assert.equal(await shown(10100, -74), '');
  assert.equal(await shown(9900, -75), 'heap rssi');
  for (let i = 0; i < 10; i++) assert.equal(await shown(10000 + 190 * i, -74 + i % 4), 'heap rssi');
  assert.equal(await shown(12000, -70), '');
  assert.equal(await shown(10100, -74), '');
}));

test('each warning says what to do and where, and only to someone who can', () => {
  const all = {turned: () => [3], trust: 'always', unlocked: true};
  assert.deepEqual(listed(all).map(c => [c.id, ...c.to]), [['turned', 'inputs', 3], ['trust', 'recovery'], ['unlocked', 'passwords']]);
  assert.deepEqual(listed({...all, device: viewer}), []);
  assert.match(listed(all)[0].label, /CH03/);
  assert.match(listed(all)[0].detail, /^Dryer: .*Reverse.*Allow negative readings/);
  assert.equal(listed({turned: () => [3, 4]})[0].label, '2 CTs may be reversed');
  assert.deepEqual(listed({turned: () => [3, 4]})[0].to, ['inputs']);
  assert.deepEqual(listed({turned: () => [9]}), [], 'an input that is gone');
  assert.match(listed({trust: 'once'})[0].detail, /ends by itself/);
  assert.deepEqual(listed({device: {info: {theme: {reason: 'missing'}}}}).map(c => c.id), ['theme']);
  // Every other warning names an action too.
  const act = /Check|Restart|restart|replace|Replace|Recovery|Troubleshooting|Close|Move|Fewer|reload/;
  for (const stats of [{sd_ok: false}, {sd_readonly: true}, {time_valid: false}, {log_ahead: true}, {time_conflict: true}, {rtc_ok: false}, {ntp_synced: false, runseconds: 7200}, {lowbat: true},
    {log_failed: true}, {log_age_s: 90}, {tier: 1}, {stack: 8000}, {pressure_degraded: true}]) {
    const found = listed({stats});
    assert.equal(found.length, 1, JSON.stringify(stats));
    assert.match(found[0].detail, act);
  }
  for (const more of [{signal: -80}, {missed: 2}, {frame: {in: [], trunc: true}}, {model: {inputs: [{ch: 3, name: 'Dryer', fault: 2}]}}]) assert.match(listed(more)[0].detail, act);
});

test('a bad meter clock must not prompt an admin to set good logs aside', () => {
  const stats = {sd_ok: true, log_ahead: true, currenttime: T / 1000, time_valid: true, ntp_synced: true, time_conflict: false,
    log_hold: {reason: 'clock', since: T / 1000, last: T / 1000 + 86400}};
  const advice = change => listed({stats: {...stats, ...change}}).find(f => f.id === 'hold').detail;
  assert.match(advice({}), /start new logs/);
  for (const fault of [{ntp_synced: false}, {time_conflict: true}, {time_valid: false}, {sd_readonly: true}, {currenttime: stats.log_hold.last}])
    assert.doesNotMatch(advice(fault), /start new logs/);
});

test('uptime goes on between two looks', () => {
  const real = Date.now;
  Date.now = () => T;
  try {
    assert.equal(vitals({stats: {runseconds: 100}, statsAt: T - 60000}).up, 160);
    assert.equal(vitals({frame: {up: 7}, stats: {runseconds: 100}, statsAt: T - 60000}).up, 7);
    assert.equal(vitals({stats: {}}).up, null);
  } finally { Date.now = real; }
});

test('dates are the meter\'s, wherever the browser is', async () => {
  const zone = process.env.TZ, log = (first, last, interval = 5) => Object.assign({interval}, Object.fromEntries([['firstkey', first], ['lastkey', last]]));
  const now = Date.UTC(2026, 11, 26, 4) / 1000, first = Date.UTC(2025, 1, 4, 4) / 1000; // the day before in New York
  try {
    for (const TZ of ['Asia/Tokyo', 'Pacific/Kiritimati', 'America/New_York', 'UTC', 'Pacific/Pago_Pago', 'Asia/Kolkata']) {
      process.env.TZ = TZ;
      const offset = () => -5 * 3600;
      assert.equal(span(log(first, now - 5), now, offset), 'Feb 3, 2025 to now', TZ);
      assert.equal(span(log(first, now - 86400), now, offset), 'Feb 3, 2025 to Dec 24, 2026, 11:00 PM', TZ);
      assert.equal(since(first, offset), 'Feb 3, 2025, 11:00 PM', TZ);
      // Not known yet: UTC, and it says so.
      assert.equal(since(first, () => null), 'Feb 4, 2025, 4:00 AM UTC', TZ);
      // Learned from the meter, not from this computer.
      await meter(async ({status, asked, later}) => {
        await later(0);
        assert.equal(status.offset(T / 1000), 34200, TZ);
        const on = () => later(5, {in: [1], t: Date.now() / 1000 + 5});
        for (let t = 0; t < 3500; t += 5) await on();
        assert.equal(asked.filter(path => path.startsWith('/query')).length, 1);
        for (let t = 0; t < 400; t += 5) await on();
        assert.equal(asked.filter(path => path.startsWith('/query')).length, 2);
      }, {more: {datalogs: [log(1, 2)]}, local: [[1000, 1000 + 34200]]});
    }
  } finally { if (zone === undefined) delete process.env.TZ; else process.env.TZ = zone; }
  assert.equal(span(log(0, 0), now), 'No records yet');
  // Also while the clock is not set.
  for (const clock of [now, 12]) assert.equal(span(log(first, now + 7200), clock, () => 0), 'Feb 4, 2025 to Dec 26, 2026, 6:00 AM, ahead of the clock');
  for (const odd of [0, 12, undefined, NaN, Infinity, -5]) assert.equal(since(odd, () => 0), '—');
});

test('the documentation of the running version', () => {
  assert.equal(docs('26_12_00'), 'gcs8.github.io/IoTaWatt/26_12_00/');
  for (const odd of ['02_08_03x', '../x', undefined, 'dev']) assert.equal(docs(odd), 'gcs8.github.io/IoTaWatt/latest/');
});
