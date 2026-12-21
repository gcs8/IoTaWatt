// All requests to the meter share one queue, including consuming each body.
// Digest is handled by the browser. Never collect or persist login details.
let tail = Promise.resolve();
let retryAt = 0;
const kinds = {401: 'auth', 403: 'forbidden', 409: 'conflict', 413: 'too_large', 503: 'busy'};
const failure = (kind, status = 0, retryAfter = 0) =>
  Object.assign(new Error(kind), {kind, status, retryAfter});

export function get(path) {
  const job = tail.then(async () => {
    const url = new URL(path, location.origin);
    if (url.origin !== location.origin || url.username || url.password) throw failure('forbidden');
    while (retryAt > Date.now()) {
      await new Promise(resolve => setTimeout(resolve, Math.min(retryAt - Date.now(), 30000)));
    }
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), url.pathname === '/query' ? 20000 : 15000);
    try {
      const response = await fetch(url, {
        mode: 'same-origin', credentials: 'same-origin', redirect: 'error', cache: 'no-store',
        signal: controller.signal, headers: {'X-IotaWatt-Request': '1'}
      });
      const text = await response.text();
      const {status} = response;
      if (url.pathname === '/config.txt' && status === 404) return null;
      if (!response.ok) {
        let retryAfter = 0;
        if (status === 503) {
          const field = response.headers.get('Retry-After');
          retryAfter = Number(field) || (Date.parse(field) - Date.now()) / 1000 || 2;
          retryAt = Date.now() + 1000 * retryAfter;
        }
        throw failure(kinds[status] || 'http', status, retryAfter);
      }
      // A blank card can have an empty 200 with a valid config hash.
      if (url.pathname === '/config.txt' && !text.trim()) return null;
      return JSON.parse(text);
    } catch (error) {
      if (error.kind) throw error;
      throw failure(error instanceof SyntaxError ? 'invalid' : 'offline');
    } finally {
      clearTimeout(timer);
    }
  });
  tail = job.catch(() => {});
  return job;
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
      if (!admin) admin = status.passwords?.admin === false;
    } catch { /* Missing access information never grants permission. */ }
  }
  return {info, live, admin, name};
}

// Return the same channel-indexed shape on either API. Only pair active inputs
// with series by position, never use a sparse channel number as a series index.
export function reader(device) {
  let meta, cfg, series, shape;
  return async () => {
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
    const data = await get('/status?inputs&outputs');
    const outputs = data.outputs || [];
    const signature = JSON.stringify([data.inputs.map(i => [i.channel, 'Vrms' in i]),
      outputs.map(o => [o.name, o.units])]);
    if (signature !== shape) {
      try { series = (await get('/query?show=series')).series; }
      catch (error) {
        // Restricted boot can deny history while still serving live readings.
        if (![404, 503].includes(error.status)) throw error;
        series = [];
      }
      shape = signature;
    }
    const inputs = data.inputs.map((i, index) => ({ch: i.channel, t: 'Vrms' in i ? 'V' : 'P',
      n: series?.[index]?.name || `Input ${i.channel}`}));
    return {legacy: true, cfg: signature, meta: {name: device.name, in: inputs,
      out: outputs.map(o => ({n: o.name, u: o.units}))}, out: outputs.map(o => o.value),
      in: data.inputs.map(i => [i.channel, 'Vrms' in i ? i.Vrms : i.Watts, i.Hz, i.sample_fault, i.Pf])};
  };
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
    try {
      const data = await read();
      delay = 0;
      if (!stopped) update(data);
    } catch (error) {
      if (stopped) return;
      delay = Math.min(30000, 2 * (delay || cadence()));
      if (['auth', 'forbidden', 'incompatible'].includes(error.kind)) stop();
      failed(error, Math.max(delay, 1000 * (error.retryAfter || 0)), stopped);
    } finally {
      next = Date.now() + (delay || cadence());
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
  return stop;
}

export async function trend(name) {
  if (!/^[a-zA-Z0-9_-]{1,100}$/.test(name)) return [];
  const result = await get(`/query?select=[time.utc.unix,${name}.watts]&begin=s-10m&end=s&group=5s&header=yes&limit=300`);
  return result.data.slice(0, 300).map(row => row[1]);
}

export async function energy(names, period) {
  if (!names.length || !names.every(n => /^[a-zA-Z0-9_-]{1,100}$/.test(n))) throw failure('invalid');
  const values = [];
  for (let i = 0; i < names.length; i += 7) {
    const columns = names.slice(i, i + 7).map(n => n + '.wh');
    const row = (await get(`/query?select=[time.iso,${columns.join(',')}]&begin=${period === 'month' ? 'M' : 'd'}&end=s&group=all`))[0];
    if (row?.length !== columns.length + 1 || !row.slice(1).every(Number.isFinite)) throw failure('invalid');
    values.push(...row.slice(1).map(wh => wh / 1000));
  }
  return values;
}