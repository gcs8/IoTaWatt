// Rules for editing a configuration tree. No page code: themes share this.
// Change only the keys an editor owns. Everything else in an entry stays.
import {lines, refs, tags, tag, label, voltageScale} from './phases.js';
import {names} from './setup-phases.js';
import {parse, check as checkScript, describe} from './script.js';
import {equal} from './config-json.js';
import {zoneName} from './setup-zones.js';
import {extraProblems, extraChanges} from './setup-extras.js';

export const CHANNELS = 15;
export const roles = {grid: 'Grid (service main)', solar: 'Solar or other source', circuit: 'Circuit', subfeed: 'Subfeed (already counted elsewhere)', none: 'Not counted'};
export const set = (node, name, value) => {
  if (value === undefined || value === '') delete node[name];
  else node[name] = value;
};
// Write what the owner chose. A choice that means what the file already said
// puts the file's own value back, so trying something out leaves no trace.
const usual = {vphase: 0, vmult: 1, vchan: 0, role: 'circuit', reverse: false, double: false, signed: false, phase: 0};
export function put(node, old, name, value) {
  const plain = x => x === undefined || x === '' ? usual[name] : typeof x === 'string' && x.trim() && Number.isFinite(Number(x)) ? Number(x) : x;
  if (old && plain(old[name]) === plain(value)) set(node, name, old[name]);
  else set(node, name, value === false || (name in usual && node[name] === undefined && value === usual[name]) ? undefined : value);
}
export function restore(node, old) {
  for (const name of new Set([...Object.keys(node), ...Object.keys(old)])) {
    if (!Object.hasOwn(old, name)) delete node[name];
    else if (!equal(node[name], old[name])) node[name] = structuredClone(old[name]);
  }
}
// The meter keeps these in 32-bit floats: too large is infinite, too small is 0.
export const real = value => { const n = Math.fround(num(value)); return Number.isFinite(n) && n !== 0; };
// Typed, but no number: say how to write one. The field itself shows an example.
const typed = value => Number.isNaN(value) ? ' Write decimals with a point.' : '';
const num = value => value === undefined || value === null || value === '' ? NaN : Number(value);
export const vtOf = (tree, ct) => tree.inputs?.[Number(ct.vchan ?? 0)];
export const vts = tree => (tree.inputs ?? []).filter(x => x?.type === 'VT');

// ---- What this firmware does with a setting ----

export function support(info = {}) {
  const phases = Boolean(info.caps?.includes('phases'));
  const [major = 0, minor = 0] = String(info.fw ?? '').split('_').map(Number);
  // Older releases replace a shift beyond ±90° with 0 and only log it.
  return {phases, turn: phases || major > 26 || (major === 26 && minor >= 12) ? 360 : 90};
}

// ---- Sensors ----

// The list the meter uses for its phase corrections. Models are unique by name.
export const catalogue = tables => ({VT: tables?.VT ?? [], CT: tables?.CT ?? []});
// The burden resistors, read like the firmware (setConfig.cpp): the list in
// flash, else the one in the configuration. Text counts and null is 0. Where
// neither says anything the meter takes 24 Ω, from input number `known` on.
const ohms = x => typeof x === 'number' || typeof x === 'string' ? parseFloat(x) || 0 : 0;
export function burdensOf(flash, own) {
  const list = Array.isArray(flash) ? flash : Array.isArray(own) ? own : [];
  return {known: list.length, burdens: Array.from({length: CHANNELS}, (_, i) => i < list.length ? ohms(list[i]) : i ? 24 : 0)};
}
// A backup is restored with the list in the file. Correct one that says something else than flash.
export const staleBurdens = ({tree}, flash) => Array.isArray(flash) && tree.device?.burden !== undefined && !equal(burdensOf(flash).burdens, burdensOf(undefined, tree.device.burden).burdens);
// A save that failed can leave its list in flash. Until one succeeds, flash is not what fitted says.
export const owes = (s, result) => Boolean(s.owed) || ['left', 'new'].includes(result.burden);
// A checked list was written even if it matched every assumed value.
export function storedBurdens({burdens = [], fitted, flash, known, damaged, checkedBurdens, owed}) {
  if (!checkedBurdens && !owed && equal(burdens, fitted)) return {fitted, flash, known, damaged};
  return {fitted: [...burdens], flash: [...burdens], known: burdens.length, damaged: false, checkedBurdens: false, owed: false};
}
export function correctBurdens(doc, flash) { if (staleBurdens(doc, flash)) doc.tree.device.burden = [...flash]; }
// Only CTs that fit the input: a current output needs a burden, a voltage output none.
export const models = (tables, type, burden) => tables[type].filter(m => type === 'VT' || (m.type !== 'U' && (m.type === 'V') === !(burden > 0)));
export const model = (tables, input) => tables[input.type]?.find(m => m.model === input.model);
export const ctFactor = (turns, burden) => Number((turns / burden).toPrecision(4));
// Amps per volt for a CT, or line volts per input volt for a VT. The meter
// recomputes it from the turns when it has a burden.
export const calibration = (input, burden) => input.type !== 'VT' && num(input.turns) && burden > 0 ? num(input.turns) / burden : num(input.cal);

