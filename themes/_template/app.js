import {services, lines, refs as places, tags, tag, label, reference, infer, suggestion, voltageScale} from './phases.js';

const main = document.querySelector('main');
const state = document.querySelector('#state');
const appearance = document.querySelector('#appearance');
const appearanceStorage = `sf.${location.pathname.split('/').filter(Boolean)[1] || 'template'}.appearance`;
function applyMode() {
  document.documentElement.dataset.mode = appearance.value;
  document.querySelector('meta[name=color-scheme]').content = appearance.value;
}
try { appearance.value = localStorage.getItem(appearanceStorage) || 'light dark'; } catch {}
applyMode();
appearance.onchange = () => {
  applyMode();
  try { localStorage.setItem(appearanceStorage, appearance.value); } catch {}
};

function el(type, ...children) {
  const item = document.createElement(type);
  item.append(...children);
  return item;
}
function link(title, href) {
  return Object.assign(el('a', title), {href});
}
function button(title, action) {
  return Object.assign(el('button', title), {type: 'button', onclick: action});
}
function select(options, selected, change) {
  const box = el('select');
  for (const [value, text] of options) box.add(new Option(text, value));
  box.value = selected;
  box.onchange = () => change(box.value);
  return box;
}

// Inline client for firmware without /steadfast-api.v1.js. Include reading the
// response body in the queue. Never retry a write after a timeout.
let queue = Promise.resolve();
let retryAt = 0;
function request(path, init = {}) {
  const job = queue.then(async () => {
    if (retryAt > Date.now()) await new Promise(done => setTimeout(done, retryAt - Date.now()));
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), path.startsWith('/query') ? 20000 : 15000);
    try {
      const response = await fetch(path, {mode: 'same-origin', cache: 'no-store', redirect: 'error',
        ...init, signal: controller.signal, headers: {'X-IotaWatt-Request': '1', ...init.headers}});
      const text = await response.text();
      const {status, headers} = response;
      if (status === 503) retryAt = Date.now() + 1000 * (Number(headers.get('Retry-After')) || 2);
      if (!response.ok) throw Object.assign(new Error(status === 409 ?
        'Configuration changed or a restart is pending. Reload before editing.' : `HTTP ${status}`), {status});
      return {text, sha: headers.get('X-configSHA256')};
    } finally { clearTimeout(timer); }
  });
  queue = job.catch(() => {});
  return job;
}
const get = async path => JSON.parse((await request(path)).text);
let info, admin, generation = 0, timer;
async function discover() {
  try { info = await get('/api/v1/info'); }
  catch (error) {
    if (error.status !== 404) throw error;
    info = {api: 0, caps: []};
  }
  admin = info.level === 'admin';
  if (!admin) {
    // No password is an explicit open-device choice. Failure is not permission.
    try { admin = (await get('/status?passwords')).passwords.admin === false; } catch {}
  }
}

const format = value => value == null || !Number.isFinite(Number(value)) ? 'Unavailable'
  : Number(value).toLocaleString(undefined, {maximumFractionDigits: 2});
// Use only service mains. Do not treat a missing line as zero watts.
function phaseSummary(meta, data) {
  const phases = lines(meta.svc);
  const names = meta.ph_labels || services[meta.svc];
  const watts = new Map();
  let unassigned = 0, approximate = false;
  if (!phases.length) return '';
  for (const input of meta.in) {
    if (input.role !== 'grid' || input.t !== 'P') continue;
    const reading = data.in.find(sample => sample[0] === input.ch);
    if (!tags(meta.svc).includes(input.ph) || !Number.isFinite(reading?.[1]) || reading[3]) {
      unassigned++;
      continue;
    }
    if (input.ph.length === 2) approximate = true;
    for (const line of input.ph) {
      watts.set(line, (watts.get(line) || 0) + reading[1] / input.ph.length);
    }
  }
  if (!watts.size && !unassigned) return '';
  const totals = phases.map(p => watts.get(p));
  const text = phases.map((p, i) => `${label(p, names)}: ${format(totals[i])} W`);
  if (!unassigned && phases.length > 1 && totals.every(w => w > 50)) {
    const mean = totals.reduce((a, b) => a + b) / totals.length;
    const deviation = Math.max(...totals.map(w => Math.abs(w - mean)));
    text.push(`Imbalance: ${format(100 * deviation / mean)}%`);
  }
  if (unassigned) text.push(`Unassigned or missing: ${unassigned}`);
  return `Grid ${approximate ? '≈ ' : ''}${text.join(' · ')}`;
}

