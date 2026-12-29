import {get, discover, reader, poll} from '../../_kit/api.js';
import {fingerprint, readings, wiring} from '../../_kit/power.js';
import {watch, reads} from '../../_kit/uploads.js';
import {since, statusReader} from '../../_kit/status.js';

const MINUTE = 60000;

// One poll loop for the whole page. Views watch it and never ask the meter for
// live data themselves, so every number on screen comes from the same reading.
export function createFeed(cadence) {
  const status = statusReader(get);
  const feed = {
    device: null, frame: null, model: null, last: 0, error: null,
    // More fields follow below: what the meter reports besides its readings.
    turned: status.turned, offset: status.offset, logDate: t => since(t, status.offset),
    // What the meter sends elsewhere, and what others may fetch. Only an admin
    // can compare it with the settings.
    uploads: () => sends.list(feed.clock(), feed.stats?.tier ?? feed.device?.info.tier), reads: [],
    // History for the current configuration. The dashboard opens it.
    log: null,
    // Seconds since 1970 by the meter's clock, which stamps its logs.
    clock: () => Date.now() / 1000 + status.skew,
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
  for (const name of ['stats', 'statsAt', 'missed', 'logs', 'signal', 'network', 'unlocked', 'trust', 'trouble']) Object.defineProperty(feed, name, {enumerable: true, get: () => status[name]});
  const watchers = new Set(), sends = watch(get);
  const first = () => feed.logs?.find(log => log.id === 'History')?.firstkey;
  let read, config, identity, attempts = 0, due = Infinity, old = false;
  let pace = 0, began;

  function tell(reset) {
    old = feed.stale();
    for (const fn of watchers) fn(reset);
  }

  async function sample() {
    if (!feed.device) {
      const device = await discover();
      read = reader(device);
      feed.device = device;
    }
    const data = await read();
    const received = Date.now();
    // Older firmware keeps `cfg` when only a name changes.
    const names = JSON.stringify([data.cfg, data.meta.in, data.meta.out]);
    let reset = !feed.frame || identity !== names;
    identity = names;
    if (reset) {
      if (feed.frame) status.changed();
      config = undefined;
      sends.plan();
      feed.reads = [];
      attempts = 0;
      due = feed.device.admin ? 0 : Infinity;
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
    await status.read(data, feed.device);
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
      status.forget();
      config = undefined;
      forget();
    }
    tell(false);
  }
  return feed;
}
