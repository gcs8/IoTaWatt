import {get, discover, reader, poll} from '../../_kit/api.js';
import {fingerprint, readings, wiring} from '../../_kit/power.js';
import {fmt, duration} from '../../_kit/format.js';
import {canRotate, conditions, vitals} from '../../_kit/health.js';
import {docs, since, statusReader} from '../../_kit/status.js';
import {savedLogs} from '../../_kit/status-files.js';
import {$, el, link, list, draw, showLogs, showTurned} from './board.js';
import {follow} from './logs.js';
import plotStyle from '../../_kit/plot.css';
import {views} from './views.js';
import {watch, reads} from '../../_kit/uploads.js';
import {judge, names as integrators} from '../../_kit/integrators.js';
import {showUploads} from './uploads.js';
import {showFlags, showStatus} from './status.js';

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
let journal, identity;
let mounted, stop;
const status = statusReader(get);
let saved;
const checkLogs = savedLogs(get, async (path, signal) => (await import('../../_kit/tools-io.js')).head(path, signal));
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
const sending = () => uploads.list(clock(), status.stats?.tier ?? device?.info.tier);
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

// The same list as Instrument. The dashboard names a problem, Status says what to do.
const problems = () => conditions({frame, model, device, logDate: t => since(t, status.offset), uploads: sending, turned: status.turned, stats: status.stats, statsAt: status.statsAt,
  missed: status.missed, signal: status.signal, unlocked: status.unlocked, trust: status.trust, trouble: status.trouble, sums});

function health() {
  const {stats, logs} = status, {heap, rssi, logAge, up, tier} = vitals({frame, device, stats, statsAt: status.statsAt, signal: status.signal});
  const version = frame.meta.fw || stats?.version || device.info.fw;
  $('#firmware').textContent = version ? `V${version} · ESP8266` : 'ESP8266';
  $('#docs').textContent = docs(version);
  const free = heap === null ? '—' : fmt(heap / 1024, 'KiB', 1);
  $('#health').replaceChildren(...list([['Heap', free], ['Wi-Fi', fmt(rssi, 'dBm')], ['Cycles/s', fmt(stats?.chanrate, '', 1)],
    ['Log age', duration(logAge)], ['Uptime', duration(up)]]));
  const flags = problems();
  const paused = flags.find(f => f.id === 'hold');
  if (paused && canRotate(stats)) paused.to = ['rotation'];
  // StorageHeld is one cause of log_stalled. The meter does not say which.
  const stopped = stats?.log_stalled && flags.find(f => f.id === 'log');
  if (stopped) stopped.detail = 'The SD card may be full or failing. Free up space or replace the card. A restart loses readings the meter hasn’t saved.';
  showFlags(flags);
  const size = logs?.reduce((bytes, log) => bytes + log.size, 0);
  $('#logs').textContent = [size != null && `${fmt(size / 1e9, 'GB', 2)} logs`,
    logAge !== null && `Log age ${duration(logAge)}`, free !== '—' && `Heap ${free}`].filter(Boolean).join(' · ');
  return {flags, notes: notes(), admin: device.admin, network: status.network, clock: clock(), offset: status.offset, logs, sums: sums(),
    meter: [['Firmware', version || '—'], ['Uptime', duration(up)], ['Free memory', free], ['AC cycles sampled per second', fmt(stats?.chanrate, '', 1)],
      ['Samples per AC cycle', fmt(stats?.cyclerate)], ['Boot tier', fmt(tier)], ['Statistics read', status.statsAt ? new Date(status.statsAt).toLocaleTimeString() : 'Not yet']],
    signal: fmt(rssi, 'dBm'), age: duration(logAge),
    card: stats?.sd_readonly ? 'Read only' : stats?.sd_ok == null ? 'Not reported' : stats.sd_ok ? 'Mounted' : 'Unavailable'};
}
// Not faults, and nothing to hurry about. Only Status shows them.
const notes = () => [
  status.stats?.log_hold?.reason === 'gap' && status.stats.sd_ok && !status.stats.sd_readonly && !status.stats.log_failed && ['Checking a long gap',
    `Since ${since(status.stats.log_hold.since, status.offset)}, History or an integrator has been waiting for network time or up to 24 hours of new Current records. Live measurements continue. Check the date and network time if the gap is unexpected.`],
  !device.info.api && device.admin && ['Older firmware', 'It has no Recovery page and no themes of its own. An update adds them.', ['update']],
  frame.legacy && !model.balance && model.inputs.length && device.admin && ['Phases are not known', 'Choose the electrical service under Setup, Device to see phases and their balance.', ['device']],
  model.inputs.length && model.scope.startsWith('CT sum') && device.admin && ['The total adds up every CT', 'If your mains have clamps of their own, give those the role Grid in Setup. The total then counts only them.', ['inputs']],
].filter(Boolean);

