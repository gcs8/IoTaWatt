import {lines, tags, label, services, infer, reference, voltageScale} from './phases.js';
import {number, factor} from './format.js';

// Tells two configurations apart without keeping either. Not a secure hash.
export function fingerprint(value) {
  let a = 0xdeadbeef, b = 0x41c6ce57;
  for (const letter of JSON.stringify(value) ?? '') {
    const code = letter.codePointAt(0);
    a = Math.imul(a ^ code, 2654435761);
    b = Math.imul(b ^ code, 1597334677);
  }
  return ((a ^ a >>> 15) >>> 0).toString(36) + ((b ^ b >>> 13) >>> 0).toString(36);
}

// Retain only the wiring and feeder numbers. Never keep the config tree,
// uploader settings, or the expression itself in the dashboard state.
export function wiring(config) {
  const inputs = config.inputs || [];
  const svc = config.device?.service;
  // Calibration, formulas and integrators decide what the logs' numbers mean.
  const mark = fingerprint([config.device, inputs, config.outputs, config.integrations, config.integrators]);
  return {svc, mark, labels: config.device?.phase_labels, tariff: config.ui?.tariff,
    inputs: inputs.map(i => i && ({name: i.name, vt: i.type === 'VT', role: i.role, model: i.model,
      scale: voltageScale(i), vc: i.vchan ?? i.vref ?? 0, shift: i.vphase ?? 0,
      ph: i.type === 'VT' ? reference(svc, i) : infer(svc, i, inputs[i.vchan ?? i.vref ?? 0])})),
    feeds: new Map((config.outputs || []).filter(Boolean).map(o => [o.name,
      [...new Set(Array.from(String(o.script).matchAll(/@(\d+)/g), match => Number(match[1])))]]))};
}

// Empty, incomplete and zero are distinct. In particular a faulted zero is
// not a reading, and a net sum of mains plus branch circuits is meaningless.
export function sum(rows, field) {
  if (!rows.length || !rows.every(row => Number.isFinite(row[field]))) return null;
  return rows.reduce((total, row) => total + row[field], 0);
}

export function readings(data, config) {
  const {meta, legacy} = data;
  const svc = legacy ? config?.svc : meta.svc;
  const phases = lines(svc);
  const labels = legacy ? config?.labels : meta.ph_labels;
  const display = tag => label(tag, labels?.length === phases.length ? labels : services[svc]);
  const samples = new Map(data.in.map(row => [row[0], row]));
  let hasRoles = false;
  const known = tag => tags(svc).includes(tag) ? tag : null;
  const extras = ch => config?.inputs[ch]?.name === meta.in.find(i => i.ch === ch)?.n ? config.inputs[ch] : null;
  const phaseOf = ch => known(legacy ? extras(ch)?.ph : meta.in.find(i => i.ch === ch)?.ph);
  const inputs = meta.in.map(({ch, n, t, ph_src, role, vc, f}) => {
    const sample = samples.get(ch);
    const fault = sample?.[3];
    const value = fault ? null : number(sample?.[1]);
    const extra = extras(ch);
    const phase = phaseOf(ch);
    const row = {ch, name: n, vt: t === 'V', value, phase, fault, model: extra?.model,
      phaseName: phase ? display(phase) : phases.length ? 'Unknown' : '', source: ph_src};
    if (row.vt) return {...row, hz: fault ? null : number(sample?.[2])};
    if (extra?.role) hasRoles = true;
    const pf = number(sample?.[4]);
    let va = value === null ? null : number(sample?.[2]);
    // Older firmware reports 0 W and PF 0 for anything under 2 W, whatever its
    // VA. That channel is idle, not missing. Its share of a sum is about zero.
    const idle = Boolean(legacy) && value === 0 && pf === 0;
    if (legacy) va = idle ? 0 : pf && value ? Math.abs(value / pf) : null;
    const ref = legacy ? extra?.vc : vc;
    const vt = samples.get(ref);
    // Without the config, assume that a line-to-line load reads its voltage
    // from a VT on one line. If the VT itself spans two, or its wiring is
    // unknown, the scale is unknown too.
    const pair = phase?.length === 2 && phases.length === 3;
    const spanned = phases.length === 3 && phaseOf(ref)?.length === 2;
    const scale = extra?.scale ?? (f & 1 ? 2 : spanned || pair && !phaseOf(ref) ? null : pair ? Math.sqrt(3) : 1);
    const voltage = !vt?.[3] && scale !== null && number(vt?.[1]) * Math.abs(scale);
    const amps = idle ? 0 : voltage > 0 && va !== null ? va / voltage : null;
    const reactive = va === null ? null : Math.sqrt(Math.max(0, va ** 2 - value ** 2));
    return {...row, role: (legacy ? extra?.role : role) || 'circuit', vc: ref, shift: extra?.shift,
      va, amps, reactive, idle, pf: factor(value, va)};
  });
  const outputs = meta.out.map(({n, u}, i) => ({name: n, unit: u, value: number(data.out?.[i]),
    feeds: config?.feeds.get(n)}));
  const cts = inputs.filter(i => !i.vt);
  const grid = cts.filter(i => i.role === 'grid');
  // A role applies only if the configured input is the one being read. If any
  // did not match, a main may be missing from the total, so claim nothing.
  const lost = legacy && config?.inputs.some((c, ch) => c?.role && !c.vt && !meta.in.some(i => i.ch === ch && i.n === c.name));
  const unknown = legacy && (!hasRoles || lost);
  const selected = unknown ? cts : grid.length ? grid : cts.filter(i => i.role === 'circuit');
  const total = sum(selected, 'value');
  const va = sum(selected, 'va');
  const amps = sum(selected, 'amps');
  const scope = unknown ? 'CT sum · roles unknown' : grid.length ? 'Grid mains' : 'Circuits only';
  const balance = rollup(svc, phases, display, inputs, selected);
  // Sums of VA and amps are approximate if they count idle channels as zero.
  const approx = selected.some(i => i.idle);
  return {svc, inputs, outputs, scope, selected, total, va, amps, approx, balance, ref: inputs.find(i => i.vt && i.ch === 0)};
}

