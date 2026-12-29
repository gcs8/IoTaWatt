// All requests to the meter share one queue, including consuming each body.
// Digest is handled by the browser. Never collect or persist login details.
let tail = Promise.resolve();
let guardUntil = 0;
const cooldown = new Map();
// The meter admits light and heavy work separately: a reply with `stats` needs
// more memory than live readings, and a list of names needs no log. A refusal
// of light work also holds the heavy work on that path. The rest of the query
// does not matter, so a refused read cannot return with other arguments.
function lanes(url) {
  const has = name => url.searchParams.has(name);
  const heavy = url.pathname === '/query' ? !has('show') : url.pathname === '/status' && (!url.search || has('stats'));
  return heavy ? [url.pathname, url.pathname + ' heavy'] : [url.pathname];
}
// Older firmware sent 403 for both 423 and 428.
const kinds = {400: 'refused', 401: 'auth', 403: 'forbidden', 423: 'forbidden', 428: 'forbidden', 409: 'conflict', 413: 'too_large', 429: 'busy', 503: 'busy'};
const failure = (kind, status = 0, retryAfter = 0) =>
  Object.assign(new Error(kind), {kind, status, retryAfter});

// Pass an AbortSignal for a read the user can leave behind. The meter stops
// a query when the connection closes. A queued read is never sent.
export function get(path, signal) {
  let sent = false;
  const job = tail.then(async () => {
    if (signal?.aborted) throw failure('cancelled');
    const url = new URL(path, location.origin);
    if (url.origin !== location.origin || url.username || url.password) throw failure('forbidden');
    while (guardUntil > Date.now()) {
      await new Promise(resolve => setTimeout(resolve, guardUntil - Date.now()));
    }
    if (signal?.aborted) throw failure('cancelled');
    // Never sleep in the shared queue for a route-specific refusal. A history
    // request during recovery must leave the live and status routes usable.
    const held = lanes(url);
    const blocked = held.map(lane => cooldown.get(lane)).find(entry => entry?.until > Date.now());
    if (blocked) {
      throw failure('busy', blocked.status, Math.ceil((blocked.until - Date.now()) / 1000));
    }
    for (const lane of held) cooldown.delete(lane);
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), url.pathname === '/query' ? 20000 : 15000);
    const cancel = () => controller.abort();
    signal?.addEventListener('abort', cancel);
    try {
      sent = true;
      const response = await fetch(url, {
        mode: 'same-origin', credentials: 'same-origin', redirect: 'error', cache: 'no-store',
        signal: controller.signal, headers: {'X-IotaWatt-Request': '1'}
      });
      const text = await response.text();
      const {status} = response;
      if (url.pathname === '/config.txt' && status === 404) return null;
      if (!response.ok) {
        let retryAfter = 0;
        if (status === 503 || status === 429) {
          const field = response.headers.get('Retry-After')?.trim();
          const seconds = /^\d+$/.test(field) ? Number(field) : (Date.parse(field) - Date.now()) / 1000;
          retryAfter = Math.min(300, Math.max(0, Number.isNaN(seconds) ? 2 : Math.ceil(seconds)));
          const until = Date.now() + 1000 * retryAfter;
          // webGuard declines all traffic.
          if (status === 503 && ['Busy', 'Busy, try again shortly'].includes(text.trim())) guardUntil = until;
          else cooldown.set(held[held.length - 1], {status, until});
        }
        throw failure(kinds[status] || 'http', status, retryAfter);
      }
      // A blank card can have an empty 200 with a valid config hash.
      if (url.pathname === '/config.txt' && !text.trim()) return null;
      return JSON.parse(text);
    } catch (error) {
      if (error.kind) throw error;
      if (signal?.aborted) throw failure('cancelled');
      throw failure(error instanceof SyntaxError ? 'invalid' : 'offline');
    } finally {
      clearTimeout(timer);
      signal?.removeEventListener('abort', cancel);
    }
  });
  // The meter needs a moment to notice that a connection has closed.
  tail = job.catch(error => sent && error.kind === 'cancelled' ? new Promise(resolve => setTimeout(resolve, 250)) : undefined);
  return job;
}

// Hold the queue for several requests that must not interleave with polls, such
// as a save. The job sends them itself: calling get() from inside would wait
// for its own end.
export function exclusive(job) {
  const run = tail.then(job);
  tail = run.catch(() => {});
  return run;
}

