// What a CT's settings mean for its phase and sign. The canonical tags and the
// inference table live in phases.js.
import {services, refs, tags, tag, label, reference, infer, voltageScale, derived} from './phases.js';

const mod = (n, base) => ((n % base) + base) % base;
const near = angle => Math.abs(mod(angle + 180, 360) - 180) <= 12; // the snap infer() allows
const sameScale = (a, b) => Math.abs(a - b) <= 0.02;
export const degrees = n => `${n > 0 ? '+' : n < 0 ? '−' : ''}${Math.abs(n)}°`;

// Three things turn the signal around: a 180° shift, Reverse and a negative
// multiplier. Compare what they add up to with what the phase needs.
//   line      the voltage reference and scale fit the tag (either way around)
//   flipped   ...but the sign is the opposite of a clamp facing the load
//   assist    what supplies the half turn, if anything does
//   askew     the shift is not a multiple of what this phase allows
//   cancels   two half turns that undo each other, as text
//   both      a 240 V load without Double: right if both wires pass the CT
//   settings  the values that would fit, for an explicit "use these"
// Without settings there is nothing to offer: the wiring is not known.
export function wiring(svc, ct, vt) {
  const resolved = infer(svc, ct, vt);
  const inferred = infer(svc, {...ct, phase_tag: undefined}, vt);
  const result = {resolved, inferred, explicit: tag(ct), reference: reference(svc, vt), shift: Number(ct.vphase ?? 0), scale: voltageScale(ct)};
  const need = derived(svc, svc === 'single' ? 'A' : resolved, vt);
  if (!need) return result;
  const pair = svc === 'split' && resolved === 'AB', size = Math.abs(result.scale);
  const turned = Boolean(ct.reverse) !== result.scale < 0;
  const off = result.shift - need.vphase;
  const straight = near(off), half = near(off - 180);
  const scaled = sameScale(size, voltageScale(need)) || (pair && sameScale(size, 1));
  const vmult = Number(ct.vmult ?? 1);
  const shifted = (half && !near(result.shift)) || near(result.shift - 180);
  Object.assign(result, {line: (straight || half) && scaled, flipped: (straight || half) && half !== turned, askew: !straight && !half, both: pair && (straight || half) && sameScale(size, 1),
    assist: ct.reverse ? 'reverse' : shifted ? 'shift' : result.scale < 0 ? 'multiplier' : null});
  if (result.line) {
    const turns = [ct.reverse && 'Reverse', shifted && 'the shift', result.scale < 0 && 'the negative multiplier'].filter(Boolean);
    if (ct.reverse && result.scale < 0) result.cancels = 'Reverse and the negative multiplier';
    else if (!result.flipped && turns.length === 2) result.cancels = turns.join(' and ');
    return result;
  }
  if (pair && !scaled && !result.askew) return result;
  // Keep the sign the owner has now. A shift from the table that includes a
  // half turn (180, 300, 60 and so on) corrects a clamp facing backwards.
  const lineToLine = sameScale(size, 1.732) && svc === 'three';
  const steps = lineToLine ? [150, 270, 30] : svc === 'split' ? [] : [180, 300, 60];
  const extra = steps.some(step => near(result.shift - step)) ? 180 : 0;
  // Without it use the values of the built-in UI, which looks them up exactly.
  const shift = straight || half ? result.shift : extra ? mod(need.vphase, 360) - 180 : need.vphase;
  const sign = vmult < 0 ? -1 : 1;
  result.settings = {vphase: shift, ...(scaled || pair ? {vmult, double: Boolean(ct.double)} : {vmult: sign * need.vmult, double: need.double})};
  return result;
}

// A VT that measures the wanted phase itself beats any shift.
export function direct(svc, ct, vts) {
  const want = tag(ct);
  return refs(svc).includes(want) ? vts.find(vt => reference(svc, vt) === want && vt.channel !== Number(ct.vchan ?? 0)) : undefined;
}

export const names = device => {
  const own = device?.phase_labels, usual = services[device?.service] ?? [];
  return Array.isArray(own) && own.length === usual.length ? own : usual;
};

// One or two plain sentences, for example
// "This CT is on L2 and uses the L1 reference with a 180° shift."
export function explain(svc, ct, vt, labels) {
  const w = wiring(svc, ct, vt), show = t => label(t, labels);
  const shift = w.shift === 0 ? 'no shift' : `a ${degrees(w.shift)} shift`;
  const scale = sameScale(w.scale, 1) ? '' : ` and ×${Number(w.scale.toFixed(3))} voltage`;
  if (!svc) return `This CT uses "${vt?.name ?? 'no voltage input'}" with ${shift}${scale}. Choose a service type under Device to see its phase.`;
  if (vt?.type !== 'VT') return 'Choose a voltage reference for this CT.';
  const placed = refs(svc).includes(w.reference);
  const from = svc === 'single' ? 'the voltage reference' : placed ? `the ${show(w.reference)} reference` : `"${vt.name}", which has no ${svc === 'three_delta' ? 'known pair of lines' : 'phase'} yet,`;
  const uses = `uses ${from} with ${w.shift === 180 || w.shift === -180 ? 'a 180° shift' : shift}${scale}`;
  if (!tags(svc).includes(w.resolved)) return `The phase of this CT is unknown. It ${uses}.${unknown(svc, placed)}`;
  const pair = w.resolved.length === 2 ? `spans ${show(w.resolved)}` : svc === 'single' ? 'is on the only line' : `is on ${show(w.resolved)}`;
  const text = `This CT ${pair} and ${uses}.`;
  if (w.both) return text + ' That is right if both wires of the load pass through it in opposite directions, or if two CTs are combined into one. For a clamp on one wire turn on Double, which counts on the same current in both wires.';
  if (!w.line) {
    if (w.askew && svc === 'split') return text + ' On split phase only 0° and 180° fit. With this shift the power would be wrong.';
    if (w.settings && svc === 'split' && sameScale(Math.abs(w.scale), 2)) return text + ` Double is for a load between ${show('AB')}. On one line it reads twice the power.`;
    if (w.settings) return text + ' For a clamp on one wire of that phase these settings do not fit.';
    if (!placed && svc !== 'three_delta') return text + ' Set the phase of that voltage input under Device to check these settings.';
    return text + (svc === 'split' ? ' That voltage is unusual for a 240 V load. Compare the reading with a known load.' : unknown(svc, placed));
  }
  if (w.cancels) return `${text} ${w.cancels[0].toUpperCase()}${w.cancels.slice(1)} cancel each other out.${w.flipped ? ' What is left fits only a clamp that faces the other way.' : ''}`;
  if (w.assist === 'reverse' && svc === 'split' && !w.explicit && w.resolved.length === 1) {
    return `${text} Reverse is on. If that is because the CT is on the other line, set the phase to ${show(w.resolved === 'A' ? 'B' : 'A')}.`;
  }
  if (w.assist === 'reverse') return text + (w.flipped ? ' Reverse turns its sign around, as for a clamp that faces the other way.' : ' Reverse supplies the half turn that this phase needs.');
  if (w.flipped && w.assist) return text + ' The half turn corrects a clamp that faces the other way.';
  if (w.flipped) return text + ' That fits only a clamp that faces the other way.';
  return text;
}
const unknown = (svc, placed) => svc !== 'three_delta' ? ''
  : placed ? ' On delta the current of one line belongs to two loads, so it is not known whether these settings fit. Compare the reading with a known load.'
    : ' On delta a voltage input spans two lines. Set under Device which two, or it is not known whether these settings fit.';