export function useModel(input, entry, burden) {
  if (!entry) { input.model = 'generic'; return; }
  input.model = entry.model;
  if (entry.type === 'U' && input.type === 'CT') return;
  set(input, 'phase', entry.phase);
  if (input.type === 'CT' && burden > 0) {
    input.turns = entry.turns;
    input.cal = ctFactor(entry.turns, burden);
  } else {
    delete input.turns;
    input.cal = entry.cal;
  }
}
export function setTurns(input, turns, burden, old, was = burden) {
  // The original calibration only goes with the original resistor.
  if (was === burden && old && old.model === input.model && (equal(old.turns, turns) || num(old.turns) === num(turns))) { set(input, 'turns', old.turns); set(input, 'cal', old.cal); return; }
  input.turns = turns;
  if (burden > 0 && turns > 0) input.cal = ctFactor(turns, burden);
}
export function addInput(tree, channel, type, burden) {
  tree.inputs ??= [];
  while (tree.inputs.length <= channel) tree.inputs.push(null);
  const taken = taking(tree);
  let name = `Input_${channel}`;
  while (taken.has(name.toLowerCase())) name += '_';
  tree.inputs[channel] = {channel, name, type, model: 'generic', phase: 0, ...(type === 'CT' && burden > 0 ? {turns: 0} : {cal: 0})};
  return tree.inputs[channel];
}
// The keys that belong to one type only. Unknown keys and the name stay.
export function changeType(input, type) {
  for (const name of ['turns', 'cal', 'vchan', 'vref', 'vphase', 'vmult', 'double', 'signed', 'role', 'phase_tag']) delete input[name];
  Object.assign(input, {type, model: 'generic', phase: 0, cal: 0});
}

// Everything that reads input n: other inputs, outputs, integrators, uploaders.
export function users(tree, n) {
  const found = [];
  (tree.inputs ?? []).forEach((x, i) => { if (x?.type === 'CT' && i !== n && Number(x.vchan ?? 0) === n) found.push({kind: 'reference', name: x.name}); });
  const scan = (list, kind) => (Array.isArray(list) ? list : []).forEach(item => {
    if (typeof item?.script === 'string' && [...item.script.matchAll(/@\s*(\d*)/g)].some(m => Number(m[1]) === n)) found.push({kind, name: item.name});
  });
  scan(tree.outputs, 'output');
  scan(tree.integrators, 'integrator');
  for (const [prop, value] of Object.entries(tree)) if (prop !== 'outputs' && prop !== 'integrators') scan(value?.outputs, prop);
  return found;
}

// ---- Price of electricity, for the cost a dashboard shows ----

