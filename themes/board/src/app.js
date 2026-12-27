import {get, discover, reader, poll} from '../../_kit/api.js';
import {fingerprint, readings, wiring} from '../../_kit/power.js';
import {fmt, duration, fault} from '../../_kit/format.js';
import {$, el, link, list, draw, showLogs} from './board.js';
import {follow} from './logs.js';
import plotStyle from '../../_kit/plot.css';
import {views} from './views.js';
import {watch, reads} from '../../_kit/uploads.js';
import {judge, troubles, names as integrators} from '../../_kit/integrators.js';
import {showUploads} from './uploads.js';

function toggle(group, value, apply) {
  const buttons = document.querySelectorAll(group + ' button');
  function choose(button) {
    for (const other of buttons) other.setAttribute('aria-pressed', String(button === other));
    apply(button.value);
  }
  for (const button of buttons) button.onclick = () => choose(button);
  choose([...buttons].find(button => button.value === value) || buttons[0]);
}
document.head.append(el('style', plotStyle));
let mode;
try { mode = localStorage.getItem('sf.board.appearance'); } catch {}
const system = matchMedia('(prefers-color-scheme: light)');
function palette() {
  document.documentElement.dataset.theme = mode === 'system' ? (system.matches ? 'light' : 'dark') : mode;
}
system.addEventListener('change', palette);
toggle('#appearance', mode, choice => {
  mode = choice;
  palette();
  try { localStorage.setItem('sf.board.appearance', mode); } catch {}
});
toggle('#view', 'board', view => {
  $('table').hidden = view !== 'table';
  $('#pcb').classList.toggle('compact', view === 'table');
  $('#probe').hidden = view === 'table';
});
// People who ask for less motion start without it, but can turn it on.
let moving = !matchMedia('(prefers-reduced-motion: reduce)').matches;
try { moving = JSON.parse(localStorage.getItem('sf.board.flow')) ?? moving; } catch {}
const flow = $('#flow');
flow.onclick = () => {
  moving = !moving;
  try { localStorage.setItem('sf.board.flow', moving); } catch {}
  showFlow();
};
function showFlow() {
  flow.setAttribute('aria-pressed', String(moving));
  $('#pcb').classList.toggle('moving', moving);
}
showFlow();

let device, read, frame, model, config, last, ready = false;
let stats, logs, signal, statsRequested = false;
let journal, skew = 0, identity;
let mounted, stop;
// The integrators, read together with the uploads. One that is missing counts as
// not running only if the meter was asked well after its settings were read.
let summed, summedAt;
const sums = () => summed && judge(summed, config?.sums, {loading: !(summedAt > config?.at + 15000)});
const uploads = watch(async path => {
  if (!path.startsWith('/status?')) return get(path);
  const reply = await get(path + '&integrations');
  summed = reply;
  summedAt = Date.now();
  return reply;
});
const sending = () => uploads.list(clock(), stats?.tier ?? device?.info.tier);
const opened = new Set(); // modules of pages with their own file
// The dashboard needs fresh readings. Other pages only need to know that the
// meter still answers, so leave its time to their own requests.
const cadence = () => mounted ? 30000 : Number($('#cadence').value) * 1000;
const login = $('#login');
const page = $('#page');
const stage = $('#stage');
const state = $('#state');
function access(required = false) {
  login.hidden = !required && device?.admin;
  $('#access').textContent = required ? 'Authentication required' : device?.admin ? 'Admin' : 'Viewer · read only';
}

login.onclick = async () => {
  if (device?.info.caps.includes('themes')) {
    location.assign('/recovery/login?to=' + encodeURIComponent(location.pathname));
    return;
  }
  login.disabled = true;
  try {
    // A deliberate login is the only time we request a stand-alone challenge.
    const result = await get('/status?passwords');
    if (result.passwords) return location.reload();
    $('#access').textContent = 'Admin login unavailable';
  } catch { $('#access').textContent = 'Login cancelled or unavailable'; }
  login.disabled = false;
};

