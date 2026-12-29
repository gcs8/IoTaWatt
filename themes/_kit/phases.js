// Tags describe wiring. Numeric input.phase is a sensor calibration, never a tag.
export const services = {
  single: ['L1'], split: ['L1', 'L2'], three: ['A', 'B', 'C'], three_delta: ['A', 'B', 'C']
};
const pairs = ['AB', 'BC', 'CA'];
const mod = (n, base) => ((n % base) + base) % base;
export const tag = input => input.phase_tag;
export const lines = svc => [...'ABC'].slice(0, services[svc]?.length || 0);
export const tags = svc => [...lines(svc), ...pairs.filter(p => lines(svc).includes(p[1]) && lines(svc).includes(p[0]))];
export const label = (phase, names) => [...lines('three'), ...pairs].includes(phase)
  ? [...phase].map(p => names['ABC'.indexOf(p)] || p).join('-') : phase;

// What a voltage input can measure. Three-wire delta has no neutral, so there
// it always spans two lines. A single line does not say which two.
export const refs = svc => svc === 'three_delta' ? pairs : lines(svc);

export function reference(svc, vt) {
  return vt?.type === 'VT' ? (svc === 'single' ? 'A' : tag(vt)) : undefined;
}

export const voltageScale = ct => (ct.vmult ?? 1) * (ct.double ? 2 : 1);
const sameScale = (a, b) => Math.abs(a - b) <= 0.02;

export function infer(svc, ct, vt) {
  if (!svc) return 'none';
  if (tag(ct)) return tag(ct);
  if (svc === 'split' && ct.double) return 'AB';
  // Delta: a clamp without a tag can be on one line or on one load.
  if (svc === 'three_delta') return 'unknown';
  const p = lines(svc).indexOf(reference(svc, vt));
  if (p < 0) return 'unknown';
  const angle = Number(ct.vphase ?? 0);
  const snap = Math.round(angle / 30) * 30;
  if (!Number.isFinite(angle) || Math.abs(angle - snap) > 12) return 'unknown';
  const shift = mod(snap, 360);
  const scale = voltageScale(ct);
  if (sameScale(scale, 1)) {
    if (svc === 'single') return shift % 180 === 0 ? 'A' : 'unknown';
    if (svc === 'split') return shift % 180 === 0 ? 'AB'[(p + shift / 180) % 2] : 'unknown';
    const step = [0, 120, 240, 180, 300, 60].indexOf(shift);
    if (step >= 0) return 'ABC'[(p + step) % 3];
  }
  if (lines(svc).length === 3 && sameScale(scale, 1.732)) {
    const step = [330, 90, 210].indexOf(shift);
    if (step >= 0) return pairs[(p + step) % 3];
  }
  return 'unknown';
}

// An explicit tag does not silently change sampling. Offer a separate action.
export function suggestion(svc, ct, vt) {
  const next = derived(svc, tag(ct), vt);
  if (!next) return null;
  const shift = ct.vphase ?? 0;
  // Without doubling a 240 V load is right too, if both of its wires pass
  // through the CT or two CTs are combined. Only the owner knows. The shift
  // still has to be 0° or 180°.
  if (svc === 'split' && tag(ct) === 'AB' && sameScale(voltageScale(ct), 1)) {
    return Math.abs(mod(shift + 90, 180) - 90) <= 12 ? null : {vphase: 0, vmult: ct.vmult ?? 1, double: Boolean(ct.double)};
  }
  const delta = mod(next.vphase - shift, 360);
  // Either the shift or Reverse can encode clamp polarity. A phase tag
  // alone can't tell which way the clamp faces. Keep a half turn either way.
  const keepShift = delta === 0 || Math.abs(delta - 180) <= 12;
  if (ct.reverse && !keepShift) return null;
  const scale = voltageScale(ct);
  if (!(scale > 0)) return null; // A negative multiplier can encode polarity too.
  const keepScale = sameScale(scale, voltageScale(next));
  if (keepShift && keepScale) return null;
  if (keepShift) next.vphase = shift;
  if (keepScale) {
    next.vmult = ct.vmult ?? 1;
    next.double = Boolean(ct.double);
  }
  return next;
}

export function derived(svc, phase, vt) {
  const p = refs(svc).indexOf(reference(svc, vt));
  if (p < 0 || !tags(svc).includes(phase)) return null;
  // Line-to-line loads follow a line-to-line reference like lines follow a
  // line. The power of one delta line depends on wiring this can't know.
  if (svc === 'three_delta') return phase.length === 2 ? {vphase: 120 * mod(pairs.indexOf(phase) - p, 3), vmult: 1, double: false} : null;
  if (phase.length === 1) {
    const steps = mod('ABC'.indexOf(phase) - p, lines(svc).length);
    return {vphase: steps * (svc === 'split' ? 180 : 120), vmult: 1, double: false};
  }
  if (svc === 'split') return {vphase: 0, vmult: 1, double: true};
  return {vphase: [-30, 90, -150][mod(pairs.indexOf(phase) - p, 3)], vmult: 1.732, double: false};
}
