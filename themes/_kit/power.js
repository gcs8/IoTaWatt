import {lines, tags, label, services, infer, reference, voltageScale} from './phases.js';
import {number, factor} from './format.js';

// Retain only the wiring and feeder numbers. Never keep the config tree,
// uploader settings, or the expression itself in the dashboard state.
export function wiring(config) {
  const inputs = config.inputs || [];
  const svc = config.device?.service;
  return {svc, labels: config.device?.phase_labels, tariff: config.ui?.tariff,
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
  const inputs = meta.in.map(({ch, n, t, ph, ph_src, role, vc, f}) => {
    const sample = samples.get(ch);
    const fault = sample?.[3];
    const value = fault ? null : number(sample?.[1]);
    const extra = config?.inputs[ch]?.name === n ? config.inputs[ch] : null;
    const tag = legacy ? extra?.ph : ph;
    const phase = tags(svc).includes(tag) ? tag : null;
    const row = {ch, name: n, vt: t === 'V', value, phase, fault, model: extra?.model,
      phaseName: phase ? display(phase) : phases.length ? 'Unknown' : '', source: ph_src};
    if (row.vt) return {...row, hz: fault ? null : number(sample?.[2])};
    if (extra?.role) hasRoles = true;
    const pf = number(sample?.[4]);
    let va = value === null ? null : number(sample?.[2]);
    if (legacy) va = pf && value ? Math.abs(value / pf) : null;
    const ref = legacy ? extra?.vc : vc;
    const vt = samples.get(ref);
    const scale = extra?.scale ?? (f & 1 ? 2 : phase?.length === 2 && phases.length === 3 ? Math.sqrt(3) : 1);
    const voltage = !vt?.[3] && number(vt?.[1]) * Math.abs(scale);
    const amps = voltage > 0 && va !== null ? va / voltage : null;
    const reactive = va === null ? null : Math.sqrt(Math.max(0, va ** 2 - value ** 2));
    return {...row, role: (legacy ? extra?.role : role) || 'circuit', vc: ref, shift: extra?.shift,
      va, amps, reactive, pf: factor(value, va)};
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
  return {svc, inputs, outputs, scope, selected, total, va, amps, balance, ref: inputs.find(i => i.vt && i.ch === 0)};
}

function rollup(svc, phases, display, inputs, selected) {
  if (!phases.length) return null;
  const missing = selected.filter(i => !i.phase || i.value === null).length;
  const rows = phases.map(tag => {
    const group = selected.filter(i => i.phase?.includes(tag) && i.value !== null);
    const vt = inputs.find(i => i.vt && i.phase === tag && i.value !== null);
    const assumed = group.map(i => inputs.find(v => v.vt && v.ch === i.vc)).find(v => v?.value != null);
    const parts = group.map(i => ({w: i.value / i.phase.length, amps: i.amps}));
    return {tag, name: display(tag), watts: sum(parts, 'w'), amps: sum(parts, 'amps'),
      approx: group.some(i => i.phase.length === 2), volts: vt?.value ?? assumed?.value, measured: !!vt};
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