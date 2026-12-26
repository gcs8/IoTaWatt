/*! Steadfast Theme API client v1. GPL-3.0-or-later. Contract: Docs/themes.rst */
// Served from flash at /steadfast-api.v1.js and compiled into /recovery.
// The browser answers Digest challenges. Nothing here asks for, sees or stores
// a login. Within v1 this interface only gains exports and options.

// Older firmware sent 403 for both 423 and 428.
const kinds = {401: 'auth', 403: 'forbidden', 423: 'forbidden', 428: 'forbidden', 409: 'conflict', 413: 'too_large', 429: 'busy', 503: 'busy'};
export const failure = (kind, detail = kind, status = 0, retryAfter = 0) =>
  Object.assign(new Error(detail), {kind, status, retryAfter});
// scope.signal stops every wait and request that has no signal of its own.
export const scope = {};
export const sleep = (ms, signal = scope.signal) => new Promise((done, fail) => {
  const stop = () => fail(failure('cancelled', 'Cancelled'));
  if (signal?.aborted) return stop();
  signal?.addEventListener('abort', stop);
  setTimeout(() => { signal?.removeEventListener('abort', stop); done(); }, ms);
});

// The meter handles one request at a time. Hold the queue until the body has
// arrived. A refusal by the overload guard happens before any work, so a read
// can be repeated. A write or a command is never repeated. A command is light,
// so it doesn't wait for a guard that refused a heavy read either.
let tail = Promise.resolve(), guard = 0;
export function send(url, {signal = scope.signal, timeout, headers, ...init} = {}) {
  const job = tail.then(async () => {
    const target = new URL(url, location.href);
    if (target.origin !== location.origin || target.username) throw failure('forbidden');
    const command = target.pathname === '/command';
    const read = !command && (init.method ?? 'GET').toUpperCase() === 'GET';
    for (let tries = 1; ; tries++) {
      await sleep(command ? 0 : Math.max(0, guard - Date.now()), signal);
      const stop = new AbortController();
      const abort = () => stop.abort();
      signal?.addEventListener('abort', abort);
      const timer = setTimeout(abort, timeout || (target.pathname === '/query' ? 20000 : 15000));
      try {
        const reply = await fetch(target, {mode: 'same-origin', cache: 'no-store', redirect: 'error', ...init,
          signal: stop.signal, headers: {...headers, 'X-IotaWatt-Request': '1'}});
        const data = await reply.arrayBuffer();
        const text = new TextDecoder().decode(data);
        if (reply.ok) return {status: reply.status, headers: reply.headers, data, text};
        const wait = Math.min(300, Number(reply.headers.get('Retry-After')) || 2);
        if (reply.status === 503 && text.startsWith('Busy')) {
          guard = Date.now() + 1000 * wait;
          if (read && tries < 4) continue;
        }
        throw failure(kinds[reply.status] || 'http', text.trim().slice(0, 200) || `HTTP ${reply.status}`,
          reply.status, kinds[reply.status] === 'busy' ? wait : 0);
      } catch (error) {
        throw error.kind ? error : signal?.aborted ? failure('cancelled', 'Cancelled') : failure('offline', 'No answer from the device');
      } finally {
        clearTimeout(timer);
        signal?.removeEventListener('abort', abort);
      }
    }
  });
  tail = job.catch(() => {});
  return job;
}
export const get = async (url, init) => {
  const {text} = await send(url, init);
  try { return JSON.parse(text); } catch { throw failure('http', 'Unexpected reply', 200); }
};

// Older firmware has no discovery route. Then use the legacy routes only.
let known;
export async function info(fresh) {
  if (known && !fresh) return known;
  try { known = await get('/api/v1/info'); }
  catch (error) {
    if (error.status !== 404) throw error;
    known = {api: 0, caps: []};
  }
  return known;
}