// Current on one line of a three-phase service. Currents in different phases
// add as vectors: a load between A and B draws A's current and returns it on B.
// PF gives the size of the angle but not lead or lag, so assume lag.
const angles = {A: 0, B: -120, C: 120, AB: 30, BC: -90, CA: 150};
function lineAmps(line, group) {
  let x = 0, y = 0;
  for (const {phase, value, va, amps} of group) {
    if (value === null || amps === null) return null;
    const lag = va > 0 ? Math.acos(Math.min(1, Math.abs(value) / va)) : 0;
    const angle = angles[phase] * Math.PI / 180 - lag;
    const size = amps * (value < 0 ? -1 : 1) * (phase[0] === line ? 1 : -1);
    x += size * Math.cos(angle);
    y += size * Math.sin(angle);
  }
  return Math.hypot(x, y);
}

function rollup(svc, phases, display, inputs, selected) {
  if (!phases.length) return null;
  const missing = selected.filter(i => !i.phase || i.value === null).length;
  const rows = phases.map(tag => {
    // One missing reading withholds the phase. A partial sum would look whole.
    const group = selected.filter(i => i.phase?.includes(tag));
    const vt = inputs.find(i => i.vt && i.phase === tag && i.value !== null);
    const assumed = group.map(i => inputs.find(v => v.vt && v.ch === i.vc)).find(v => v?.value != null);
    const pairs = group.some(i => i.phase.length === 2);
    const parts = group.map(i => ({w: i.value === null ? null : i.value / i.phase.length, amps: i.amps}));
    return {tag, name: display(tag), watts: sum(parts, 'w'),
      amps: pairs && phases.length === 3 ? lineAmps(tag, group) : sum(parts, 'amps'),
      approx: pairs, ampsApprox: pairs || group.some(i => i.idle), volts: vt?.value ?? assumed?.value, measured: !!vt};
  });
  let imbalance, neutral;
  if (!missing && rows.length > 1 && rows.every(r => r.watts > 50)) {
    const mean = sum(rows, 'watts') / rows.length;
    imbalance = 100 * Math.max(...rows.map(r => Math.abs(r.watts - mean))) / mean;
  }
  // A pair contributes no neutral current. Do not infer a neutral from
  // mixed import/export, missing currents or a line-to-line approximation.
  if (!missing && rows.every(r => r.amps !== null && !r.approx) && selected.every(i => i.value >= 0)) {
    const [a, b, c] = rows.map(r => r.amps);
    if (svc === 'split') neutral = Math.abs(a - b);
    if (svc === 'three') neutral = Math.hypot(a - (b + c) / 2, (b - c) * Math.sqrt(3) / 2);
  }
  return {rows, missing, imbalance, neutral};
}