const plain = x => x !== null && typeof x === 'object' && !Array.isArray(x);
export const currencies = 'USD CAD MXN EUR GBP CHF SEK NOK DKK ISK PLN CZK HUF RON BGN TRY UAH ILS ZAR AED SAR INR JPY KRW CNY HKD TWD SGD MYR THB IDR PHP VND AUD NZD BRL ARS CLP COP PEN'.split(' ');
// Only a flat price can be edited here: {rate, currency, export}. Anything with
// periods or parts, or in another form, was set elsewhere and stays as it is.
export function flat({ui}) {
  if (ui === undefined) return true;
  if (!plain(ui)) return false;
  if (ui.tariff === undefined) return true;
  if (!plain(ui.tariff)) return false;
  const {rate, currency, export: credit, ...more} = ui.tariff;
  const fits = (x, type) => x === undefined || typeof x === type;
  return fits(rate, 'number') && fits(credit, 'number') && fits(currency, 'string') &&
    !Object.values(more).some(x => x !== null && typeof x === 'object') && (rate !== undefined || !Object.keys(more).length);
}
// No rate means no cost, so the other two go with it. Unknown keys stay.
export function setTariff({tree, base}, {rate, currency, credit}) {
  if (!flat(base)) return;
  const on = rate !== undefined, node = tree.ui?.tariff ?? {};
  set(node, 'rate', rate);
  set(node, 'currency', on ? currency : undefined);
  set(node, 'export', on ? credit : undefined);
  const keep = Object.keys(node).length || equal(base.ui?.tariff, {});
  if (keep) (tree.ui ??= {}).tariff = node;
  else if (tree.ui) delete tree.ui.tariff;
  if (tree.ui && !Object.keys(tree.ui).length && base.ui === undefined) delete tree.ui;
}
function priceProblems({tree, base}) {
  const price = tree.ui?.tariff, found = [];
  if (!plain(price) || !flat(base) || equal(price, base.ui?.tariff)) return found;
  const bad = x => !(typeof x === 'number' && Number.isFinite(x) && x >= 0);
  if (price.rate === undefined) return found;
  if (bad(price.rate)) found.push('Enter the price as a number, 0 or more.' + typed(price.rate));
  if (!/^[A-Z]{3}$/.test(price.currency ?? '')) found.push('Choose the currency of the price.');
  if (price.export !== undefined && bad(price.export)) found.push('Enter the export rate as a number, 0 or more.' + typed(price.export));
  return found;
}

// ---- Names ----

export const taking = (tree, except) => new Set([...tree.inputs ?? [], ...tree.outputs ?? [], ...Array.isArray(tree.integrators) ? tree.integrators : []].filter(x => x && x !== except).map(x => String(x.name ?? '').toLowerCase()));
export function nameProblem(tree, node, output) {
  const name = String(node.name ?? '');
  if (!name) return 'Give it a name.';
  if (!/^[a-z]/i.test(name)) return 'Start the name with a letter.';
  if (!/^\w+$/.test(name)) return 'Use only letters, digits and "_".';
  if (name.length > (output ? 16 : 32)) return `Use at most ${output ? 16 : 32} characters.`;
  if (taking(tree, node).has(name.toLowerCase())) return 'Another input, output or integrator has this name.';
}

// ---- Problems that block a save ----

