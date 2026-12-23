// Bounded reads of the meter's logs, with a cache for periods that are over.
//
// The meter samples nothing while it answers a query, and the time it needs
// grows with the number of rows: each row is one log lookup, about 1.6 ms on
// the bench, however long the period it covers. So limit rows, ask for one
// short piece at a time and leave the meter at least as long to itself.
import {get} from './api.js';

export const LIMITS = {rows: 144, columns: 8, days: 370, points: 370, pause: 250};
const DAY = 86400;
export const STEPS = [5, 10, 15, 20, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800, 21600, 43200, DAY, 7 * DAY];
export const stepFor = span => STEPS.find(step => span / step <= 366) || STEPS[STEPS.length - 1];
// Four quarter-hours, two minutes: the caller says what an average covers.
export const every = step => step < 60 ? `${step} s` : step < 3600 ? `${step / 60} min`
  : step < DAY ? `${step / 3600} h` : step === DAY ? '1 day' : `${step / DAY} days`;

// Names go into a comma separated list with a method after a dot.
export const usable = name => /^[^,.[\]]{1,100}$/.test(name);
const methods = {Watts: 'watts', Volts: 'volts', Amps: 'amps', VA: 'va', VAR: 'var', PF: 'pf.d2', Hz: 'hz', Wh: 'wh', VARh: 'varh'};
// An output does not default to its own unit in a query, so always name one.
// There is no method for VAh and kWh outputs.
export const column = (name, unit) => usable(name) && methods[unit] ? `${name}.${methods[unit]}` : null;

const pad = n => String(n).padStart(2, '0');
const date = day => { const d = new Date(day * DAY * 1000); return `${d.getUTCFullYear()}-${pad(d.getUTCMonth() + 1)}-${pad(d.getUTCDate())}`; };

// Split what is missing into requests. `missing` maps a column to the indexes
// it still needs. Columns that need the same rows share a request. The last
// entry holds the newest rows of the first columns.
export function plan(missing, rows = LIMITS.rows, columns = LIMITS.columns - 2) {
  const groups = new Map();
  for (const [id, indexes] of missing) {
    for (let i = 0; i < indexes.length;) {
      let n = 1;
      while (n < rows && indexes[i + n] === indexes[i] + n) n++;
      const run = indexes[i] + ':' + n;
      if (!groups.has(run)) groups.set(run, {from: indexes[i], count: n, ids: []});
      groups.get(run).ids.push(id);
      i += n;
    }
  }
  return [...groups.values()].sort((a, b) => a.from - b.from || a.count - b.count)
    .flatMap(({from, count, ids}) => {
      const parts = [];
      for (let i = 0; i < ids.length; i += columns) parts.unshift({from, count, ids: ids.slice(i, i + columns)});
      return parts;
    });
}

const sleep = (ms, signal) => new Promise(resolve => {
  const timer = setTimeout(done, ms);
  function done() {
    clearTimeout(timer);
    signal?.removeEventListener('abort', done);
    resolve();
  }
  signal?.addEventListener('abort', done);
});
const visible = signal => new Promise(resolve => {
  if (!document.hidden || signal?.aborted) return resolve();
  function check() {
    if (document.hidden && !signal?.aborted) return;
    document.removeEventListener('visibilitychange', check);
    signal?.removeEventListener('abort', check);
    resolve();
  }
  document.addEventListener('visibilitychange', check);
  signal?.addEventListener('abort', check);
});

// One history request at a time for the whole page. The pause afterwards
// lets the meter sample and lets another client, such as Home Assistant, in.
let line = Promise.resolve(), free = 0, slow = 1;
function ask(path, signal) {
  const job = line.then(async () => {
    await visible(signal);
    await sleep(Math.max(0, free - Date.now()), signal);
    const start = Date.now();
    try {
      return await get(path, signal);
    } finally {
      const spent = Date.now() - start;
      free = Date.now() + Math.max(LIMITS.pause, spent);
      // A loaded meter gets smaller questions for the rest of the visit.
      if (spent > 2500) slow = Math.min(4, slow * 2);
    }
  });
  line = job.catch(() => {});
  return job;
}

