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
  const averages = new Map(); // "step ch cell" -> [sum, count] of live readings
  const today = new Map();
  let month = null, since, monthSince, running = false, timer, abort, delay = 0, note = "Reading the meter's logs…", close = false;

  function window(step) {
    const end = clock(), cells = step === WIDE ? HOURS * 3600 / WIDE : NEAR / FINE;
    return [(Math.floor(end / step) + 1 - cells) * step, end];
  }
  // Finished cells come from the log. Newer ones are averages of what this
  // page has seen live, until the next read replaces them.
  function cells(ch, step) {
    const id = power.get(ch);
    return id ? history.view(id, step, ...window(step)).map(cell => {
      const mean = averages.get(`${step} ${ch} ${cell.t}`);
      return mean && (cell.v === undefined || cell.next > read[step]) ? {...cell, v: mean[0] / mean[1]} : cell;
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
  // Totals belong to the day and month in which they began on the meter's
  // clock. After midnight they are yesterday's, so drop them and read again.
  function turn() {
    const date = t => new Date((t + history.offset(t)) * 1000).toISOString();
    const now = date(clock());
    let moved = false;
    // The clock here can be ahead of the meter's. Do not ask every second.
    const soon = last => { moved = true; return Math.max(0, last + MINUTE); };
    if (since !== undefined && date(since).slice(0, 10) !== now.slice(0, 10)) {
      today.clear();
      since = undefined;
      next.day = soon(next.day - due.day);
    }
    if (monthSince !== undefined && date(monthSince).slice(0, 7) !== now.slice(0, 7)) {
      month = null;
      monthSince = undefined;
      next.month = soon(next.month - due.month);
    }
    if (moved && abort && !running && !delay) {
      clearTimeout(timer);
      timer = setTimeout(run, Math.max(6000, next.day - Date.now()));
    }
  }
  function publish() {
    turn();
    const step = close ? FINE : WIDE;
    const [begin, end] = window(step);
    const day = selected.map(i => today.get(i.ch));
    update({note, step, begin, end, offset: history.offset, since, today, month, total: total(step),
      trends: new Map([...power.keys()].map(ch => [ch, cells(ch, WIDE)])),
      day: day.length && day.every(Number.isFinite) ? day.reduce((a, b) => a + b) : null});
  }
  async function fill(step, ids, signal) {
    const [begin, end] = window(step);
    const at = clock();
    await history.load({ids: [...new Set(ids)], step, begin, end, signal, progress: publish});
    read[step] = at;
  }

  const tasks = {
    async day(signal) {
      const result = await history.totals(circuits.map(i => i.id), 'd', 's', signal);
      since = result.since;
      result.values.forEach((wh, i) => today.set(circuits[i].ch, wh === null ? null : wh / 1000));
    },
    trend: signal => fill(WIDE, power.values(), signal),
    async month(signal) {
      if (!wanted.length || !wanted.every(Boolean)) return;
      const {since: start, values} = await history.totals(wanted, 'M', 's', signal);
      monthSince = start;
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
        await tasks[task](signal);
        if (signal.aborted) return;
        next[task] = Date.now() + due[task];
        delay = 0;
        note = '';
        publish();
      }
    } catch (error) {
      if (signal.aborted) return;
      if (['auth', 'forbidden'].includes(error.kind)) {
        note = 'Log in to see energy and history.';
        running = false;
        return publish();
      }
      delay = Math.min(15 * MINUTE, Math.max(2 * delay, MINUTE, 1000 * (error.retryAfter || 0)));
      note = `${error.kind === 'busy' ? 'The meter is too busy to read its logs' : 'The logs could not be read'}. Next try in ${Math.round(delay / MINUTE)} min.`;
      publish();
    }
    running = false;
    timer = setTimeout(run, delay || Math.max(1000, Math.min(...Object.values(next)) - Date.now()));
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
      else if (!abort && circuits.length) run();
    },
    live(rows) {
      for (const step of [WIDE, FINE]) {
        const cell = Math.floor(clock() / step) * step;
        for (const {ch, value} of rows) {
          if (value === null) continue;
          const slot = `${step} ${ch} ${cell}`;
          const mean = averages.get(slot) || [0, 0];
          averages.set(slot, [mean[0] + value, mean[1] + 1]);
          averages.delete(`${step} ${ch} ${cell - 200 * step}`);
        }
      }
      publish();
    },
    zoom(on) {
      close = on;
      publish();
      // A backoff applies to every kind of read.
      if (on && !delay && abort) { pause(); next.close = 0; run(); }
    },
    close() { pause(); history.close(); }
  };
}