// Only what changed is judged by the stricter rules, so an old configuration
// with, say, a long name can still be saved after an unrelated edit.
export function problems(doc, can, burdens = []) {
  const {tree, base} = doc, svc = tree.device?.service, found = [];
  const add = (page, message, at, more) => found.push({page, at, text: message, ...more});
  const {name} = tree.device ?? {};
  if (name !== base.device?.name && !/^[a-z][a-z0-9]{3,7}$/i.test(name ?? '')) add('device', 'The device name needs 4 to 8 letters and digits, starting with a letter.');
  const zone = num(tree.timezone);
  // The meter counts whole minutes. Every zone in use is on a quarter hour.
  if (tree.timezone !== base.timezone && !(zone >= -12 && zone <= 14 && zone * 4 % 1 === 0)) add('device', 'The UTC offset must be between −12 and +14 hours, in steps of 0.25.' + typed(tree.timezone));
  found.push(...extraProblems(doc));
  for (const message of priceProblems(doc)) add('device', message);
  const labels = names(tree.device), own = tree.device?.phase_labels;
  const phases = !equal([svc, own], [base.device?.service, base.device?.phase_labels]);
  if (phases && svc && own) {
    const trimmed = own.map(l => String(l).trim()), wrong = trimmed.flatMap((l, i) => !l || trimmed.indexOf(l) < i ? [i] : []);
    if (wrong.length) add('device', `Give each phase a different label. Check line ${wrong.map(i => i + 1).join(' and ')}.`, undefined, {lines: wrong});
  }
  (tree.inputs ?? []).forEach((x, i) => {
    if (!x) return;
    const old = base.inputs?.[i], now = !equal(x, old), at = i;
    const say = message => add('inputs', message, at);
    if (now) {
      if (x.name !== old?.name) { const wrong = nameProblem(tree, x); if (wrong) say(wrong); }
      const cal = calibration(x, burdens[i]);
      // The meter keeps turns in 16 bits and drops a fraction. A CT with a
      // burden needs them, unless the file had only a calibration before.
      const turns = num(x.turns), must = x.type === 'CT' && burdens[i] > 0 && old?.type !== 'CT';
      if ((must || !equal(x.turns, old?.turns)) && x.type === 'CT' && (burdens[i] > 0 || x.turns !== undefined) && !(Number.isInteger(turns) && turns >= 1 && turns <= 65535)) say('Enter the turns as a whole number from 1 to 65535.');
      else if (!(real(cal) && cal > 0)) say('Enter a calibration above 0.' + typed(x.cal));
      if (x.phase !== old?.phase && x.phase !== undefined && !(Math.abs(num(x.phase)) <= 90)) say('The sensor phase must be between −90° and +90°.' + typed(x.phase));
      if (x.type === 'CT') {
        const vt = vtOf(tree, x);
        if (vt?.type !== 'VT') say('Choose a voltage input as its reference.');
        const shift = num(x.vphase ?? 0);
        if (x.vphase !== old?.vphase && !(Math.abs(shift) <= can.turn)) {
          say(can.turn < 360 && Math.abs(shift) <= 360 ? 'This firmware ignores a shift beyond ±90°. Update it first, or use a voltage input on that phase.' : 'Enter a shift between −360° and +360°.' + typed(x.vphase));
        }
        if (x.vmult !== old?.vmult && x.vmult !== undefined && !(real(x.vmult) && real(2 * num(x.vmult)))) say('The voltage multiplier must be a number other than 0.' + typed(x.vmult));
      }
    }
    if ((now || phases) && svc && tag(x) !== undefined && !(x.type === 'VT' ? [...lines(svc), ...refs(svc)] : tags(svc)).includes(tag(x))) {
      say(`Its phase ${label(tag(x), labels)} does not exist on this service.`);
    }
  });
  // A reference can disappear while the CT itself stays as it was.
  (tree.inputs ?? []).forEach((x, i) => {
    if (x?.type === 'CT' && equal(x, base.inputs?.[i]) && base.inputs?.[Number(x.vchan ?? 0)]?.type === 'VT' && vtOf(tree, x)?.type !== 'VT') add('inputs', 'Its voltage reference was removed.', i);
  });
  (tree.outputs ?? []).forEach((o, i) => {
    const old = before(doc, o);
    if (!old || o.name !== old.name) { const wrong = nameProblem(tree, o, true); if (wrong) add('outputs', wrong, i); }
    if (old && equal(o.script, old.script)) return;
    const {tokens, reason} = parse(o.script);
    const first = tokens ? checkScript(tokens, {inputs: tree.inputs, integrators: tree.integrators, unit: o.units}).find(p => p.level === 'error')?.text : reason;
    if (first) add('outputs', first, i);
  });
  return found;
}

// ---- What a save would change ----

// The stored version of an output, wherever it moved to and whatever its name is now.
export const before = (doc, output) => doc.base.outputs?.[doc.entries.indexOf(output)];
const fields = {name: 'Name', type: 'Type', model: 'Model', turns: 'Turns', cal: 'Calibration', phase: 'Sensor phase', vchan: 'Voltage reference',
  vphase: 'Shift', vmult: 'Voltage multiplier', phase_tag: 'Phase', role: 'Role', reverse: 'Reverse', double: 'Double', signed: 'Allow negative', units: 'Unit', script: 'Calculation'};