async function dashboard(epoch) {
  const table = el('table');
  const health = el('p');
  const grid = el('div');
  main.replaceChildren(el('h1', 'Live readings'), health, grid, table);
  const modern = info.caps.includes('live') && info.caps.includes('meta');
  let meta, cfg, series, delay = 1000;
  async function poll() {
    if (generation !== epoch || document.hidden) return;
    try {
      let rows, outputs;
      if (modern) {
        let data = await get(meta ? '/api/v1/live' : '/api/v1/live?meta=1');
        if (meta && data.cfg !== cfg) data = await get('/api/v1/live?meta=1');
        if (data.meta) meta = data.meta;
        cfg = data.cfg;
        grid.textContent = phaseSummary(meta, data);
        health.textContent = `${meta.name} · ${format(data.hz)} Hz · Boot tier ${data.h.tier}`;
        rows = data.in.map(([channel, reading]) => {
          const input = meta.in.find(item => item.ch === channel);
          return [input?.n || `Input ${channel}`, reading, input?.t === 'V' ? 'V' : 'W',
            meta.svc && input?.ph, meta.ph_labels || services[meta.svc]];
        });
        outputs = meta.out.map(({n, u}, i) => [n, data.out?.[i], u]);
      } else {
        if (!series) {
          try { series = (await get('/query?show=series')).series; }
          catch (error) { if (error.status !== 404) throw error; series = []; }
        }
        const data = await get('/status?inputs&outputs');
        health.textContent = 'Legacy data · Theme API unavailable';
        rows = data.inputs.map((input, i) => [series[i]?.name || `Input ${input.channel}`,
          input.Vrms ?? input.Watts, input.Vrms == null ? 'W' : `V · ${format(input.Hz)} Hz`]);
        outputs = (data.outputs || []).map(o => [o.name, o.value, o.units]);
      }
      if (generation !== epoch) return;
      table.replaceChildren(el('tr', el('th', 'Channel'), el('th', 'Reading')));
      for (const [name, value, unit, phase, names] of [...rows, ...outputs]) {
        const cell = el('td', name);
        if (phase) {
          cell.dataset.phase = phase.length === 2 ? 'pair' : phase;
          cell.append(' · ', el('span', label(phase, names)));
        }
        table.append(el('tr', cell, el('td', `${format(value)} ${unit}`)));
      }
      state.textContent = rows.length ? `Updated ${new Date().toLocaleTimeString()}` : 'No inputs configured.';
      delay = 1000;
    } catch (error) {
      if (generation !== epoch) return;
      state.textContent = `No fresh readings (${error.message}). Retrying.`;
      delay = Math.min(30000, delay * 2);
    }
    if (generation === epoch) timer = setTimeout(poll, delay);
  }
  await poll();
}

async function graph(epoch) {
  const title = el('h1', 'Last ten minutes');
  main.replaceChildren(title);
  let input, result;
  try {
    input = (await get('/query?show=series')).series.find(item => item.unit === 'Watts');
    if (generation !== epoch) return;
    if (!input) return title.after('No power series configured.');
    if (!/^[\w -]+$/.test(input.name)) throw new Error('Unsupported series name');
    const selection = encodeURIComponent(`[time.utc.unix,${input.name}.watts]`);
    result = await get(`/query?select=${selection}&begin=s-10m&end=s&group=5s&header=yes&limit=300`);
  } catch (error) {
    if (error.status !== 503) throw error;
    if (generation === epoch) title.after(el('p', 'History temporarily unavailable.'));
    return;
  }
  if (generation !== epoch) return;
  const points = result.data.map(row => row[1]);
  const values = points.filter(Number.isFinite);
  if (!values.length) return title.after('No recorded readings.');
  const low = Math.min(...values), high = Math.max(...values);
  const canvas = Object.assign(el('canvas'), {width: 960, height: 300});
  const range = `${input.name}: ${format(low)} to ${format(high)} W`;
  canvas.setAttribute('aria-label', range);
  main.append(el('p', range), canvas);
  const ctx = canvas.getContext('2d');
  ctx.strokeStyle = getComputedStyle(canvas).getPropertyValue('--a');
  ctx.lineWidth = 3;
  let start = true;
  points.forEach((value, i) => {
    if (!Number.isFinite(value)) { start = true; return; }
    const y = high === low ? 150 : 290 - 280 * (value - low) / (high - low);
    ctx[start ? 'moveTo' : 'lineTo'](i * 959 / Math.max(1, points.length - 1), y);
    start = false;
  });
  ctx.stroke();
}