function health() {
  const h = frame.h || {};
  const heap = h.heap ?? stats?.stack;
  const age = h.log_age ?? stats?.log_age_s;
  const tier = h.tier ?? stats?.tier ?? device.info.tier;
  const version = frame.meta.fw || stats?.version || device.info.fw;
  $('#firmware').textContent = version ? `V${version} · ESP8266` : 'ESP8266';
  const pairs = [['Heap', heap == null ? '—' : fmt(heap / 1024, 'KiB', 1)],
    ['Wi-Fi', fmt(h.rssi ?? signal, 'dBm')], ['Channels/s', fmt(stats?.chanrate, '', 1)],
    ['Log age', duration(age)], ['Uptime', duration(frame.up ?? stats?.runseconds)]];
  $('#health').replaceChildren(...list(pairs));
  const warnings = [];
  if (tier || stats?.safe_mode) warnings.push('Restricted boot · Some readings may be unavailable');
  if (stats?.sd_ok === false) warnings.push('SD card unavailable');
  if (stats?.sd_readonly) warnings.push('SD card is read-only');
  if (stats?.log_failed || stats?.log_pending) warnings.push('Log writes interrupted');
  if (age > 60) warnings.push(`Last log ${duration(age)} ago`);
  if (stats?.pressure_degraded || h.pd) warnings.push('Memory pressure');
  if (stats?.lowbat) warnings.push('Low clock battery');
  if (h.ntp === 0) warnings.push('Time not synchronized');
  const faults = new Set(model.inputs.filter(i => i.fault).map(i => fault(i.fault)));
  if (faults.size) warnings.push('Input fault: ' + [...faults].join(', '));
  for (const u of sending() ?? []) if (['warn', 'bad'].includes(u.level)) warnings.push(`${u.name}: ${u.state.toLowerCase()}`);
  for (const i of troubles(sums())) warnings.push(`Integrator ${i.name}: ${i.state.toLowerCase()}`);
  if (frame.trunc) warnings.push('Output list truncated by the meter');
  // Readings without the live route say nothing about the firmware's age.
  if (!device.info.api) warnings.push('Older firmware');
  if (frame.legacy && !model.balance) warnings.push('Phase labels require configured wiring');
  if (model.inputs.length && model.scope.startsWith('CT sum')) warnings.push('Inputs may overlap. The sum is not a service total.');
  if (!stats) warnings.push('Device statistics unavailable');
  if (device.info.theme?.reason === 'missing') warnings.push('Preferred theme not found. Choose another in Recovery.');
  $('#alerts').textContent = warnings.join(' · ');
  const size = logs?.reduce((bytes, log) => bytes + log.size, 0);
  $('#logs').textContent = [size != null && `${fmt(size / 1e9, 'GB', 2)} logs`,
    age != null && `Log age ${duration(age)}`, pairs[0][1] !== '—' && `Heap ${pairs[0][1]}`].filter(Boolean).join(' · ');
  return [...pairs, ['Firmware', version || '—'], ['Boot tier', fmt(tier)],
    ['SD card', stats?.sd_readonly ? 'Read only' : stats?.sd_ok == null ? 'Not reported' : stats.sd_ok ? 'Mounted' : 'Unavailable'],
    ...(logs || []).map((l, at) => {
      const sum = at > 1 && sums()?.find(i => i.name === l.id), size = fmt(l.size / 1e6, 'MB', 1);
      return sum ? [`Integrator ${l.id}`, `${sum.state} · ${size}`] : [l.id, `${size} · ${duration(l.interval)} interval`];
    }),
    // One that can't open its log is not among the logs.
    ...(sums() ?? []).filter(i => !logs?.some(l => l.id === i.name)).map(i => [`Integrator ${i.name}`, i.state])];
}

// Seconds since 1970 by the meter's clock, which stamps the logs.
const clock = () => Date.now() / 1000 + skew;
function stamp(data) {
  if (data.t) skew = data.t - Date.now() / 1000;
  return {...data, t: Math.round(clock())};
}
// Everything that gives a row in the logs its meaning, as far as this browser
// can read it. A viewer cannot see formulas or calibration. The first row of
// the Current log is no mark: after a year it moves on every five seconds.
const version = data => fingerprint([device.name, data.cfg, data.meta.name, data.meta.in.map(i => [i.ch, i.n, i.t]),
  data.meta.out, config?.mark, logs?.find(log => log.id === 'History')?.firstkey]);
// Live metadata names each input's phase. Older firmware needs the config.
function named(data) {
  data = {...data, version: version(data)};
  if (!data.legacy || !config) return data;
  return {...data, meta: {...data.meta, in: data.meta.in.map(i => config.inputs[i.ch]?.name === i.n ? {...i, ph: config.inputs[i.ch].ph, role: config.inputs[i.ch].role} : i)}};
}