export function changes(doc) {
  const {tree, base} = doc, list = [];
  const show = (prop, value, from) => {
    if (value === undefined) return prop === 'phase_tag' ? 'automatic' : prop === 'vchan' ? show(prop, 0, from) : ['reverse', 'double', 'signed'].includes(prop) ? 'off' : 'not set';
    if (value === true || value === false) return value ? 'on' : 'off';
    if (prop === 'phase_tag') return label(value, names(from.device));
    if (prop === 'vchan') return from.inputs?.[value]?.name ?? `input ${value}`;
    if (prop === 'script') { const {tokens} = parse(value); return tokens ? describe(tokens, from.inputs) : String(value); }
    return prop === 'role' ? roles[value]?.split(' (')[0] ?? String(value) : String(value);
  };
  const compare = (page, title, old, now, at) => {
    for (const prop of Object.keys(fields)) {
      const a = show(prop, old[prop], base), b = show(prop, now[prop], tree);
      if (!equal(old[prop], now[prop]) && a !== b) list.push({page, at, title, what: fields[prop], from: a, to: b});
    }
  };
  const device = (what, from, to) => { if (!equal(from, to)) list.push({page: 'device', title: 'Device', what, from: from === undefined ? 'not set' : String(from), to: to === undefined ? 'not set' : String(to)}); };
  device('Name', base.device?.name, tree.device?.name);
  device('Time zone', base.device?.tz && zoneName(base.device.tz), tree.device?.tz && zoneName(tree.device.tz));
  const offset = value => Number.isFinite(num(value)) ? num(value) : value;
  device('UTC offset', offset(base.timezone), offset(tree.timezone));
  if (!equal(base.dstrule, tree.dstrule)) list.push({page: 'device', title: 'Device', what: 'Daylight time', from: base.dstrule ? 'on' : 'off', to: tree.dstrule ? 'on, new rule' : 'off'});
  list.push(...extraChanges(doc));
  device('Service', base.device?.service, tree.device?.service);
  device('Phase labels', base.device?.phase_labels, tree.device?.phase_labels);
  if (flat(base)) for (const [prop, what] of [['rate', 'Price per kWh'], ['currency', 'Currency'], ['export', 'Export rate per kWh']]) device(what, base.ui?.tariff?.[prop], tree.ui?.tariff?.[prop]);
  for (let i = 0; i < Math.max(base.inputs?.length ?? 0, tree.inputs?.length ?? 0); i++) {
    const old = base.inputs?.[i], now = tree.inputs?.[i];
    if (old && now) compare('inputs', `Input ${i} · ${old.name}`, old, now, i);
    else if (now) list.push({page: 'inputs', at: i, title: `Input ${i} · ${now.name}`, what: 'Added', to: `${now.type} ${now.model}`});
    else if (old) list.push({page: 'inputs', at: i, title: `Input ${i} · ${old.name}`, what: 'Removed'});
  }
  const outputs = tree.outputs ?? [];
  outputs.forEach((o, i) => {
    const old = before(doc, o);
    if (old) compare('outputs', `Output · ${old.name}`, old, o, i);
    else list.push({page: 'outputs', at: i, title: `Output · ${o.name}`, what: 'Added', to: show('script', o.script, tree)});
  });
  doc.entries.forEach((o, i) => { if (!outputs.includes(o)) list.push({page: 'outputs', title: `Output · ${base.outputs[i].name}`, what: 'Removed'}); });
  const places = outputs.map(o => doc.entries.indexOf(o)).filter(i => i >= 0);
  if (places.some((n, i) => i && n < places[i - 1])) list.push({page: 'outputs', title: 'Outputs', what: 'New order'});
  return list;
}