const invalid = () => Object.assign(new Error('invalid'), {kind: 'invalid', status: 0, retryAfter: 0});

// `clock` returns the meter's time in seconds. `version` changes with the
// configuration, because an output can keep its name and change its formula.
export function createHistory({clock = () => Date.now() / 1000, version = ''} = {}) {
  const store = new Map(); // "step column" -> Map(cell key -> value or null)
  const open = new Map();  // "step column key" -> when an unfinished cell was read
  const starts = new Map(); // day cells: key -> UTC start reported by the meter
  const shifts = new Map(); // day number -> meter's UTC offset minus the browser's
  const drawer = 'sf.history.' + version;
  try {
    for (const [id, cells] of JSON.parse(sessionStorage.getItem(drawer)) || []) store.set(id, new Map(cells));
  } catch { /* No storage. Read again. */ }

  const zone = t => -60 * new Date(t * 1000).getTimezoneOffset();
  // Seconds to add to UTC for the meter's wall clock. The browser usually
  // shares its zone. Rows carry both times, which corrects a remote viewer.
  function offset(t) {
    const day = Math.floor(t / DAY);
    let best = Infinity, shift = 0;
    for (const [at, value] of shifts) if (Math.abs(at - day) < best) { best = Math.abs(at - day); shift = value; }
    return zone(t) + shift;
  }
  function learn(utc, local) {
    shifts.set(Math.floor(utc / DAY), local - utc - zone(utc));
  }
  const midnight = day => { const guess = day * DAY - offset(day * DAY); return day * DAY - offset(guess); };

  // Fixed cells, so that neighbouring views share them. Days follow the
  // meter's calendar and are 23 or 25 hours long twice a year.
  function grid(step, begin, end) {
    const cells = [];
    if (step >= DAY) {
      const n = step / DAY;
      const first = Math.floor((begin + offset(begin)) / DAY);
      for (let day = first - (((first + 4) % n) + n) % n; ; day += n) {
        const t = starts.get(day) ?? midnight(day);
        if (t >= end) break;
        cells.push({id: day, t, next: starts.get(day + n) ?? midnight(day + n)});
      }
      return cells;
    }
    // Two-hour cells and longer start on even hours of the meter's clock.
    const shift = step > 3600 ? offset(clock()) % step : 0;
    for (let t = Math.floor((begin + shift) / step) * step - shift; t < end; t += step) cells.push({id: t, t, next: t + step});
    return cells;
  }

  const cellsOf = (id, step) => {
    const name = step + ' ' + id;
    if (!store.has(name)) store.set(name, new Map());
    return store.get(name);
  };
  const patience = step => Math.min(900, Math.max(55, step / 5));
  function needs(id, step, slot) {
    const at = open.get(`${step} ${id} ${slot}`);
    return !cellsOf(id, step).has(slot) || at !== undefined && clock() - at >= patience(step);
  }

  // What is known now, without asking the meter. An undefined value has not
  // been read. Null means that the meter has nothing for the period.
  function view(id, step, begin, end) {
    const cells = cellsOf(id, step);
    return grid(step, begin, Math.min(end, clock())).map(({id: slot, t, next}) => ({t, next, v: cells.get(slot)}));
  }

  // Fill a range in the cache. Every pass plans again from what is missing,
  // so a short answer, a moved range or a retry only costs the rest.
  async function load({ids, step, begin, end, signal, progress}) {
    for (;;) {
      if (signal?.aborted) throw Object.assign(new Error('cancelled'), {kind: 'cancelled'});
      const now = Math.floor(clock() / 5) * 5;
      const cells = grid(step, begin, Math.min(end, now));
      if (cells.length > LIMITS.points + 2) throw invalid();
      const missing = new Map(ids.map(id => [id, cells.map((cell, i) => i).filter(i => needs(id, step, cells[i].id))])
        .filter(([, indexes]) => indexes.length));
      const rows = Math.max(1, Math.floor(Math.min(LIMITS.rows, LIMITS.days * DAY / step) / slow));
      const requests = plan(missing, rows);
      progress?.(requests.length);
      const job = requests.pop();
      if (!job) return;
      const part = cells.slice(job.from, job.from + job.count);
      const last = part[part.length - 1];
      const calendar = step >= DAY;
      // The current cell stops at the present.
      const stop = last.next > now ? now : calendar ? date(last.id + step / DAY) : last.next;
      const columns = job.ids.map(id => encodeURIComponent(id)).join(',');
      const reply = await ask(`/query?select=[time.utc.unix,time.local.unix,${columns}]` +
        `&begin=${calendar ? date(part[0].id) : part[0].t}&end=${stop}` +
        `&group=${calendar ? step / DAY + 'd' : step + 's'}&header=yes&limit=${job.count}`, signal);
      if (!Array.isArray(reply?.data)) throw invalid();
      const answered = new Map();
      for (const row of reply.data) {
        if (row.length !== job.ids.length + 2) throw invalid();
        learn(row[0], row[1]);
        const slot = calendar ? Math.floor(row[1] / DAY) : row[0];
        if (calendar) starts.set(slot, row[0]);
        answered.set(slot, row);
      }
      // A reply the meter cut short says where. Leave the rest missing.
      const known = part.filter(cell => answered.has(cell.id) || !(reply.limit <= cell.t));
      if (!known.length) throw Object.assign(new Error('busy'), {kind: 'busy', status: 200, retryAfter: 30});
      for (const {id: slot, next} of known) {
        job.ids.forEach((id, i) => {
          const value = answered.get(slot)?.[i + 2];
          cellsOf(id, step).set(slot, Number.isFinite(value) ? value : null);
          const mark = `${step} ${id} ${slot}`;
          // The log can trail the clock by a few seconds.
          if (next > now - 15) open.set(mark, clock()); else open.delete(mark);
        });
      }
    }
  }

  // Totals for a whole period take one row, which is two log lookups. The
  // period is "d" or "M" for the meter's current day or month, or UTC seconds.
  async function totals(ids, begin, end, signal) {
    const values = [];
    let since;
    for (let i = 0; i < ids.length; i += LIMITS.columns - 2) {
      const part = ids.slice(i, i + LIMITS.columns - 2);
      // Later parts repeat the start of the first in UTC. Midnight may pass in
      // between, and one day must not be added to another.
      const reply = await ask(`/query?select=[time.utc.unix,time.local.unix,${part.map(id => encodeURIComponent(id)).join(',')}]` +
        `&begin=${since ?? begin}&end=${end}&group=all`, signal);
      // No row means that the period began less than five seconds ago.
      if (Array.isArray(reply) && !reply.length && since === undefined) return {since: Math.floor(clock()), values: ids.map(() => 0)};
      const row = reply?.[0];
      if (row?.length !== part.length + 2) throw invalid();
      learn(row[0], row[1]);
      since ??= row[0];
      values.push(...row.slice(2).map(v => Number.isFinite(v) ? v : null));
    }
    return {since, values};
  }

  // Keep finished cells for a reload in the same tab. No names or readings
  // outlive the tab.
  function save() {
    const kept = [...store].map(([id, cells]) => [id, [...cells].filter(([slot]) => !open.has(`${id} ${slot}`))]);
    try { sessionStorage.setItem(drawer, JSON.stringify(kept)); } catch { /* Full or denied. */ }
  }
  addEventListener('pagehide', save);

  return {clock, offset, view, load, totals, patience, save, close() { save(); removeEventListener('pagehide', save); }};
}