// A page saved the configuration. Names, roles, phases and scales here, and
// the history under the old names, belong to the one before.
function changed() {
  read.forget();
  uploads.changed();
  summed = undefined;
  identity = undefined;
  journal?.close(); // update() starts a new one
  journal = undefined;
  stop.wake();
}
async function current() {
  // Again if another save ended while the names were read.
  while (identity === undefined) await refresh();
  return named(Date.now() - last < 5000 ? frame : stamp(await read()));
}

function unmount() {
  if (!mounted) return;
  const {cleanup} = mounted;
  mounted = undefined;
  stage.replaceChildren();
  stage.hidden = true;
  cleanup?.();
  stop?.wake();
}
// Mount once per page. The view follows changes below its own #/name itself.
async function show(name) {
  if (mounted?.name === name) return;
  const moved = ready;
  unmount();
  const view = mounted = {name};
  stage.hidden = false;
  stage.replaceChildren(el('p', 'Loading…'));
  try {
    const module = await views[name]();
    opened.add(module);
    if (mounted !== view) return;
    stage.replaceChildren();
    view.cleanup = module.mount(stage, {device, admin: device.admin, navigate: hash => { location.hash = hash; }, reader: current, changed});
    if (moved) stage.focus({preventScroll: true});
  } catch {
    if (mounted !== view) return;
    // Also reached after an update replaced the file this page refers to.
    stage.replaceChildren(el('p', 'This page did not load. '), link('Reload', location.pathname + location.hash));
    stage.querySelector('a').onclick = () => location.reload();
  }
}

function route() {
  const path = /^#\/([^/?]*)/.exec(location.hash)?.[1] || '';
  const board = path === '';
  const view = Object.prototype.hasOwnProperty.call(views, path);
  if (view && frame) show(path);
  else unmount();
  showUploads(frame && (board || path === 'status') ? sending() : undefined, {all: path === 'status', admin: device?.admin, extra: config?.reads, missing: uploads.missing});
  for (const anchor of document.querySelectorAll('nav a, .strip a')) {
    if (anchor.hash === '#/' + path) anchor.setAttribute('aria-current', 'page');
    else anchor.removeAttribute('aria-current');
  }
  $('#dashboard').hidden = !model || !board;
  $('#outputs').hidden = !model || !(board || path === 'outputs');
  journal?.active(board);
  page.hidden = board || view || path === 'outputs';
  if (page.hidden) return;
  if (path === 'status') {
    if (frame) page.replaceChildren(el('h2', 'Device status'), el('dl', ...list(health())),
      el('p', 'Statistics and datalogs are snapshots at page load. Network identifiers are hidden.'));
    return;
  }
  page.replaceChildren(...path === 'tools' ? [el('h2', 'Tools'),
    el('p', 'Board has no page for these yet. Files, themes, a restart and firmware updates are in Recovery. Integrators, uploads and passwords are under Setup. Messages and Wi-Fi are in the built-in UI.'),
    link('Open Recovery', '/recovery'), ' · ', link('Open the built-in UI', '/?ui=classic'), ' · '] : [el('h2', 'Page not found')],
  link('Return to Board', '#/'));
}
window.addEventListener('hashchange', route);
route();

toggle('#zoom', '12h', choice => journal?.zoom(choice === 'live'));

// One at a time. The poll and a page can ask together after a save. A second
// read would overtake the first and draw inputs that have no place yet.
let refreshing;
function refresh() {
  return refreshing ||= sample().then(update).finally(() => { refreshing = undefined; });
}