export async function discover() {
  let info;
  try {
    info = await get('/api/v1/info');
    if (!(info?.api >= 1 && info.api_min <= 1 && Array.isArray(info.caps))) throw failure('incompatible');
  } catch (error) {
    if (error.status !== 404) throw error;
    info = {api: 0, caps: []};
  }
  const live = info.caps.includes('live') && info.caps.includes('meta');
  let admin = info.level === 'admin', name;
  if (!live || !admin) {
    // A standalone passwords request can itself challenge a viewer on older firmware.
    try {
      const status = await get('/status?device&passwords');
      name = status.device?.name;
      // Presence is admin-only. The flag inside says whether a password is set.
      admin ||= Boolean(status.passwords);
    } catch (error) {
      // Retry busy or dropped requests, but let viewers proceed if access is denied.
      if (error.kind === 'busy' || error.kind === 'offline') throw error;
    }
  }
  return {info, live, admin, name};
}

// Return the same channel-indexed shape on either API. Only pair active inputs
// with series by position, never use a sparse channel number as a series index.
//
// read.forget() drops the cached names. Call it after a configuration change
// made here: older firmware sends no version, so a new name, phase or script
// would go unnoticed. The next frame has a new `cfg`, also after a reload of
// the tab, whose saved history belongs to the old one. Other tabs of this
// browser hear of it at once. For a change made elsewhere, older firmware is
// asked for its names again once a minute, and once soon after a change made
// here: the meter answers with the old names until it has loaded the new file.
let hear;
export function reader(device) {
  let meta, cfg, series, shape, round = '', renamed = false, drops = 0, due = 0, settled = 0;
  try { round = sessionStorage.getItem('sf.round') || ''; } catch { /* No storage, no saved history. */ }
  const mark = next => {
    round = next;
    try { sessionStorage.setItem('sf.round', round); } catch { /* This page still knows. */ }
  };
  const drop = next => {
    meta = cfg = series = shape = undefined;
    drops++;
    renamed = true;
    settled = Date.now() + 8000;
    mark(next);
  };
  globalThis.removeEventListener?.('storage', hear); // one reader listens, the last
  hear = event => { if (['sf.round'].includes(event.key) && event.newValue) drop(event.newValue); };
  globalThis.addEventListener?.('storage', hear);
  const fetchFrame = async () => {
    if (device.live) {
      let data = await get(meta ? '/api/v1/live' : '/api/v1/live?meta=1');
      if (meta && data.cfg !== cfg) data = await get('/api/v1/live?meta=1');
      if (data.meta || !meta || data.cfg !== cfg) {
        if (!Array.isArray(data.meta?.in) || !Array.isArray(data.meta.out)) throw failure('invalid');
        meta = data.meta;
        cfg = data.cfg;
      }
      if (!Array.isArray(data.in)) throw failure('invalid');
      return {...data, meta};
    }
    if (renamed) {
      renamed = false;
      try { device.name = (await get('/status?device')).device?.name ?? device.name; } catch { /* Keep the name. */ }
    }
    const data = await get('/status?inputs&outputs');
    const outputs = data.outputs || [];
    const signature = JSON.stringify([data.inputs.map(i => [i.channel, 'Vrms' in i]),
      outputs.map(o => [o.name, o.units])]);
    const again = signature === shape;
    const now = Date.now();
    if (!again || now >= due) {
      if (!again) series = shape = undefined;
      due = now < settled ? settled : now + 60000;
      try {
        const list = (await get('/query?show=series'))?.series;
        const whole = Array.isArray(list) && data.inputs.every((_, i) => list[i]?.name) &&
          (!again || outputs.every(o => list.some(x => x?.name === o.name)));
        if (whole) {
          // New names need a new version. The readings just taken stay good.
          if (again && JSON.stringify(list) !== JSON.stringify(series)) mark(' ' + now);
          series = list;
          shape = signature;
        }
      } catch (error) {
        // A blank card or restricted boot can deny history but still serve live data.
        // Known names stay good enough for a minute, but not without a login.
        const refused = ['auth', 'forbidden'].includes(error.kind);
        if (again ? refused : error.status !== 404 && error.kind !== 'busy') throw error;
      }
    }
    const inputs = data.inputs.map((i, index) => ({ch: i.channel, t: 'Vrms' in i ? 'V' : 'P',
      n: series?.[index]?.name || `Input ${i.channel}`}));
    // Resolving provisional names also invalidates the dashboard's wiring,
    // phase legend and totals, even when the channel numbers haven't changed.
    return {legacy: true, cfg: shape ? shape + round : 'pending:' + signature, meta: {name: device.name, in: inputs,
      out: outputs.map(o => ({n: o.name, u: o.units}))}, out: outputs.map(o => o.value),
      // Negative readings that the meter turned around, because the input does not allow them.
      turned: data.inputs.filter(i => i.reversed).map(i => i.channel),
      ...data.stats && {stats: data.stats}, // sent unasked while the SD card is gone
      in: data.inputs.map(i => [i.channel, 'Vrms' in i ? i.Vrms : i.Watts, i.Hz, i.sample_fault, i.Pf])};
  };
  // A read that was under way during forget() could bring the old names back.
  const read = async () => {
    const mine = drops, data = await fetchFrame();
    if (mine === drops) return data;
    meta = cfg = series = shape = undefined;
    return read();
  };
  read.forget = () => {
    drop(' ' + Date.now());
    try { localStorage.setItem('sf.round', round); } catch { /* Other tabs find out within a minute. */ }
  };
  return read;
}