// Seconds since 1970 by the meter's clock, which stamps the logs.
const clock = () => Date.now() / 1000 + status.skew;
const stamp = data => ({...data, t: Math.round(clock())});
// Everything that gives a row in the logs its meaning, as far as this browser
// can read it. A viewer cannot see formulas or calibration. The first row of
// the Current log is no mark: after a year it moves on every five seconds.
const version = data => fingerprint([device.name, data.cfg, data.meta.name, data.meta.in.map(i => [i.ch, i.n, i.t]),
  data.meta.out, config?.mark, status.logs?.find(log => log.id === 'History')?.firstkey]);
// Live metadata names each input's phase. Older firmware needs the config.
function named(data) {
  data = {...data, version: version(data), currentFirst: status.logs?.find(log => log.id === 'Current')?.firstkey};
  if (!data.legacy || !config) return data;
  return {...data, meta: {...data.meta, in: data.meta.in.map(i => config.inputs[i.ch]?.name === i.n ? {...i, ph: config.inputs[i.ch].ph, role: config.inputs[i.ch].role} : i)}};
}

// A page saved the configuration. Names, roles, phases and scales here, and
// the history under the old names, belong to the one before.
function changed() {
  read.forget();
  uploads.changed();
  summed = undefined;
  status.changed();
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
  const check = path === 'status' && frame && device.admin && status.stats?.sd_ok !== false;
  if (!check) saved = undefined;
  checkLogs(check, result => { saved = result; route(); });
  const view = Object.prototype.hasOwnProperty.call(views, path);
  if (view && frame) show(path);
  else unmount();
  showUploads(frame && (board || path === 'status') ? sending() : undefined, {all: path === 'status', admin: device?.admin, extra: config?.reads, missing: uploads.missing});
  for (const anchor of document.querySelectorAll('nav a, .strip a')) {
    if (anchor.hash === '#/' + path) anchor.setAttribute('aria-current', 'page');
    else anchor.removeAttribute('aria-current');
  }
  // Status says the same at length.
  $('#alerts').hidden = path === 'status';
  $('#dashboard').hidden = !model || !board;
  $('#outputs').hidden = !model || !(board || path === 'outputs');
  journal?.active(board);
  page.hidden = board || view || path === 'outputs';
  if (page.hidden) return;
  if (path === 'status') {
    if (frame) showStatus(page, health(), saved);
    return;
  }
  page.replaceChildren(el('h2', 'Page not found'), link('Return to Board', '#/'));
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
    if (frame) status.changed(); // saved elsewhere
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
  await status.read(data, device);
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
  draw(model, reset, data, data.meta.ui?.tariff ?? config?.tariff, status.stats?.sd_ok !== false);
  showTurned(status.turned());
  // Provisional names would be refused. A restricted boot has no logs.
  const pending = data.legacy && data.cfg.startsWith('pending:');
  const restricted = device.info.tier || data.h?.tier || status.stats?.tier || status.stats?.safe_mode;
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
    status.forget();
    checkLogs(false);
    saved = undefined;
    page.replaceChildren();
    showFlags([]);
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
