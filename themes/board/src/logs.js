import {createHistory, column} from '../../_kit/history.js';

// What the dashboard reads from the logs, and how often.
//
// The small graphs and the trend share one set of rows: twelve hours in five
// minute averages. Ten minutes would halve the rows, but a kettle or a
// toaster runs for less than five and would lose half its height. The rows
// are read once. After that only the newest are, and live readings fill in.
const MINUTE = 60000;
export const HOURS = 12;
const WIDE = 300, FINE = 15, NEAR = 600; // seconds: a cell of 12 h, a cell of 10 min, 10 min
const due = {day: 5 * MINUTE, trend: 15 * MINUTE, month: 15 * MINUTE, close: 2 * MINUTE};

export function follow({clock, version, inputs, selected, update}) {
  const history = createHistory({clock, version});
  const circuits = inputs.filter(i => !i.vt).map(i => ({ch: i.ch, id: column(i.name, 'Wh')})).filter(i => i.id);
  const wanted = selected.map(i => column(i.name, 'Wh'));
  const power = new Map(inputs.map(i => [i.ch, column(i.name, i.vt ? 'Volts' : 'Watts')]).filter(([, id]) => id));
  const next = {day: 0, trend: 0, month: 0, close: 0};
  const read = {[WIDE]: 0, [FINE]: 0}; // when the log was last read, by the meter's clock
  const averages = {[WIDE]: new Map(), [FINE]: new Map()}; // step -> "ch cell" -> {sum, count, from, to} of live readings
  const today = new Map();
  let dayGap, monthGap;
  let month = null, dayStart, monthStart, running = false, timer, abort, delay = 0, retry = 0, asked = false, refused = false, note = "Reading the meter's logs…", close = false;

  function window(step) {
    const end = clock(), cells = step === WIDE ? HOURS * 3600 / WIDE : NEAR / FINE;
    return [(Math.floor(end / step) + 1 - cells) * step, end];
  }
  // Finished cells come from the log. For newer ones take whichever covers more
  // of the cell: the log at the last read, or the live readings of this page.
  function cells(ch, step) {
    const id = power.get(ch);
    return id ? history.view(id, step, ...window(step)).map(cell => {
      const live = averages[step].get(`${ch} ${cell.t}`);
      if (!live || cell.v !== undefined && cell.next <= read[step]) return cell;
      if (Number.isFinite(cell.v) && live.to - live.from <= read[step] - cell.t) return cell;
      return {...cell, v: live.count ? live.sum / live.count : null};
    }) : [];
  }
  function total(step) {
    const parts = selected.map(i => cells(i.ch, step));
    return parts.length && parts.every(part => part.length) ? parts[0].map((cell, i) => {
      const values = parts.map(part => part[i]?.v);
      // A sum needs every part. One missing input leaves a gap.
      const v = values.every(Number.isFinite) ? values.reduce((a, b) => a + b) : values.includes(undefined) ? undefined : null;
      return {...cell, v};
    }) : [];
  }
  const waiting = () => retry > Date.now();
  // Totals belong to the day and month in which they began on the meter's
  // clock. After midnight they are yesterday's, so drop them and read again.
  function turn() {
    const now = clock();
    // Until a recent row shows the meter's offset, a clock change can make the
    // date look an hour ahead. Then wait rather than drop a valid total.
    const date = local => new Date(local * 1000).toISOString();
    const present = date(now + history.offset(now) - (history.settled(now) ? 0 : 3600));
    let moved = false;
    // The clock here can be ahead of the meter's. Do not ask every second.
    const soon = last => { moved = true; return Math.max(0, last + MINUTE); };
    if (dayStart !== undefined && date(dayStart).slice(0, 10) < present.slice(0, 10)) {
      today.clear();
      dayStart = dayGap = undefined;
      next.day = soon(next.day - due.day);
    }
    if (monthStart !== undefined && date(monthStart).slice(0, 7) < present.slice(0, 7)) {
      month = null;
      monthStart = monthGap = undefined;
      next.month = soon(next.month - due.month);
    }
    if (moved && abort && !running && !waiting() && !refused) {
      clearTimeout(timer);
      timer = setTimeout(run, Math.max(6000, next.day - Date.now()));
    }
  }
  function publish() {
    turn();
    const step = close ? FINE : WIDE;
    const [begin, end] = window(step);
    const day = selected.map(i => today.get(i.ch));
    update({note, step, begin, end, offset: history.offset, today, month, dayGap, monthGap, total: total(step),
      trends: new Map([...power.keys()].map(ch => [ch, cells(ch, WIDE)])),
      day: day.length && day.every(Number.isFinite) ? day.reduce((a, b) => a + b) : null});
  }
  async function fill(step, ids, signal) {
    const [begin, end] = window(step);
    const at = clock();
    await history.load({ids: [...new Set(ids)], step, begin, end, signal, progress: left => { asked ||= left > 0; publish(); }});
    read[step] = at;
  }

  const tasks = {
    async day(signal) {
      const result = await history.totals(circuits.map(i => i.id), 'd', 's', signal, true);
      dayGap = result.gap;
      if (circuits.length) { asked = true; dayStart = result.local; }
      result.values.forEach((wh, i) => today.set(circuits[i].ch, wh === null ? null : wh / 1000));
    },
    trend: signal => fill(WIDE, power.values(), signal),
    async month(signal) {
      if (!wanted.length || !wanted.every(Boolean)) return;
      const {local, values, gap} = await history.totals(wanted, 'M', 's', signal, true);
      monthGap = gap;
      asked = true;
      monthStart = local;
      month = values.every(Number.isFinite) ? values.reduce((a, b) => a + b, 0) / 1000 : null;
    },
    // Only on request, and only if live readings have left holes.
    async close(signal) {
      if (close && total(FINE).filter(cell => cell.v === undefined).length > 3) {
        await fill(FINE, selected.map(i => power.get(i.ch)).filter(Boolean), signal);
      }
    }
  };
  async function run() {
    const {signal} = abort = new AbortController();
    running = true;
    try {
      for (const task of Object.keys(tasks)) {
        if (next[task] > Date.now()) continue;
        asked = false;
        await tasks[task](signal);
        if (signal.aborted) return;
        next[task] = Date.now() + due[task];
        // Only an answer ends a backoff. Some tasks have nothing to ask.
        if (asked) { delay = retry = 0; note = ''; }
        publish();
      }
    } catch (error) {
      if (signal.aborted) return;
      if (['auth', 'forbidden'].includes(error.kind)) {
        note = 'Log in to see energy and history.';
        running = false;
        return publish();
      }
      if (error.kind === 'refused') {
        // The same question would get the same answer.
        note = 'The meter refused a history query. Its configuration may have changed. Reload the page.';
        running = false;
        refused = true;
        return publish();
      }
      delay = Math.min(15 * MINUTE, Math.max(2 * delay, MINUTE, 1000 * (error.retryAfter || 0)));
      note = `${error.kind === 'busy' ? 'The meter is too busy to read its logs' : 'The logs could not be read'}. Next try in ${Math.round(delay / MINUTE)} min.`;
      retry = Date.now() + delay;
      publish();
    }
    running = false;
    timer = setTimeout(run, Math.max(1000, retry - Date.now(), Math.min(...Object.values(next)) - Date.now()));
  }
  function pause() {
    clearTimeout(timer);
    abort?.abort();
    abort = undefined;
    running = false;
  }
  return {
    // Only the visible dashboard reads logs. Leaving it cancels the request
    // and hands the rows to Graphs, which uses the same five minute cells.
    active(on) {
      if (!on) {
        pause();
        history.save();
      }
      else if (!abort && power.size && !refused) {
        // Coming back does not shorten a wait the meter asked for.
        if (retry > Date.now()) {
          abort = new AbortController();
          timer = setTimeout(run, retry - Date.now());
        } else run();
      }
    },
    live(rows) {
      const now = clock();
      for (const step of [WIDE, FINE]) {
        const cell = Math.floor(now / step) * step, list = averages[step], [oldest] = window(step);
        for (const {ch, value} of rows) {
          const slot = `${ch} ${cell}`;
          // By age, not by count: a sleeping computer skips many cells. The
          // meter's clock can also be set back.
          if (!list.has(slot)) for (const name of list.keys()) {
            const at = Number(name.split(' ')[1]);
            if (at < oldest || at > cell) list.delete(name);
          }
          const live = list.get(slot) || {sum: 0, count: 0, from: now, to: now};
          // A faulted reading leaves a gap, not a hole to ask the log about.
          if (value !== null) { live.sum += value; live.count++; }
          live.to = now;
          list.set(slot, live);
        }
      }
      publish();
    },
    zoom(on) {
      close = on;
      publish();
      // A backoff applies to every kind of read.
      if (on && !waiting() && !refused && abort) { pause(); next.close = 0; run(); }
    },
    size: () => history.size() + averages[WIDE].size + averages[FINE].size,
    close() { pause(); history.close(); }
  };
}
