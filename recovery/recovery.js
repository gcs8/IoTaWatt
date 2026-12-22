import {failure, get, info, list, loadConfig, remove, saveConfig, scope, send, sleep, upload} from '/steadfast-api.v1.js';

// Everything the meter or a theme reports is untrusted. It reaches the page as
// text nodes only, and an id or path is checked before it becomes a URL.
const $ = id => document.getElementById(id);
const el = (tag, props, ...children) => {
  const node = Object.assign(document.createElement(tag), props);
  node.append(...children);
  return node;
};
const say = text => { $('note').textContent = text; };

// One thing at a time: start-up reads, then what the user asks for. An action
// stops the reads and they go on after it. Only Restart may stop an action, and
// it asks by name first. Buttons stay enabled so keyboard focus isn't lost.
const todo = [];
let busy = '', risk, job = new AbortController(), running;
function run(name, action, danger = 'It may stay half done.', force) {
  if (busy && !force) return;
  job.abort();
  job = new AbortController();
  busy = name;
  risk = danger;
  document.body.setAttribute('aria-busy', 'true');
  running = work(job.signal, action, running);
}
async function work(signal, action, before) {
  await before; // it sees the abort and ends, so the new signal can't revive it
  scope.signal = signal;
  say('');
  try { await action(); }
  catch (error) {
    say((error.saved ? 'Saved, but not confirmed: ' : 'Failed: ') + error.message +
      (error.kind === 'auth' ? '. Log in again.' : '') + (error.backup ? `. Previous copy: ${error.backup}` : ''));
    if (error.kind === 'auth') $('viewer').hidden = false;
  }
  if (signal.aborted) return;
  document.body.removeAttribute('aria-busy');
  busy = '';
  while (todo.length) {
    const [what, step] = todo[0];
    try { await step(); }
    catch (error) {
      if (signal.aborted) return;
      say(`${$('note').textContent} ${what} unavailable: ${error.message}.`.trim());
    }
    todo.shift();
    if (signal.aborted) return;
  }
}
// The action is done. A failed refresh must not make it look like a failure.
async function refresh(what, step) {
  try { await step(); } catch { todo.unshift([what, step]); }
}
const named = (node, name) => {
  node.setAttribute('aria-label', `${node.textContent}: ${name}`);
  return node;
};
const button = (text, name, action, danger) => named(el('button', {type: 'button', onclick: () => run(`${text}: ${name}`, action, danger)}, text), name);
const link = (text, name, href, props) => named(el('a', {href, ...props}, text), name);
// Names from a package end up in confirm(). Keep them short, on one line and
// unable to close the quotes around them.
const plain = text => String(text ?? '').replace(/\p{C}/gu, ' ').replace(/["“”]/g, "'").slice(0, 60);
const on = (id, action, danger) => { $(id).onclick = () => run($(id).textContent, action, danger); };
const configRisk = 'The new configuration may not be saved.';
const chosen = id => {
  const file = $(id).files[0];
  if (!file) throw failure('input', 'Choose a file first');
  return file;
};
function download(name, text) {
  const href = URL.createObjectURL(new Blob([text]));
  el('a', {href, download: name}).click();
  setTimeout(() => URL.revokeObjectURL(href), 1000);
}

// ---- Health ----

const reasons = {
  forced_recovery: 'Recovery was requested.',
  missing: 'The selected theme is missing or incomplete, so another one is shown.',
  boot_tier: 'The device is in safe mode. It shows the built-in UI until it leaves safe mode.',
  no_sd: 'The SD card is missing or not ready. Repairs need the card. Reload this page to check again.',
};
const pick = (names, i) => names[i] ?? `Code ${i}`;
let device, mode;
async function health() {
  const reply = await get('/status?stats'), s = reply.stats;
  mode = reply.update_mode;
  let radio;
  if (s.sd_ok) try { radio = (await get('/status?wifi')).wifi; } catch (error) { if (error.kind === 'cancelled') throw error; } // optional
  show(s, radio);
  if (typeof s.sd_ok === 'boolean') repairs(s.sd_ok);
}
// The reads behind the repairs would prompt a viewer and fail without a card.
// Queue them, after Health, only when the repairs appear.
function repairs(card) {
  const {hidden} = $('repairs');
  $('repairs').hidden = device.level !== 'admin' || !card;
  if (card && device.theme.reason === 'no_sd') $('why').hidden = true; // it is ready now
  if ($('repairs').hidden) todo.length = 1;
  else if (hidden) todo.push(['Themes', async () => {
    await themes();
    if (location.hash === '#themes') $('themes').scrollIntoView();
  }], ['Login state', access], ['Message log', async () => {
    $('log').textContent = (await send('/iotawatt/iotamsgs.txt?textpos=-2048')).text;
    $('messages').hidden = false;
  }]);
}
function show(s, radio) {
  const kib = n => `${(n / 1024).toFixed(1)} KiB`;
  // Short of memory, the device sends no other reading than that.
  const rows = typeof s.runseconds !== 'number' ? {Memory: 'Low. The device left out its other readings. A restart may help.'} : {
    'Boot tier': pick(['Normal', 'Safe mode', 'Query trial', 'Uploader trial'], s.tier),
    'Last reset': pick(['Power on', 'Hardware watchdog', 'Exception', 'Software watchdog', 'Restart', 'Deep sleep', 'Reset pin'], s.reset_reason),
    Uptime: `${Math.floor(s.runseconds / 86400)} d ${Math.floor(s.runseconds / 3600) % 24} h ${Math.floor(s.runseconds / 60) % 60} min`,
    'SD card': !s.sd_ok ? 'Missing or not ready' : s.sd_readonly ? 'Read only' : 'Ready',
    'Data log': s.log_failed ? 'Failed' : pick(['Waiting', 'Recording', 'Stalled', 'Degraded', 'Offline'], s.storage_state),
    ...(s.history_damaged && {'Energy history': 'Damaged file set aside'}),
    'Free heap': kib(s.stack),
    'Lowest free heap': kib(s.min_heap),
    'Wi-Fi signal': radio?.RSSI ? `${radio.RSSI} dBm` : 'Not reported',
  };
  $('health').replaceChildren(...Object.entries(rows).map(([name, value]) => el('div', {}, el('dt', {}, name), el('dd', {}, value))));
  $('normal').hidden = !(s.tier ?? device.tier);
}

// Discovery is the only request that has to work. Show the repairs before the
// rest: low memory refuses the larger replies, and Restart may be the cure.
async function start() {
  try { device = await info(true); }
  catch (error) {
    const locked = error.kind === 'auth';
    $('who').textContent = locked ? 'Not logged in' : 'No connection';
    $('viewer').hidden = !locked;
    return say(locked ? 'This device needs a login.' : `No connection: ${error.message}. Reload to try again.`);
  }
  document.title = `Recovery · ${device.name ?? ''}`;
  $('who').textContent = [device.name, device.product, device.fw, device.build].filter(Boolean).join(' · ');
  const {reason} = device.theme;
  const why = reason !== 'ok' ? reason : new URLSearchParams(location.search).get('fallback')?.split(':')[0];
  $('why').textContent = Object.hasOwn(reasons, why ?? '') ? reasons[why] : '';
  $('why').hidden = !$('why').textContent;
  $('viewer').hidden = device.level === 'admin';
  todo.push(['Health', health]);
  repairs(reason !== 'no_sd');
}

// Only an admin may ask this alone. It would challenge a viewer.
async function access() {
  const locked = (await get('/status?passwords')).passwords?.admin;
  $('firmware').hidden = locked === false;
  if (locked === false) $('policy').textContent = 'Set an admin password in the built-in UI before updating firmware or leaving safe mode here.';
  else if (!$('policy').textContent) policy(mode ?? 'unknown'); // not changed meanwhile
}
const policy = mode => { $('policy').textContent = `Active signature check: ${mode}`; };

// Wait until the device runs for less time than has passed since then. Poll
// without credentials: a 401 can't show that, but it never prompts either.
async function comeBack(since) {
  say('Restarting. This page reloads when the device answers.');
  for (let tries = 0, same = 0; tries < 36; tries++) {
    await sleep(5000);
    let up = 0;
    try { up = (await get('/status?stats', {credentials: 'omit', timeout: 4000})).stats.runseconds; }
    catch (error) { if (error.kind !== 'auth') continue; }
    if (1000 * up <= Date.now() - since) {
      busy = '';
      todo.length = 0; // the new page reads everything itself
      return location.reload();
    }
    if (++same > 2) throw failure('http', 'The device answers but has not restarted. The latest messages may say why');
  }
  throw failure('offline', 'The device has not answered for 3 minutes. Check its power and network');
}

// ---- Themes ----

const themeId = /^(?!(?:recovery|classic|api|lib)$)[a-z][a-z0-9-]{1,22}$/;
const themePath = /^(?!.*\.\.)(?!.*\.(?:\/|$))[a-z0-9._-]+(?:\/[a-z0-9._-]+)?$/;
const folder = id => `/themes/${id}/`;
// The stored bytes, whatever the browser accepts.
const address = path => path.split('/').map(encodeURIComponent).join('/') + '?download=true';
const raw = path => send(address(path));
const listThemes = async dir => {
  try { return await list(dir); }
  catch (error) { if (error.status === 500 || error.status === 400) return []; throw error; } // no such folder
};

// Return the usable manifest, or throw with what is wrong with it.
function manifest(text) {
  let m;
  try { m = JSON.parse(text); } catch { /* reported below */ }
  const need = (ok, what) => { if (!ok) throw failure('input', `theme.json: ${what}`); };
  // Types first: a pattern or a range would turn null or a list into a match.
  need(m && typeof m === 'object', 'not readable');
  need(m.schema === 1 && typeof m.id === 'string' && themeId.test(m.id), 'unknown schema or id');
  need(typeof m.api?.min === 'number' && typeof m.api.max === 'number' &&
    m.api.min <= device.api && m.api.max >= device.api_min, 'made for another API version');
  const missing = [m.requires_caps ?? []].flat().filter(cap => !device.caps.includes(cap));
  need(!missing.length, `needs newer firmware (${missing.join(', ')})`);
  return m;
}
function files(m) {
  const seen = new Set();
  const all = (Array.isArray(m.files) ? m.files : []).map(f => {
    const path = f?.path + (f?.gz === true ? '.gz' : '');
    if (typeof f?.path !== 'string' || !themePath.test(path) || seen.has(path) ||
        typeof f.sha256 !== 'string' || !/^[\da-f]{64}$/.test(f.sha256) ||
        !Number.isInteger(f.size) || f.size < 0 || f.size > 262144) {
      throw failure('input', 'theme.json: bad file list');
    }
    seen.add(path);
    return {path, sha: f.sha256, size: f.size};
  });
  if (!seen.has('index.htm') && !seen.has('index.htm.gz')) throw failure('input', 'theme.json: no file list, or no index.htm');
  return all;
}

async function verify(id) {
  const all = files(manifest((await raw(folder(id) + 'theme.json')).text));
  for (const [i, f] of all.entries()) {
    say(`Checking ${id}: file ${i + 1} of ${all.length}`);
    if (sha256((await raw(folder(id) + f.path)).data) !== f.sha) throw failure('input', `${id}: ${f.path} is damaged. Install the theme again`);
  }
  return all.length;
}

async function setDevice(patch) {
  const {json, sha} = await loadConfig();
  if (!json) throw failure('input', 'config.txt is empty or not valid JSON. Repair it under Configuration first');
  await saveConfig({device: patch}, {prevSha: sha});
}
async function useDefault(id, complete) {
  if (!complete && !confirm(`${id} says it is incomplete. Some pages may be missing. Make it the default anyway?`)) return;
  say('Saving…');
  await setDevice({theme: id});
  await sleep(1500); // the meter applies the new settings in its main loop
  await refresh('Themes', newThemes);
  say(`${id} is now the default theme.`);
}

const newThemes = () => themes(true);
async function themes(fresh) {
  if (fresh) device = await info(true);
  const focus = $('installed').contains(document.activeElement) && document.activeElement.getAttribute('aria-label');
  const {selected, served, default: standard, override} = device.theme;
  $('picked').replaceChildren(`Default: ${standard}. Shown now: ${served}. `,
    ...(override ? [`This browser prefers ${override}. `, el('a', {href: '/?theme='}, 'Use the default instead')] : []));
  const rows = [el('li', {}, el('span', {}, 'classic · Built-in UI'),
    button('Make default', 'classic', () => useDefault('classic', true), configRisk),
    link('Use in this browser', 'classic', '/?theme=classic'))];
  for (const {name: id, type} of await listThemes('/themes')) {
    if (type !== 'dir') continue;
    const row = el('li', {});
    const actions = [];
    let about = id, m;
    if (themeId.test(id)) {
      try {
        m = manifest((await raw(folder(id) + 'theme.json')).text);
        if (m.id !== id) throw failure('input', 'theme.json: names another theme');
        about += ` · ${plain(m.name)} ${plain(m.version)}`;
        actions.push(button('Make default', id, () => useDefault(id, m.complete === true), configRisk),
          link('Use in this browser', id, '/?theme=' + id),
          button('Verify', id, async () => say(`${id}: all ${await verify(id)} files are intact.`)));
      } catch (error) {
        if (error.kind === 'cancelled') throw error;
        about += ` · Not usable. ${error.message}`;
      }
      actions.push(button('Delete', id, async () => {
        if (!confirm(`Delete the theme ${id}${selected === id ? ', which is selected now' : ''}?`)) return;
        await remove('/themes/' + id);
        await refresh('Themes', newThemes);
        say(`Deleted ${id}.`);
      }));
    } else about += ' · Not a theme name. Remove it under Files.';
    row.append(el('span', {}, about), ...actions);
    rows.push(row);
  }
  $('installed').replaceChildren(...rows);
  if (focus) ([...$('installed').querySelectorAll('button')].find(b => b.getAttribute('aria-label') === focus) ?? $('themes')).focus();
}

// Enough of ZIP for a theme package: stored or deflated, no ZIP64, encryption
// or comments. Sizes are enforced while inflating, not taken on trust.
async function unzip(buffer) {
  const bad = () => failure('input', 'Not a usable theme package');
  const v = new DataView(buffer), bytes = new Uint8Array(buffer), out = new Map();
  let at = bytes.length - 22, total = 0;
  if (!window.DecompressionStream) throw failure('input', 'This browser is too old to unpack themes');
  if (at < 0 || v.getUint32(at, true) !== 0x06054b50) throw bad();
  const count = v.getUint16(at + 10, true);
  if (count > 41) throw bad();
  at = v.getUint32(at + 16, true);
  try {
    for (let i = 0; i < count; i++) {
      if (v.getUint32(at, true) !== 0x02014b50 || v.getUint16(at + 8, true) & 1) throw bad();
      const method = v.getUint16(at + 10, true), size = v.getUint32(at + 20, true), length = v.getUint16(at + 28, true);
      const from = v.getUint32(at + 42, true), name = new TextDecoder().decode(bytes.subarray(at + 46, at + 46 + length));
      const data = from + 30 + v.getUint16(from + 26, true) + v.getUint16(from + 28, true);
      if ((method && method !== 8) || data + size > bytes.length || !themePath.test(name) || out.has(name)) throw bad();
      let body = new Blob([bytes.subarray(data, data + size)]).stream();
      if (method) body = body.pipeThrough(new DecompressionStream('deflate-raw'));
      const parts = [], reader = body.getReader();
      for (let part, sum = 0; !(part = await reader.read()).done; parts.push(part.value)) {
        sum += part.value.length;
        total += part.value.length;
        if (sum > 262144 || total > 524288) throw bad();
      }
      out.set(name, new Uint8Array(await new Blob(parts).arrayBuffer()));
      at += 46 + length + v.getUint16(at + 30, true) + v.getUint16(at + 32, true);
    }
  } catch { throw bad(); }
  return out;
}

async function install() {
  const file = chosen('zip');
  if (file.size > 1048576) throw failure('input', 'The package is too large');
  say('Checking the package…');
  const members = await unzip(await file.arrayBuffer());
  await sleep(0); // Restart may have stopped this
  const text = new TextDecoder().decode(members.get('theme.json') ?? new Uint8Array());
  const m = manifest(text), all = files(m);
  if (all.length + 1 !== members.size || !all.every(f => members.get(f.path)?.length === f.size && sha256(members.get(f.path)) === f.sha)) {
    throw failure('input', 'The package does not match its file list');
  }
  if (!confirm(`This theme is not signed. It will run with your admin login. Install "${plain(m.name)} ${plain(m.version)}" by "${plain(m.author)}" as ${m.id}?`)) return say('');
  // Assets, then the manifest, then the entry page. Until the last step a new
  // theme isn't selectable, and an old one keeps its own entry page.
  const entry = f => /^index\.htm(\.gz)?$/.test(f.path);
  const order = [...all.filter(f => !entry(f)), {path: 'theme.json', sha: sha256(members.get('theme.json'))}, ...all.filter(entry)];
  // What this version doesn't ship. The manifest goes one folder deep.
  const keep = order.map(f => f.path), base = folder(m.id), stale = [];
  const inside = name => keep.some(path => path.startsWith(name.toLowerCase() + '/'));
  for (const {name, type} of await listThemes('/themes/' + m.id)) {
    const found = type === 'dir' && inside(name) ? (await list(base + name)).map(f => ({...f, name: `${name}/${f.name}`})) : [{name, type}];
    stale.push(...found.filter(f => f.type === 'dir' || !keep.includes(f.name.toLowerCase())).map(f => f.name));
  }
  let at;
  const drop = async which => {
    for (at of stale.filter(which)) {
      await remove(base + at);
      stale.splice(stale.indexOf(at), 1);
    }
  };
  try {
    // A file where a folder goes now, or the other way round.
    await drop(path => inside(path) || keep.includes(path.toLowerCase()));
    for (const [i, f] of order.entries()) {
      at = f.path;
      say(`Installing ${m.id}: file ${i + 1} of ${order.length}`);
      await upload(base + f.path, members.get(f.path));
      if (sha256((await raw(base + f.path)).data) !== f.sha) throw failure('input', 'the card returned different data');
      await drop(path => path.toLowerCase() === f.path + '.gz'); // browsers would get this one instead
      await sleep(250); // give sampling its share
    }
    await drop(() => true);
  } catch (error) {
    throw Object.assign(error, {message: `${at}: ${error.message}. ${m.id} may be incomplete. Install it again or delete it`});
  }
  $('zip').value = '';
  await refresh('Themes', newThemes);
  say(`Installed ${m.id} ${plain(m.version)}.`);
}

// Web Crypto needs a secure context, and the meter is plain HTTP.
function sha256(input) {
  const data = new Uint8Array(input), n = data.length;
  const padded = new Uint8Array((n + 72) & ~63);
  padded.set(data);
  padded[n] = 128;
  const words = new DataView(padded.buffer);
  words.setUint32(padded.length - 4, n * 8);
  const h = [], k = [], w = new Uint32Array(64);
  for (let p = 2; k.length < 64; p++) {
    if (Array.from({length: Math.floor(Math.sqrt(p)) - 1}, (_, i) => i + 2).some(q => p % q === 0)) continue;
    if (h.length < 8) h.push((p ** (1 / 2) * 2 ** 32) | 0);
    k.push((p ** (1 / 3) * 2 ** 32) | 0);
  }
  const rotate = (x, r) => (x >>> r) | (x << (32 - r));
  for (let at = 0; at < padded.length; at += 64) {
    for (let i = 0; i < 64; i++) {
      const a = w[i - 15], b = w[i - 2];
      w[i] = i < 16 ? words.getUint32(at + 4 * i)
        : w[i - 16] + (rotate(a, 7) ^ rotate(a, 18) ^ (a >>> 3)) + w[i - 7] + (rotate(b, 17) ^ rotate(b, 19) ^ (b >>> 10));
    }
    const s = [...h];
    for (let i = 0; i < 64; i++) {
      const [a, b, c, , e, f, g] = s;
      const t = s[7] + (rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
      s[3] += t;
      s.unshift((t + (rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22)) + ((a & b) ^ (a & c) ^ (b & c))) | 0);
      s.pop();
      s[4] |= 0;
    }
    s.forEach((x, i) => { h[i] = (h[i] + x) | 0; });
  }
  return h.map(x => (x >>> 0).toString(16).padStart(8, '0')).join('');
}

// ---- Configuration ----

let config, opened = '';
const typed = text => text.replace(/\r\n?/g, '\n'); // as a textarea reports it
function edit(text, from) {
  $('editor').hidden = false;
  $('text').value = text;
  say(from);
}
async function openConfig() {
  config = await loadConfig();
  opened = typed(config.text);
  edit(config.text, config.json === undefined ? 'Loaded. This file is not valid JSON.'
    : config.json ? 'Loaded config.txt.' : 'There is no stored configuration. Load a copy or use the built-in UI.');
  await refresh('Copies', copies);
}
async function copies() {
  const names = (await listThemes('/backup')).filter(f => f.type === 'file').map(f => f.name).sort().reverse();
  $('copies').replaceChildren(...names.map(name => new Option(name)));
  $('reload').hidden = !names.length;
}
on('open', async () => { await openConfig(); $('text').focus(); });
on('copy', () => download('config.txt', $('text').value));
on('reload', async () => edit((await raw('/backup/' + $('copies').value)).text, 'Copy loaded. Save to use it.'));
$('restore').onchange = () => run('Load a copy', async () => {
  const file = chosen('restore');
  if (file.size > 16384) throw failure('too_large', 'The file exceeds 16 KiB');
  edit(await file.text(), 'Copy loaded. Save to use it.');
});
on('save', async () => {
  const text = $('text').value;
  try { JSON.parse(text); }
  catch (error) {
    $('text').focus();
    throw failure('input', `Not valid JSON. ${error.message}`);
  }
  if (!confirm('Replace the device configuration? The current one is copied to /backup on the SD card first.')) return;
  say('Saving…');
  try { config = await saveConfig(text, {prevSha: config.sha}); }
  catch (error) {
    if (error.step !== 'backup' || error.kind === 'auth' || error.kind === 'cancelled' ||
        !confirm(`The backup failed: ${error.message}. Save without a backup?`)) throw error;
    config = await saveConfig(text, {prevSha: config.sha, backup: false});
  }
  opened = typed(config.text);
  await refresh('Copies', copies);
  say(config.backup ? `Saved. Previous copy: ${config.backup}` : 'Saved.');
}, configRisk);
on('builtin', async () => {
  await setDevice({sdwebui: undefined});
  say('Saved. The built-in UI no longer uses files from the SD card.');
}, configRisk);

// ---- Files ----

let dir = '/';
async function browse(path) {
  const found = await list(path);
  dir = path;
  const base = path === '/' ? '/' : path + '/';
  const rows = found.map(({name, type}) => {
    const full = base + name;
    const kill = button('Delete', full, async () => {
      if (!confirm(`Delete ${full}${type === 'dir' ? ' and everything in it' : ''}?`)) return;
      await remove(full, {unsafe: true});
      await refresh('File list', () => browse(dir));
      $('dir').focus();
      say(`Deleted ${full}.`);
    });
    return el('li', {}, el('span', {}, name), type === 'dir' ? button('Open', full, () => enter(full))
      : link('Download', full, address(full), {download: name}),
    ...(full === '/esp_spiffs' ? [] : [kill]));
  });
  if (path !== '/') rows.unshift(el('li', {}, el('span', {}, 'Parent folder'), button('Open', 'parent folder', () => enter(path.slice(0, path.lastIndexOf('/')) || '/'))));
  $('dir').textContent = `Folder ${path}`;
  $('entries').replaceChildren(...rows);
  $('files').hidden = false;
}
async function enter(path) {
  await browse(path);
  $('dir').focus();
}
on('browse', () => enter(dir));
on('put', async () => {
  const file = chosen('file'), path = (dir === '/' ? '/' : dir + '/') + file.name.toLowerCase();
  if ([...$('entries').querySelectorAll('span')].some(s => s.textContent.toLowerCase() === file.name.toLowerCase()) &&
      !confirm(`Replace ${path}?`)) return;
  say(`Uploading ${path}…`);
  await upload(path, file, {unsafe: true});
  $('file').value = '';
  await refresh('File list', () => browse(dir));
  say(`Uploaded ${path}.`);
});

// ---- Device ----

$('restart').onclick = () => {
  if (!confirm(busy ? `"${plain(busy)}" is still running. ${risk} Stop it and restart the device?`
    : 'Restart the device? Recording pauses for a few seconds.')) return;
  run('Restart', async () => {
    const since = Date.now();
    await send('/command?restart');
    await comeBack(since);
  }, '', true);
};
on('normal', async () => {
  if (!confirm('Leave safe mode? The device tries queries first, then uploads.')) return;
  await send('/command?safemode=exit');
  todo.unshift(['Health', health]);
  say('Leaving safe mode. This takes about 20 minutes.');
});
on('hotspot', async () => {
  if (!confirm('Forget the Wi-Fi network? This page stops working. Connect to the setup hotspot of the device to choose a network.')) return;
  await send('/command?disconnect');
  say('Wi-Fi forgotten. Look for the setup hotspot.');
});
const update = {headers: {'X-IotaWatt-Update': '1'}, method: 'POST'};
on('apply', async () => {
  const mode = $('mode').value;
  if (mode === 'unsigned' && !confirm('Accept firmware without a valid signature for 15 minutes?')) return;
  await send('/update/mode', {...update, body: new URLSearchParams({mode})});
  policy(mode); // accepted, even if it can't be read back
  await refresh('Signature check', async () => policy((await get('/status?update')).update_mode));
  say('Signature check changed.');
});
// fetch can't tell when the whole body is out. After that a lost connection is
// no failure: the device checks the image, installs it and restarts.
const sendImage = (url, body) => new Promise((done, fail) => {
  const request = new XMLHttpRequest();
  let sent = 0;
  request.open('POST', url);
  for (const [name, value] of Object.entries({...update.headers, 'X-IotaWatt-Request': '1'})) request.setRequestHeader(name, value);
  request.timeout = 630000; // the device allows 600 s for the body
  request.upload.onload = () => { sent = Date.now(); };
  request.onload = () => request.status === 200 ? done(sent)
    : fail(failure(request.status !== 401 ? 'http' : 'auth', request.responseText.trim().slice(0, 200) || `HTTP ${request.status}`, request.status));
  request.onerror = request.ontimeout = () => sent ? done(sent)
    : fail(failure('offline', 'The connection broke before the whole image was sent. Nothing was installed'));
  scope.signal.addEventListener('abort', () => { request.abort(); fail(failure('cancelled')); });
  request.send(body);
});
on('flash', async () => {
  const image = chosen('image'), older = $('older').checked;
  if (!confirm(`Install ${image.name}${older ? ', even if it is an older build' : ''}? The device checks it first, then restarts.`)) return;
  say('Uploading and checking. Keep this page open. Recording pauses for about a minute.');
  const body = new FormData();
  body.append('firmware', image, 'firmware.bin');
  await comeBack(await sendImage('/update/upload' + (older ? '?older=yes' : ''), body));
}, 'The firmware may not be installed.');

on('install', install, 'The theme may stay incomplete.');
addEventListener('beforeunload', event => { if (busy || $('text').value !== opened) event.preventDefault(); });
running = work(job.signal, start);