// No interval or catch-up bursts. A visibility change cannot overlap a read
// or reset a pending backoff. A denied request waits for an explicit login.
export function poll(read, cadence, update, failed) {
  let stopped = false, running = false, timer, delay = 0, next = 0;
  function schedule() {
    clearTimeout(timer);
    if (!stopped && !running && !document.hidden) timer = setTimeout(tick, Math.max(0, next - Date.now()));
  }
  async function tick() {
    if (stopped || document.hidden) return;
    running = true;
    let retry = 0;
    try {
      const data = await read();
      delay = 0;
      if (!stopped) update(data);
    } catch (error) {
      if (stopped) return;
      delay = Math.min(30000, 2 * (delay || cadence()));
      if (['auth', 'forbidden', 'incompatible'].includes(error.kind)) stop();
      retry = Math.max(delay, 1000 * (error.retryAfter || 0));
      failed(error, retry, stopped);
    } finally {
      next = Date.now() + (retry || cadence());
      running = false;
      schedule();
    }
  }
  function stop() {
    stopped = true;
    clearTimeout(timer);
    document.removeEventListener('visibilitychange', schedule);
  }
  document.addEventListener('visibilitychange', schedule);
  schedule();
  // Read now rather than at the next interval, but never cut a backoff short.
  stop.wake = () => {
    if (!delay) next = 0;
    schedule();
  };
  return stop;
}

export async function trend(name) {
  if (!/^[a-zA-Z0-9_-]{1,100}$/.test(name)) return [];
  const result = await get(`/query?select=[time.utc.unix,${name}.watts]&begin=s-10m&end=s&group=5s&header=yes&limit=300`);
  return result.data.slice(0, 300).map(row => row[1]);
}

// The first part of a split total resolves both relative times on the meter.
// Never combine it with a later logger tick, or mistake a short reply for zero.
export async function totalRow(ask, columns, begin, end, split, signal, coverage = false) {
  const header = split || coverage;
  const reply = await ask(`/query?select=[time.utc.unix,${columns}]&begin=${begin}&end=${end}&group=all` +
    (header ? '&header=yes&limit=1' : '') + (coverage ? '&coverage=yes' : ''), signal);
  const rows = header ? reply?.data : reply;
  if (!Array.isArray(rows) || rows.length > 1 || rows.length && !Array.isArray(rows[0])) throw failure('invalid');
  let gap;
  if (header) {
    const range = reply.range;
    if (!Array.isArray(range) || range.length !== 2 || !range.every(t => Number.isInteger(t) && t > 0 && t <= 0xffffffff) || reply.limit != null ||
        (rows.length ? range[0] !== rows[0]?.[0] || range[1] <= range[0] : range[0] !== range[1])) throw failure('invalid');
    end = range[1];
    // Older firmware omits the field. A present null means unknown coverage.
    const seconds = reply.measuredSeconds;
    if (coverage && seconds !== undefined) gap = Number.isInteger(seconds) && seconds >= 0 && seconds <= 0xffffffff
      ? end - range[0] - seconds : null;
  }
  return {row: rows[0], end, gap};
}

export async function energy(names, period) {
  if (!names.length || !names.every(n => /^[a-zA-Z0-9_-]{1,100}$/.test(n))) throw failure('invalid');
  const values = [];
  let since, end = 's';
  for (let i = 0; i < names.length; i += 7) {
    const columns = names.slice(i, i + 7).map(n => n + '.wh');
    const part = await totalRow(get, columns.join(','), since ?? (period === 'month' ? 'M' : 'd'), end, !i && names.length > 7);
    const {row} = part;
    if (!row && !i) return names.map(() => 0);
    if (row?.length !== columns.length + 1 || !row.slice(1).every(Number.isFinite) || i && row[0] !== since) throw failure('invalid');
    since = row[0];
    end = part.end;
    values.push(...row.slice(1).map(wh => wh / 1000));
  }
  return values;
}
