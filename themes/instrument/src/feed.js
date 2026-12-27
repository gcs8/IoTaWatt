import {get, discover, reader, poll} from '../../_kit/api.js';
import {fingerprint, readings, wiring} from '../../_kit/power.js';
import {watch, reads} from '../../_kit/uploads.js';

const MINUTE = 60000;

// One poll loop for the whole page. Views watch it and never ask the meter for
// live data themselves, so every number on screen comes from the same reading.
export function createFeed(cadence) {
  const feed = {
    device: null, frame: null, model: null, logs: null, signal: null, last: 0, error: null,
    // The last answer to /status?stats, when it came, and failures since.
    stats: null, statsAt: 0, missed: 0,
    // What the meter sends elsewhere, and what others may fetch. Only an admin
    // can compare it with the settings.
    uploads: () => sends.list(feed.clock(), feed.stats?.tier ?? feed.device?.info.tier), reads: [],
    // History for the current configuration. The dashboard opens it.
    log: null,
    // Seconds since 1970 by the meter's clock, which stamps its logs.
    clock: () => Date.now() / 1000 + skew,
    // Everything that gives a row in the logs its meaning, as far as this
    // browser can read it. A viewer cannot see formulas or calibration. The
    // Current log is no mark: once full, its first row moves every 5 seconds.
    version: () => fingerprint([feed.device.name, identity, feed.frame.meta.name, config?.mark, first()]),
    // A shorter interval counts from the next reading on.
    stale: () => Boolean(feed.frame) && Date.now() - feed.last > Math.max(pace, cadence()) + 5000,
    watch(fn) {
      watchers.add(fn);
      return () => watchers.delete(fn);
    },
    start() {
      feed.stop = poll(sample, cadence, update, failed);
      setInterval(() => { if (feed.stale() !== old) tell(false); }, 1000);
    }
  };
  const watchers = new Set(), sends = watch(get);
  const first = () => feed.logs?.find(log => log.id === 'History')?.firstkey;
  let read, config, identity, attempts = 0, due = Infinity, skew = 0, old = false;
  let statsDue = 0, statsDelay = 0, uptime, pace = 0, began;

  function tell(reset) {
    old = feed.stale();
    for (const fn of watchers) fn(reset);
  }

  // The statistics take the meter some work, so read them every few minutes.
  // They are the only place where older firmware reports card and log faults.
  // A failed read stays due, with a growing pause.
  async function statistics(timed) {
    try {
      const {stats} = await get('/status?stats');
      if (!stats) throw Object.assign(new Error('invalid'), {kind: 'invalid'});
      Object.assign(feed, {stats, statsAt: Date.now(), missed: 0});
      statsDelay = 0;
      statsDue = Date.now() + 5 * MINUTE;
      if (!timed && stats.currenttime) skew = stats.currenttime - Date.now() / 1000;
    } catch (error) {
      feed.missed++;
      statsDelay = Math.min(5 * MINUTE, Math.max(2 * statsDelay, MINUTE / 4, 1000 * (error.retryAfter || 0)));
      statsDue = ['auth', 'forbidden'].includes(error.kind) ? Infinity : Date.now() + statsDelay;
      return;
    }
    try {
      const status = await get('/status?wifi&datalogs');
      feed.signal = status.wifi?.RSSI;
      feed.logs = status.datalogs;
    } catch { /* Not on every firmware. */ }
  }

  async function sample() {
    if (!feed.device) {
      const device = await discover();
      read = reader(device);
      feed.device = device;
    }
    const data = await read();
    const received = Date.now();
    if (data.t) skew = data.t - received / 1000;
    // Older firmware keeps `cfg` when only a name changes.
    const names = JSON.stringify([data.cfg, data.meta.in, data.meta.out]);
    let reset = !feed.frame || identity !== names;
    identity = names;
    if (reset) {
      config = undefined;
      sends.plan();
      feed.reads = [];
      attempts = 0;
      due = feed.device.admin && data.meta.in.length ? 0 : Infinity;
    }
    // The wiring is optional. Try it with a live poll, at most three times.
    if (received >= due) {
      due = Infinity;
      attempts++;
      try {
        const tree = await get('/config.txt');
        if (tree) {
          config = wiring(tree);
          sends.plan(tree);
          feed.reads = reads(tree);
          reset = true;
        }
      } catch (error) {
        if (attempts < 3 && ['busy', 'offline'].includes(error.kind)) {
          due = Date.now() + Math.max(Math.min(MINUTE / 2, cadence() * 2 ** attempts), 1000 * error.retryAfter);
        }
      }
    }
    const restarted = data.up < uptime;
    uptime = data.up;
    // What the meter said before a restart is no longer true.
    if (restarted) {
      Object.assign(feed, {stats: null, statsAt: 0, signal: null, logs: null});
      statsDelay = 0;
    }
    if (data.stats) {
      // Some firmware adds them to a reading while the card is missing.
      Object.assign(feed, {stats: {...feed.stats, ...data.stats}, statsAt: received, missed: 0});
      statsDelay = 0;
      statsDue = received + 5 * MINUTE;
    } else if (!statsDelay && (restarted || feed.frame?.stats || feed.frame && !feed.frame.in.length !== !data.in.length)) {
      // A restart, or a card that came or went and took the inputs with it.
      statsDue = 0;
    }
    if (Date.now() >= statsDue) await statistics(data.t);
    if (/^(#\/?|#\/status)?$/.test(location.hash ?? '')) await sends.read(data.t ?? feed.clock());
    return {data, reset, received};
  }

  function update({data, reset, received}) {
    Object.assign(feed, {frame: data, model: readings(data, config), last: received, error: null});
    // Or the log was deleted, or is another meter's. To learn where it starts
    // is not a change, and neither is the first row of a new one.
    const start = first() ?? began;
    if (reset) forget();
    if (began && start !== began) {
      forget();
      // Closing stored the old rows. They belong to no log any more.
      try {
        for (const name of Object.keys(sessionStorage)) if (name.startsWith('sf.history.')) sessionStorage.removeItem(name);
      } catch { /* No storage. */ }
    }
    began = start;
    pace = cadence();
    tell(reset);
    feed.log?.live(feed.model.inputs);
  }
  // The channels or the scope of the total may differ from here on.
  function forget() {
    feed.log?.close();
    feed.log = null;
  }

  function failed(error, delay, stopped) {
    feed.error = {kind: error.kind, until: Date.now() + delay, stopped};
    if (['auth', 'forbidden'].includes(error.kind)) {
      Object.assign(feed, {frame: null, model: null, reads: []});
      sends.forget();
      config = undefined;
      forget();
    }
    tell(false);
  }
  return feed;
}