// Files. Writes stay in the three theme-owned folders unless told otherwise.
function writable(path, unsafe) {
  if (!unsafe && (!/^\/(themes|backup|user)\/./.test(path) || path.includes('..'))) throw failure('forbidden', 'Path not allowed');
}
export async function upload(path, blob, {unsafe, ...init} = {}) {
  writable(path, unsafe);
  const body = new FormData();
  body.append('file', new Blob([blob]), path);
  return send('/edit', {method: 'POST', timeout: 60000, ...init, body});
}
// Some intrusion protection answers an HTTP DELETE by cutting this computer off
// for minutes, so use POST where the firmware takes it.
export async function remove(path, {unsafe, ...init} = {}) {
  writable(path, unsafe);
  const [route, method] = (await info()).caps.includes('remove') ? ['/api/v1/remove', 'POST'] : ['/edit', 'DELETE'];
  return send(`${route}?path=${encodeURIComponent(path)}`, {timeout: 60000, ...init, method});
}
export const list = dir => get('/list?dir=' + encodeURIComponent(dir));

// json is undefined if the stored text doesn't parse, null on a blank card.
export async function loadConfig() {
  const {text, headers} = await send('/config.txt').catch(error => {
    if (error.status === 409) error.message = 'The running settings differ from the stored file. Restart the device, then try again';
    throw error;
  });
  let json = null;
  try { if (text.trim()) json = JSON.parse(text); } catch { json = undefined; }
  return {text, json, sha: headers.get('X-configSHA256')};
}

// Start from the stored tree and apply next, keeping every key next lacks.
// Delete a key by setting it to undefined. Array members pair by channel, then
// name. A rename pairs by position, but only while the length is unchanged and
// with a member that nothing else paired with.
const tree = value => value !== null && typeof value === 'object';
function merge(old, next) {
  if (!tree(old) || !tree(next) || Array.isArray(old) !== Array.isArray(next)) return next;
  if (Array.isArray(next)) {
    const free = new Set(old.keys()), pairs = [];
    const pair = (i, at) => { if (!pairs[i] && free.delete(at)) pairs[i] = old[at]; };
    for (const by of ['channel', 'name']) {
      next.forEach((item, i) => item?.[by] !== undefined && pair(i, old.findIndex((o, at) => free.has(at) && o?.[by] === item[by])));
    }
    if (old.length === next.length) next.forEach((item, i) => pair(i, i));
    return next.map((item, i) => merge(pairs[i], item));
  }
  return Object.fromEntries([...new Set([...Object.keys(old), ...Object.keys(next)])]
    .map(name => [name, Object.hasOwn(next, name) ? merge(old[name], next[name]) : old[name]]));
}

// Keep the five newest copies on the card in admin-only /backup/. Never keep
// one in browser storage: the config holds uploader credentials.
async function backup({text, sha}) {
  const time = new Date().toISOString().replace(/\D/g, '').slice(0, 14);
  const hex = [...atob(sha.replace(/-/g, '+').replace(/_/g, '/')).slice(0, 4)]
    .map(c => c.charCodeAt(0).toString(16).padStart(2, '0')).join('');
  const path = `/backup/config-${time}-${hex}.txt`;
  await upload(path, text);
  return path;
}
// Never before the new config is stored and read back: a removal can cut this
// computer off. It is never a failure either. The next save tries again. One
// file the meter won't remove must not keep the others.
async function prune(newest) {
  try {
    const old = (await list('/backup')).filter(f => f.type === 'file' && /^config-\d{14}-[\da-f]{8}\.txt$/.test(f.name))
      .map(f => '/backup/' + f.name).filter(p => p !== newest).sort();
    for (const name of old.slice(0, -4)) {
      await remove(name, {timeout: 15000}).catch(error => { if (!/^(?:http|conflict)$/.test(error.kind)) throw error; });
    }
  } catch { /* no answer or no login: nothing else would work now */ }
}

// next is an object (merged) or a string (stored exactly). prevSha is the hash
// the edit started from. Errors carry .backup once a copy exists and .saved
// once the meter has accepted the new config.
export async function saveConfig(next, {prevSha, backup: keep = true} = {}) {
  const stored = await loadConfig();
  if (!prevSha || stored.sha !== prevSha) throw failure('conflict', 'The configuration changed. Reload it before saving.');
  if (typeof next !== 'string') {
    if (stored.json === undefined) throw failure('http', 'The stored configuration is not valid JSON');
    next = JSON.stringify(merge(stored.json, next));
  }
  const body = new Blob([next]);
  if (body.size > 16384) throw failure('too_large', 'The configuration exceeds 16 KiB');
  const done = {};
  try {
    if (keep && stored.text) {
      done.step = 'backup';
      done.backup = await backup(stored);
    }
    done.step = 'save';
    await upload('/config+1.txt', body, {unsafe: true, headers: {'X-configSHA256': prevSha}});
    done.saved = true;
    const result = await loadConfig();
    if (result.text !== next) throw failure('http', 'Saved, but the read-back differs');
    if (done.backup) await prune(done.backup);
    return {...result, backup: done.backup};
  } catch (error) { throw Object.assign(error, done); }
}

