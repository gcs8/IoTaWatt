// Bounded reads of the meter's logs, with a cache for periods that are over.
//
// The meter samples nothing while it answers a query, and the time it needs
// grows with the number of rows: each row is one log lookup, about 1.6 ms on
// the bench, however long the period it covers. So limit rows, ask for one
// short piece at a time and leave the meter at least as long to itself.
import {get, totalRow} from './api.js';

export const LIMITS = {rows: 144, columns: 8, days: 370, points: 370, pause: 250, kept: 750, cells: 30000};
const DAY = 86400;
export const STEPS = [5, 10, 15, 20, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800, 21600, 43200, DAY, 7 * DAY];
export function stepFor(span, begin, currentFirst) {
  const step = STEPS.find(step => span / step <= 366) || STEPS[STEPS.length - 1];
  return begin < currentFirst ? Math.max(60, step) : step;
}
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

// `clock` returns the meter's time in seconds. `version` must change with
// everything that gives a row its meaning: names, units, formulas, calibration,
// the meter itself and the start of its log.
export function createHistory({clock = () => Date.now() / 1000, version = ''} = {}) {
  const store = new Map(); // "step column" -> Map(cell -> value or null), oldest use first
  const open = new Map();  // "step column cell" -> when an unfinished cell was read
  let starts = new Map();  // day cells: day number -> UTC start reported by the meter
  let spans = [];          // [from, to, offset]: the meter's UTC offset, as its rows show it
  let seen = 0;            // the latest time by the meter's clock
  const drawer = 'sf.history.' + version;
  try {
    // Rows of another configuration or meter are of no use to this one.
    for (const name of Object.keys(sessionStorage)) if (name.startsWith('sf.history.') && name !== drawer) sessionStorage.removeItem(name);
    const saved = JSON.parse(sessionStorage.getItem(drawer));
    if (Array.isArray(saved?.spans)) {
      starts = new Map(saved.starts);
      for (const [id, cells] of saved.cells) store.set(id, new Map(cells));
      ({spans, seen} = saved);
    }
  } catch { /* No storage. Read again. */ }

  const zone = t => -60 * new Date(t * 1000).getTimezoneOffset();
  // Seconds to add to UTC for the meter's wall clock. Every row carries both
  // times, so this does not depend on the browser's zone where rows are known.
  // Elsewhere assume that both zones change their clocks together.
  function offset(t) {
    let best, distance = Infinity;
    for (const span of spans) {
      const d = Math.max(span[0] - t, t - span[1], 0);
      if (d < distance) { best = span; distance = d; }
    }
    if (!best) return zone(t);
    return distance ? best[2] + zone(t) - zone(t < best[0] ? best[0] : best[1]) : best[2];
  }
  // True if the offset at t comes from a row close by, not from a guess. It is
  // a guess if the browser's zone changed its clock since that row.
  const settled = t => spans.some(([from, to]) => t > from - 3 * 3600 && t < to + 3 * 3600 && zone(t) === zone(Math.min(to, Math.max(from, t))));
  function learn(utc, local) {
    const shift = local - utc;
    // A row inside a span contradicts it only after a change of the zone setting.
    spans = spans.filter(([from, to, known]) => known === shift || utc < from || utc > to);
    spans = joined([...spans, [utc, utc, shift]]);
  }
  // Clocks never change twice within 40 days, so nothing hides in between.
  const joined = list => list.map(span => [...span]).sort((a, b) => a[0] - b[0]).reduce((list, span) => {
    const last = list[list.length - 1];
    if (last && last[2] === span[2] && span[0] - last[1] < 40 * DAY) last[1] = Math.max(last[1], span[1]);
    else list.push(span);
    return list;
  }, []);
  // The meter's date must be known before asking for days. This answer comes
  // from its clock alone and reads no log.
  async function locate(signal) {
    if (settled(clock())) return;
    const reply = await ask('/query?select=[time.local.unix]&begin=s-5s&end=s&group=all&header=yes', signal);
    if (!Number.isFinite(reply?.data?.[0]?.[0])) throw invalid();
    learn(reply.range[0], reply.data[0][0]);
  }
  const midnight = day => { const guess = day * DAY - offset(day * DAY); return day * DAY - offset(guess); };

  // If the meter's clock was ahead and has been set back, the cells from then
  // on were read before they happened.
  function rewind() {
    const now = clock();
    if (now < seen - 30) {
      for (const [name, cells] of store) {
        const step = parseInt(name);
        for (const slot of [...cells.keys()]) {
          const end = step < DAY ? slot + step : (slot + step / DAY) * DAY - offset(slot * DAY);
          if (end <= now) continue;
          cells.delete(slot);
          open.delete(`${name} ${slot}`);
        }
      }
      spans = spans.filter(([from]) => from <= now).map(([from, to, shift]) => [from, Math.min(to, now), shift]);
      seen = now;
    }
    seen = Math.max(seen, now);
  }
  // Keep about two screens of cells around the period in use, and forget the
  // columns that were used longest ago. A page can stay open for weeks.
  function trim(names, from, to) {
    const middle = (from + to) / 2;
    for (const name of names) {
      const cells = store.get(name);
      if (cells.size > LIMITS.kept) {
        const far = [...cells.keys()].sort((a, b) => Math.abs(b - middle) - Math.abs(a - middle));
        for (const slot of far.slice(0, cells.size - LIMITS.kept)) {
          cells.delete(slot);
          open.delete(`${name} ${slot}`);
        }
      }
      store.delete(name);
      store.set(name, cells);
    }
    let count = [...store.values()].reduce((sum, list) => sum + list.size, 0);
    for (const [old, list] of store) {
      if (count <= LIMITS.cells || names.includes(old)) break;
      for (const slot of list.keys()) open.delete(`${old} ${slot}`);
      count -= list.size;
      store.delete(old);
    }
    for (const day of starts.keys()) {
      if (starts.size <= 2 * LIMITS.kept) break;
      starts.delete(day);
    }
  }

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
    rewind();
    const cells = cellsOf(id, step);
    return grid(step, begin, Math.min(end, clock())).map(({id: slot, t, next}) => ({t, next, v: cells.get(slot)}));
  }

  // Fill a range in the cache. Every pass plans again from what is missing,
  // so a short answer, a moved range or a retry only costs the rest.
  async function load({ids, step, begin, end, signal, progress}) {
    // Cells of two hours and more depend on the meter's wall clock.
    if (step > 3600) await locate(signal);
    for (;;) {
      rewind();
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
      if (!job) {
        if (cells.length) trim(ids.map(id => `${step} ${id}`), cells[0].id, cells[cells.length - 1].id);
        return;
      }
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
      // The meter sends a row for every group, empty or not, unless it ran out
      // of time. Then only what it sent is known.
      const known = reply.limit ? part.filter(cell => answered.has(cell.id)) : part;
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
  // `local` is the meter's wall clock at the start: compare its date with the
  // date now to tell whether the totals still belong to today.
  async function totals(ids, begin, end, signal, coverage = false) {
    const values = [];
    let since, local, gap;
    for (let i = 0; i < ids.length; i += LIMITS.columns - 2) {
      const part = ids.slice(i, i + LIMITS.columns - 2);
      const columns = 'time.local.unix,' + part.map(id => encodeURIComponent(id)).join(',');
      const reply = await totalRow(ask, columns, since ?? begin, end, !i && part.length < ids.length, signal, !i && coverage);
      if (!i) gap = reply.gap;
      const {row} = reply;
      end = reply.end;
      // No row means that the period began less than five seconds ago.
      if (!row && since === undefined) {
        const now = Math.floor(clock());
        return {since: now, local: now + offset(now), values: ids.map(() => 0)};
      }
      if (row?.length !== part.length + 2 || i && (row[0] !== since || row[1] !== local)) throw invalid();
      learn(row[0], row[1]);
      since ??= row[0];
      local ??= row[1];
      values.push(...row.slice(2).map(v => Number.isFinite(v) ? v : null));
    }
    return {since, local, values, gap};
  }

  // Keep finished cells for a reload in the same tab. No names or readings
  // outlive the tab. Two pages of a theme can each have a history of the same
  // version, so add to what the other one left instead of replacing it.
  function save() {
    rewind();
    const kept = new Map([...store].map(([id, cells]) => [id, new Map([...cells].filter(([slot]) => !open.has(`${id} ${slot}`)))]));
    let cells = [...kept], days = starts, shifts = spans;
    try {
      const other = JSON.parse(sessionStorage.getItem(drawer));
      // Not if the meter's clock was set back or its zone changed since.
      if (other && other.seen <= clock() + 30 && other.spans.every(([from, to, shift]) => spans.every(span => span[2] === shift || span[0] > to || span[1] < from))) {
        let room = LIMITS.cells - cells.reduce((sum, [, list]) => sum + list.size, 0);
        const rest = [];
        for (const [id, list] of other.cells.reverse()) {
          const own = kept.get(id) ?? new Map();
          for (const [slot, value] of list.sort((a, b) => b[0] - a[0])) {
            if (own.size >= LIMITS.kept || room <= 0) break;
            if (own.has(slot)) continue;
            own.set(slot, value);
            room--;
          }
          if (!kept.has(id) && own.size) rest.unshift([id, own]);
        }
        cells = [...rest, ...cells];
        days = new Map([...other.starts, ...starts]);
        shifts = joined([...spans, ...other.spans]);
      }
    } catch { /* Nothing usable there. */ }
    try {
      sessionStorage.setItem(drawer, JSON.stringify({spans: shifts, seen, starts: [...days], cells: cells.map(([id, list]) => [id, [...list]])}));
    } catch { /* Full or denied. */ }
  }
  addEventListener('pagehide', save);

  // How many entries are held, to check that it stays flat.
  const size = () => [...store.values()].reduce((sum, cells) => sum + cells.size, open.size + starts.size + spans.length);
  return {clock, offset, settled, view, load, totals, patience, save, size, close() { save(); removeEventListener('pagehide', save); }};
}