// Retry optional wiring on live polls, never on a separate timer.
let wiringAttempts = 0, wiringDue = Infinity;
async function sample() {
  if (!device) {
    device = await discover();
    const interval = $('#cadence');
    if (device.live) interval.prepend(new Option('Live 2s', '2', true, true));
    interval.disabled = false;
    read = reader(device);
    access();
  }
  const data = await read();
  const received = Date.now();
  // Older firmware keeps `cfg` when only a name changes.
  const names = JSON.stringify([data.cfg, data.meta.in, data.meta.out]);
  let reset = !frame || identity !== names;
  identity = names;
  if (reset) {
    config = undefined;
    uploads.plan();
    wiringAttempts = 0;
    wiringDue = device.admin ? 0 : Infinity;
  }
  if (received >= wiringDue) {
    wiringDue = Infinity;
    wiringAttempts++;
    try {
      const tree = await get('/config.txt');
      if (tree) {
        config = wiring(tree);
        uploads.plan(tree);
        Object.assign(config, {reads: reads(tree), sums: integrators(tree), at: Date.now()});
        reset = true; // Rebuild phase labels and invalidate energy for the old scope.
      }
    } catch (error) {
      if (wiringAttempts < 3 && ['busy', 'offline'].includes(error.kind)) {
        const delay = Math.min(30000, cadence() * 2 ** wiringAttempts);
        wiringDue = Date.now() + Math.max(delay, 1000 * error.retryAfter);
      }
    }
  }
  if (!statsRequested) {
    statsRequested = true;
    try {
      stats = (await get('/status?stats')).stats;
      // Older firmware puts no time in its readings.
      if (!data.t && stats?.currenttime) skew = stats.currenttime - Date.now() / 1000;
    } catch { /* Never poll stats. */ }
    try {
      const status = await get('/status?wifi&datalogs');
      signal = status.wifi?.RSSI;
      logs = status.datalogs;
    } catch { /* Optional on older devices. */ }
  }
  if (/^(#\/?|#\/status)?$/.test(location.hash)) await uploads.read(data.t ?? clock());
  return {data: stamp(data), reset, received};
}
const empty = {note: '', step: 300, begin: 0, end: 1, offset: () => 0, total: [], trends: new Map(), today: new Map(), day: null, month: null};
function loaded() {
  if (!ready) {
    ready = true;
    window.sf?.ready?.();
  }
}
function update({data, reset, received}) {
  if (data.stats) stats = data.stats;
  model = readings(data, config);
  frame = data;
  if (reset) {
    journal?.close();
    journal = undefined;
  }
  $('#start').hidden = true;
  state.textContent = 'Live';
  state.className = 'live';
  last = received;
  freshness();
  if (location.hash !== '#/status') health();
  $('#summaries').hidden = !model.inputs.length;
  draw(model, reset, data, data.meta.ui?.tariff ?? config?.tariff, stats?.sd_ok !== false);
  // Provisional names would be refused. A restricted boot has no logs.
  const pending = data.legacy && data.cfg.startsWith('pending:');
  const restricted = device.info.tier || data.h?.tier || stats?.tier || stats?.safe_mode;
  if (reset && model.inputs.length) {
    if (pending || restricted) showLogs({...empty, note: pending ? 'Waiting for the input names' : 'No history during a restricted boot'});
    else {
      journal = follow({clock, version: version(data), inputs: model.inputs, selected: model.selected, update: showLogs});
      journal.zoom($('#zoom button[value=live]').getAttribute('aria-pressed') === 'true');
    }
  }
  if (reset && mounted) dispatchEvent(new Event('boardconfig'));
  if (reset || /^(#\/?|#\/status)?$/.test(location.hash)) route();
  journal?.live(model.inputs);
  loaded();
}
function failed(error, delay, stopped) {
  state.className = '';
  const denied = ['auth', 'forbidden'].includes(error.kind);
  if (denied) {
    journal?.close();
    journal = undefined;
    access(true);
    model = frame = config = identity = null;
    unmount();
    for (const module of opened) module.forget?.();
    uploads.forget();
    summed = undefined;
    showUploads();
    $('#dashboard').hidden = $('#outputs').hidden = page.hidden = true;
    $('#start').hidden = false;
    $('#start').textContent = 'Use the browser login prompt, then reload Board. Close the browser to end the login.';
  }
  const reason = denied ? 'Locked' : error.kind === 'incompatible' ? 'Unsupported API' : error.kind === 'busy' ? 'Meter busy' : 'Disconnected';
  state.textContent = reason + (frame ? ' · Stale' : '') + (stopped ? '' : ` · Retry in ${Math.ceil(delay / 1000)}s`);
  loaded();
}
function freshness() {
  if (!last) return;
  const elapsed = Date.now() - last;
  $('#age').textContent = `Received ${duration(Math.floor(elapsed / 1000))} ago`;
  if (elapsed > cadence() + 5000 && state.className === 'live') {
    state.className = '';
    state.textContent = 'Stale · Last readings';
  }
}
setInterval(freshness, 1000);
document.addEventListener('visibilitychange', freshness);
stop = poll(refresh, cadence, () => {}, failed);