//#region theme
// The rest is for themes. The recovery build leaves it out.

// The caller's level: admin, user or local. Null on older firmware. Failures
// already carry kind auth (401) or forbidden (423, 428).
export async function auth() { return (await info(true)).level ?? null; }
// Leave the page so the browser reliably asks, then come back.
export const login = () => location.assign('/recovery/login?to=' +
  encodeURIComponent(location.pathname + location.hash));

// At most one request in flight, none while hidden. source is a URL or a
// function returning a promise. Stops by itself when access is denied, so a
// timer never raises a login prompt twice.
export function poll(source, ms, onData, onError) {
  let stopped, running, timer, next = 0, delay = 0;
  const plan = () => {
    clearTimeout(timer);
    if (!stopped && !running && !document.hidden) timer = setTimeout(tick, Math.max(0, next - Date.now()));
  };
  async function tick() {
    running = true;
    let wait = ms;
    try {
      const data = await (typeof source === 'function' ? source() : get(source));
      delay = 0;
      if (!stopped) onData(data);
    } catch (error) {
      delay = Math.min(30000, 2 * (delay || ms));
      wait = error.retryAfter ? 1000 * error.retryAfter : delay;
      if (error.kind === 'auth' || error.kind === 'forbidden') stop();
      onError?.(error);
    }
    running = false;
    next = Date.now() + wait;
    plan();
  }
  function stop() {
    stopped = true;
    clearTimeout(timer);
    document.removeEventListener('visibilitychange', plan);
  }
  document.addEventListener('visibilitychange', plan);
  plan();
  return stop;
}

// One reading as {cfg, meta, in: [[ch, value, ...]], out: [value]}. meta.in has
// {ch, t: 'V' or 'P', n}. meta.out has {n, u}.
let meta, cfg;
export async function live({meta: again} = {}) {
  if ((await info()).caps.includes('live')) {
    let data = await get('/api/v1/live' + (again || !meta ? '?meta=1' : ''));
    if (!data.meta && data.cfg !== cfg) data = await get('/api/v1/live?meta=1');
    if (data.meta) ({meta, cfg} = data);
    return {...data, meta};
  }
  const {inputs, outputs = []} = await get('/status?inputs&outputs');
  const shape = JSON.stringify([inputs.map(i => [i.channel, 'Vrms' in i]), outputs.map(o => [o.name, o.units])]);
  if (again || shape !== cfg) {
    let series = [];
    cfg = shape;
    try { ({series} = await get('/query?show=series')); }
    catch { cfg = undefined; } // e.g. log recovery: number the inputs, ask again next time
    meta = {in: inputs.map((i, n) => ({ch: i.channel, t: 'Vrms' in i ? 'V' : 'P', n: series[n]?.name || `Input ${i.channel}`})),
      out: outputs.map(o => ({n: o.name, u: o.units}))};
  }
  return {legacy: true, cfg: shape, meta, out: outputs.map(o => o.value),
    in: inputs.map(i => 'Vrms' in i ? [i.channel, i.Vrms, i.Hz] : [i.channel, Number(i.Watts), i.Pf])};
}

// A theme that never calls sf.ready() gets a way out after ten seconds.
const sf = window.sf ||= {};
const ready = sf.ready;
const watchdog = setTimeout(() => {
  const box = document.createElement('div');
  box.setAttribute('role', 'alert');
  box.style.cssText = 'position:fixed;inset:auto 0 0;z-index:2147483647;padding:1em;background:#700;color:#fff;font:1rem system-ui';
  box.append('This theme failed to start. ');
  for (const [text, href] of [['Recovery', '/recovery'], ['Switch theme', '/recovery#themes']]) {
    const a = Object.assign(document.createElement('a'), {textContent: text, href});
    a.style.cssText = 'color:#fff;margin-right:1em';
    box.append(a);
  }
  document.body.append(box);
}, 10000);
sf.ready = () => {
  clearTimeout(watchdog);
  ready?.call(sf);
};
//#endregion