function row(...nodes) {
  return Object.assign(el('div', ...nodes), {className: 'row'});
}
function field(name, control) { return el('label', name, control); }
function configFields(config, panel, update) {
  const {device, inputs} = config;
  const svc = device.service;
  const choices = [['', 'Off'], ['single', 'Single phase'], ['split', 'Split phase'],
    ['three', 'Three phase (wye)'], ['three_delta', 'Three phase (delta)']];
  const change = (node, prop, value) => {
    if (value === '') delete node[prop];
    else node[prop] = value;
    update();
  };
  panel.replaceChildren(field('Service', select(choices, svc || '', value => {
    if (value) device.phase_labels = [...services[value]];
    else delete device.phase_labels;
    change(device, 'service', value);
  })));
  if (!svc) return panel.append(el('p', 'Phase display is off. Select a service to assign references.'));
  const names = device.phase_labels || services[svc];
  const controls = row();
  for (const [i, line] of lines(svc).entries()) {
    const box = Object.assign(el('input'), {value: names[i] || '', size: 8});
    box.onchange = () => {
      device.phase_labels = [...names];
      device.phase_labels[i] = box.value.trim();
      update();
    };
    controls.append(field(`Label for ${line}`, box));
  }
  panel.append(controls, el('p', 'A tag describes wiring. Applying a derived reference changes the measurement. Check wiring first.'));
  const refs = inputs.filter(x => x?.type === 'VT');
  const options = list => list.map(t => [t, t === label(t, names) ? t : `${t} (${label(t, names)})`]);
  const vts = refs.map(v => [String(v.channel), `${v.channel}: ${v.name}`]);
  for (const x of [...refs, ...inputs.filter(item => item?.type === 'CT')]) {
    const group = el('fieldset', el('legend', `${x.channel} · ${x.name}`));
    panel.append(group);
    const setTag = value => change(x, 'phase_tag', value);
    if (x.type === 'VT') {
      if (svc === 'single') group.append('Voltage reference: n/a (single phase).');
      else group.append(field(x.channel === 0 ? 'Unit voltage reference' : 'Additional voltage reference',
        select([['', 'Not assigned'], ...options(places(svc))], tag(x) || '', setTag)));
      continue;
    }
    const channel = x.vchan ?? 0;
    const vt = refs.find(v => v.channel === channel);
    const ph = infer(svc, x, vt);
    const p = reference(svc, vt);
    const shift = x.vphase ?? 0;
    const scale = voltageScale(x);
    const roles = ['grid', 'solar', 'circuit', 'subfeed', 'none'];
    group.append(row(
      field('Phase', select([['', 'None (infer)'], ...options(tags(svc))],
        tag(x) || '', setTag)),
      field('VT channel', select(vts, channel, value => change(x, 'vchan', Number(value)))),
      field('Role', select(roles.map(r => [r, r]), x.role || 'circuit', value => change(x, 'role', value)))));
    group.append(el('p', `This CT is on ${label(ph, names)} (${tag(x) ? 'explicit' : 'inferred'}). ` +
      `It uses VT ${label(p || 'unknown', names)} on channel ${channel} with a ${shift > 0 ? '+' : ''}${shift}° shift ` +
      `and ×${scale} voltage.`));
    if (ph === 'unknown') group.append(el('p', 'Check the reference or choose an explicit phase.'));
    const suggested = suggestion(svc, x, vt);
    if (suggested) {
      const action = `Apply ${suggested.vphase}° and ×${voltageScale(suggested)}`;
      const warning = (x.reverse ? 'Keep reverse enabled. ' : '') +
        (x.double && !suggested.double ? 'Remove ×2 doubling. ' : '');
      group.append(button(action, () => {
        if (!confirm(`${warning}${action} to ${x.name} instead of ${shift}° and ×${scale}?`)) return;
        Object.assign(x, suggested);
        group.querySelector('select').focus();
        update();
      }));
    }
  }
}

