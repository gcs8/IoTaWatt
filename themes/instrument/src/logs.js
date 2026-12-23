import {createHistory, column} from '../../_kit/history.js';

// What the dashboard reads from the meter's logs, and how often. The row trends
// and the total share one set of rows: twelve hours in five-minute averages.
// They are read once. After that only the newest are, and live readings are
// appended until the log has caught up.
const MINUTE = 60000;
export const HOURS = 12;
const WIDE = 300, FINE = 15; // seconds per cell of 12 hours and of 10 minutes
const count = {[WIDE]: HOURS * 3600 / WIDE, [FINE]: 600 / FINE};
const pause = {fine: 2 * MINUTE, today: 5 * MINUTE, wide: 15 * MINUTE, month: 15 * MINUTE};

export function follow({clock, version, inputs, selected}) {
  const history = createHistory({clock, version});
  const energy = selected.map(row => column(row.name, 'Wh'));
  const metered = energy.length > 0 && energy.every(Boolean);
  const power = new Map(inputs.map(row => [row.ch, column(row.name, row.vt ? 'Volts' : 'Watts')]).filter(([, id]) => id));
  const next = {fine: 0, today: 0, wide: 0, month: 0};
  const read = {[WIDE]: 0, [FINE]: 0}; // when the log was last read, by the meter's clock
  const averages = {[WIDE]: new Map(), [FINE]: new Map()}; // step -> "ch cell" -> live readings
  const sums = {};
  // `over` means that the same question would be refused again.
  let timer, abort, doing, delay = 0, retry = 0, asked = false, over = false, note = 'Reading the log', near = false;

  // A sum belongs to the day or month in which it began on the meter's clock.
  // After midnight it is yesterday's, so drop it and read again.
  const date = local => new Date(local * 1000).toISOString();
  function turn() {
    const now = clock();
    // Until a recent row shows the meter's offset, a clock change can make the
    // date look an hour ahead. Then wait rather than drop a valid sum.
    const present = date(now + history.offset(now) - (history.settled(now) ? 0 : 3600));
    let moved = false;
    for (const [name, length] of [['today', 10], ['month', 7]]) {
      if (!sums[name] || date(sums[name].local).slice(0, length) >= present.slice(0, length)) continue;
      delete sums[name];
      // The clock here can be ahead of the meter's. Do not ask every second.
      next[name] += MINUTE - pause[name];
      moved = true;
    }
    if (moved && abort && !doing && !waiting() && !over) wake(6000);
  }
  const waiting = () => retry > Date.now();
  function wake(least) {
    const soon = Math.min(...Object.keys(next).filter(name => name !== 'fine' || near).map(name => next[name]));
    clearTimeout(timer);
    timer = setTimeout(run, Math.max(least, retry - Date.now(), soon - Date.now()));
  }

  async function add(name, begin, signal) {
    const {since, local, values} = await history.totals(energy, begin, 's', signal);
    asked = true;
    const kwh = values.every(Number.isFinite) ? values.reduce((a, b) => a + b) / 1000 : null;
    sums[name] = {kwh, at: clock(), local};
    // Nothing yet at the start of a day. Look again soon.
    return kwh === 0 && clock() - since < 60 ? MINUTE : 0;
  }

  function window(step) {
    const end = clock();
    return [(Math.floor(end / step) + 1 - count[step]) * step, end];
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
  // A sum needs every part. One missing channel leaves a gap.
  function total(step) {
    const parts = selected.map(row => cells(row.ch, step));
    return parts.length && parts.every(part => part.length) ? parts[0].map((cell, i) => {
      const values = parts.map(part => part[i]?.v);
      return {...cell, v: values.every(Number.isFinite) ? values.reduce((a, b) => a + b) : values.includes(undefined) ? undefined : null};
    }) : [];
  }
  async function fill(step, ids, signal) {
    const [begin, end] = window(step), at = clock();
    await history.load({ids: [...new Set(ids)], step, begin, end, signal, progress: left => {
      asked ||= left > 0;
      publish();
    }});
    read[step] = at;
  }

  const log = {
    show: null, version,
    // Only the visible dashboard reads logs. Leaving it cancels the request.
    active(on) {
      if (!on) {
        stop();
        history.save();
      } else if (!abort && !over) {
        // Coming back does not shorten a wait the meter asked for.
        abort = new AbortController();
        if (retry > Date.now()) timer = setTimeout(run, retry - Date.now());
        else run();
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
          if (!list.has(slot)) for (const old of list.keys()) {
            const at = Number(old.split(' ')[1]);
            if (at < oldest || at > cell) list.delete(old);
          }
          const live = list.get(slot) || {sum: 0, count: 0, from: now};
          // A faulted reading leaves a gap, not a hole to ask the log about.
          if (value !== null) {
            live.sum += value;
            live.count++;
          }
          live.to = now;
          list.set(slot, live);
        }
      }
      publish();
    },
    // The last ten minutes, read only when someone looks at them.
    zoom(on) {
      near = on;
      publish();
      if (!abort || waiting() || over || on && doing === 'fine') return;
      if (on ? next.fine <= Date.now() : doing === 'fine') again();
    },
    close() {
      stop();
      history.close();
    }
  };
  function publish() {
    turn();
    const step = near ? FINE : WIDE, [begin, end] = window(step);
    log.show?.({note, step, begin, end, offset: history.offset, metered, today: sums.today || null, month: sums.month || null,
      total: total(step), trends: new Map([...power.keys()].map(ch => [ch, cells(ch, WIDE)]))});
  }

  const tasks = {
    // Ask only if live readings have left holes.
    fine: signal => total(FINE).filter(cell => cell.v === undefined).length > 3
      && fill(FINE, selected.map(row => power.get(row.ch)).filter(Boolean), signal),
    today: signal => metered && add('today', 'd', signal),
    wide: signal => fill(WIDE, power.values(), signal),
    month: signal => metered && add('month', 'M', signal)
  };
  // One request at a time. Everything waits after a refusal.
  async function run() {
    const {signal} = abort = new AbortController();
    try {
      for (const name of Object.keys(tasks)) {
        if (name === 'fine' && !near || next[name] > Date.now()) continue;
        doing = name;
        asked = false;
        const wait = await tasks[name](signal);
        if (signal.aborted) return;
        next[name] = Date.now() + (wait || pause[name]);
        // Only an answer ends a backoff. Some tasks have nothing to ask.
        if (asked) {
          delay = retry = 0;
          note = '';
        }
        publish();
      }
    } catch (error) {
      if (signal.aborted) return;
      over = ['auth', 'forbidden', 'refused'].includes(error.kind);
      if (over) {
        note = error.kind === 'refused' ? 'The meter refused to read its log. Its configuration may have changed. Reload the page.' : 'Log in to see history';
      } else {
        delay = Math.min(15 * MINUTE, Math.max(2 * delay, MINUTE, 1000 * (error.retryAfter || 0)));
        retry = Date.now() + delay;
        note = `${error.kind === 'busy' ? 'The meter is too busy to read its log' : 'The log could not be read'}. Next try in ${Math.round(delay / MINUTE)} min.`;
      }
      publish();
    }
    doing = undefined;
    if (!over) wake(1000);
  }
  function stop() {
    clearTimeout(timer);
    abort?.abort();
    abort = doing = undefined;
  }
  function again() {
    stop();
    run();
  }
  return log;
}