// What Home Assistant makes of it. Checked against its iotawatt integration in
// release 2026.12.3 and ha-iotawattpy 0.3.0:
// - An input is known by channel and unit (unique ID MAC-input-1-Watts). A new
//   name only changes the name that is shown. The entity ID and history stay.
// - An output is known by its name alone. A new name is a new sensor.
// - Watts add an energy sensor, "name.wh". Voltage inputs have none.
// - A type or unit that changes under the same key keeps its old label until
//   the integration is loaded again.
// Each entry: ids that stop, what happened, and "reload" if that is needed.
const slug = name => 'sensor.' + String(name).toLowerCase().replace(/\W+/g, '_');
const unitOf = o => String(o.units ?? 'Watts').toLowerCase();
const sensorsOf = (name, watts) => watts ? [slug(name), slug(name + '.wh')] : [slug(name)];
export function entities(doc) {
  const {tree, base} = doc, list = [], outputs = tree.outputs ?? [];
  (base.inputs ?? []).forEach((old, i) => {
    if (!old) return;
    const now = tree.inputs?.[i], ct = old.type === 'CT', ids = sensorsOf(old.name, ct);
    if (!now) list.push({what: 'removed', ids, from: old.name});
    else if (now.type !== old.type) list.push({what: 'type', ids, from: old.name, to: now.name, energy: ct, reload: true});
    else if (now.name !== old.name) list.push({what: 'label', ids, from: old.name, to: now.name});
  });
  doc.entries.forEach((o, i) => {
    const old = base.outputs[i], watts = unitOf(old) === 'watts', ids = sensorsOf(old.name, watts);
    const now = outputs.find(x => x.name === old.name);
    if (!now) list.push({what: outputs.includes(o) ? 'renamed' : 'removed', ids, from: old.name, ...(outputs.includes(o) && {to: o.name, energy: unitOf(o) === 'watts'})});
    else if (unitOf(now) !== unitOf(old)) list.push({what: 'unit', ids: watts ? ids.slice(1) : [], from: old.name, to: now.units, energy: watts, reload: true});
  });
  return list;
}
// One line for a form or the review.
export function consequence({what, ids, from, to, energy}) {
  const both = ids.join(' and '), stop = ids.length > 1 ? 'stop' : 'stops';
  if (what === 'label') return `${both} ${ids.length > 1 ? 'keep' : 'keeps'} working with the full history. Home Assistant only shows "${to}" as the name.`;
  if (what === 'renamed') return `${both} ${stop} and ${ids.length > 1 ? 'keep' : 'keeps'} the old history. "${to}" becomes a new sensor${energy ? ' and an energy sensor' : ''}.`;
  if (what === 'removed') return `${both} ${ids.length > 1 ? 'are' : 'is'} removed.`;
  if (what === 'type') return `${both} ${stop}. "${to}" becomes a ${energy ? 'voltage sensor' : 'power and an energy sensor'} after you reload the integration.`;
  return `${slug(from)} changes to ${to}${energy ? `, and its energy sensor ${both} stops` : ''}. Reload the integration, or it keeps the old unit.`;
}

// ---- What the reading would become ----

// {value} in the reading's own unit, or {reason}. saved and next are input
// entries, reading is the meter's value for saved, was its burden back then.
export function preview(tree, saved, next, burden, reading, was = burden) {
  if (reading === null || reading === undefined) return {reason: 'No reading'};
  if (!saved || saved.type !== next.type) return {reason: 'Known after saving'};
  const ratio = calibration(next, burden) / calibration(saved, was);
  if (!Number.isFinite(ratio)) return {reason: 'Known after saving'};
  if (next.type === 'VT') return {value: reading * ratio};
  if (Number(saved.vchan ?? 0) !== Number(next.vchan ?? 0)) return {reason: 'Known after saving, because the voltage reference changes'};
  const turn = x => Number(x.vphase ?? 0) + (x.reverse ? 180 : 0) + (voltageScale(x) < 0 ? 180 : 0);
  const angle = ((turn(next) - turn(saved)) % 360 + 360) % 360;
  if (angle !== 0 && angle !== 180) return {reason: 'Known after saving, because the shift changes'};
  const value = reading * ratio * Math.abs(voltageScale(next) / voltageScale(saved)) * (angle ? -1 : 1);
  if (!next.signed) return {value: Math.abs(value)};
  if (!saved.signed) return {value: Math.abs(value), sign: true}; // the meter hid the sign until now
  return {value};
}