function validateConfig(config, original) {
  const {device, inputs} = config;
  if (!device || typeof device !== 'object' || Array.isArray(device) || !Array.isArray(inputs)) throw new Error('Expected a device and an inputs array.');
  const svc = device.service;
  if (svc && !Object.prototype.hasOwnProperty.call(services, svc)) throw new Error('Unknown service.');
  const names = device.phase_labels || services[svc];
  if (svc && (!Array.isArray(names) || names.length !== lines(svc).length ||
      names.some(n => typeof n !== 'string' || !n.trim()) || new Set(names).size !== names.length)) {
    throw new Error('Give each line a different, nonempty label.');
  }
  for (const x of inputs.filter(Boolean)) {
    if (!Number.isInteger(x.channel) || inputs[x.channel] !== x) throw new Error('Keep channel order.');
    const previous = original.inputs[x.channel];
    if (x.phase !== previous?.phase) {
      throw new Error('Keep numeric phase calibration. Use the phase selector for wiring.');
    }
    if (tag(x) !== undefined && !tags(svc || 'three').includes(tag(x))) {
      throw new Error('Choose a phase tag or omit phase_tag to infer it.');
    }
    if (!info.caps.includes('phases') && x.vphase !== previous?.vphase && Math.abs(x.vphase) > 90) {
      throw new Error('This firmware rejects shifts outside ±90°. Use a direct VT or leave the shift unchanged.');
    }
    if (!svc) continue;
    if (x.type === 'VT') {
      if (!places(svc).includes(reference(svc, x))) throw new Error(`Assign a phase to VT ${x.channel}.`);
    } else if (x.type === 'CT') {
      const vt = inputs[x.vchan ?? 0];
      if (vt?.type !== 'VT') throw new Error(`Choose a voltage reference for CT ${x.channel}.`);
      if (!tags(svc).includes(infer(svc, x, vt))) {
        throw new Error(`Choose a valid phase for CT ${x.channel}.`);
      }
    }
  }
}

// This starter edits existing objects, not array membership. Preserve fields
// from newer firmware even when an older editor omits them from the draft.
function preserve(old, next, path = '') {
  if (old === null || typeof old !== 'object') return next;
  if (!next || typeof next !== 'object' || Array.isArray(old) !== Array.isArray(next) ||
      (Array.isArray(old) && old.length !== next.length)) throw new Error('Keep the original structure.');
  for (const [prop, value] of Object.entries(old)) {
    if (Object.prototype.hasOwnProperty.call(next, prop)) next[prop] = preserve(value, next[prop], `${path}/${prop}`);
    else if (!(path === '/device' && ['service', 'phase_labels'].includes(prop)) &&
             !(/^\/inputs\/\d+$/.test(path) && prop === 'phase_tag' && typeof value === 'string')) {
      Object.defineProperty(next, prop, {value, enumerable: true, writable: true});
    }
  }
  return next;
}
async function saveConfig(config, initial) {
  const body = new Blob([JSON.stringify(config)], {type: 'application/json'});
  if (body.size > 16384) throw new Error('Configuration exceeds 16 KiB.');
  if (!initial.sha || (await request('/config.txt')).sha !== initial.sha) {
    throw new Error('Configuration changed. Reload before saving.');
  }
  const data = new FormData();
  data.append('file', body, '/config+1.txt');
  await request('/edit', {method: 'POST', headers: {'X-configSHA256': initial.sha}, body: data});
  const saved = await request('/config.txt');
  if (saved.text !== await body.text()) throw new Error('Read-back differs. Check the device before retrying.');
  return saved;
}

async function setup(epoch) {
  main.replaceChildren(el('h1', 'Setup'));
  if (!admin) {
    main.append('Read only. ', login());
    return;
  }
  let initial = await request('/config.txt');
  if (generation !== epoch) return;
  // A blank card exports a zero-byte document with its own SHA, not JSON.
  if (initial.text === '') {
    main.append('No stored configuration. ', link('Use the built-in setup', '/?ui=classic'));
    return;
  }
  const raw = Object.assign(el('textarea'), {rows: 14, spellcheck: false});
  const panel = el('section');
  const note = el('p');
  note.setAttribute('role', 'status');
  const download = button('Download original', () => {
    const url = URL.createObjectURL(new Blob([initial.text]));
    Object.assign(link('Backup', url), {download: 'config.txt'}).click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  });
  let draft = JSON.parse(initial.text);
  function refresh() {
    raw.value = JSON.stringify(draft, null, 2);
    const focus = [...panel.querySelectorAll('input,select,button')].indexOf(document.activeElement);
    configFields(draft, panel, refresh);
    if (focus >= 0) panel.querySelectorAll('input,select,button')[focus]?.focus();
    note.textContent = '';
  }
  raw.oninput = () => { panel.inert = true; note.textContent = 'Apply the JSON to refresh phase controls.'; };
  function apply() {
    const next = preserve(JSON.parse(initial.text), JSON.parse(raw.value));
    validateConfig(next, JSON.parse(initial.text));
    draft = next;
    panel.inert = false;
    refresh();
  }
  const save = button('Save configuration', async () => {
    try {
      apply();
      if (!confirm('Replace the device configuration? Download a backup first. Renames break Home Assistant entities.')) return;
      form.disabled = true;
      note.textContent = 'Saving…';
      initial = await saveConfig(draft, initial);
      note.textContent = 'Saved and verified.';
    } catch (error) { note.textContent = error.message; }
    finally { form.disabled = false; }
  });
  const form = el('fieldset', el('legend', 'Inputs and voltage references'), panel,
    el('details', el('summary', 'Raw configuration (may contain passwords)'), field('JSON', raw),
      button('Apply JSON to preview', () => { try { apply(); } catch (e) { note.textContent = e.message; } })),
    row(download, save), note);
  main.append(form);
  refresh();
}

function login() {
  return button('Log in as admin', async () => {
    try {
      // Digest is handled by the browser. Only prompt after an explicit click.
      await request('/config.txt');
      admin = true;
      render();
    } catch { state.textContent = 'Admin login required. Readings are still available.'; }
  });
}
function tools() {
  main.replaceChildren(el('h1', 'Tools'), el('p', link('Recovery', '/recovery'), ' · ',
    link('Built-in UI', '/?ui=classic')));
  if (info.caps.includes('themes')) {
    main.append(el('p', link('Use this theme in this browser', '/?theme=' + location.pathname.split('/')[2]),
      ' · ', link('Clear my choice', '/?theme=')));
  }
  if (admin && info.caps.includes('themes')) {
    main.append(el('p', 'Admin: set device.theme in ', link('Setup', '#/setup/inputs'), '.'));
  } else if (!admin) main.append(login());
  main.append(el('p', 'Planned: Board by default, plus Instrument, Loadcenter, Home and optional Classic. ',
    'Install from the gallery or a zip. Official themes will show a signed badge. Unsigned themes are allowed.'));
}
async function render() {
  clearTimeout(timer);
  const epoch = ++generation;
  state.textContent = '';
  try {
    if (!info) await discover();
    if (epoch !== generation) return;
    const path = location.hash || '#/';
    for (const anchor of document.querySelectorAll('nav a')) {
      if (anchor.hash === path) anchor.setAttribute('aria-current', 'page');
      else anchor.removeAttribute('aria-current');
    }
    if (path === '#/graphs') await graph(epoch);
    else if (path === '#/setup/inputs') await setup(epoch);
    else if (path === '#/tools') tools();
    else await dashboard(epoch);
    if (epoch === generation) window.sf?.ready?.();
  } catch (error) {
    if (epoch === generation) state.textContent = `Could not load: ${error.message}`;
  }
}
window.addEventListener('hashchange', render);
document.addEventListener('visibilitychange', () => {
  if (!location.hash || location.hash === '#/') {
    if (document.hidden) { clearTimeout(timer); generation++; }
    else render();
  }
});
render();
