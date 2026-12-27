// Setup / Inputs / Burden resistors. The values live in the meter's flash and in
// the configuration, and the meter reads them only when it loads a
// configuration. save() in config.js therefore writes both, see plan().
import {equal} from './config-json.js';
import {fmt} from './format.js';
import {calibration, ctFactor, model, real, CHANNELS} from './setup-model.js';
import {el, field, number, group, note, toggle} from './setup-ui.js';

const num = value => value === undefined || value === null || value === '' ? NaN : Number(value);
const ohms = value => value > 0 ? `${value} Ω` : value === 0 ? 'none' : 'not a number';
const valid = value => value === 0 || (value > 0 && real(value));
export const usual = [5, 900]; // amps per volt, as the built-in UI has it

// s.fitted is what the meter has, s.burdens the draft. The rest of Setup reads
// the draft. A CT keeps its turns, so its calibration follows the resistor.
const parked = new WeakMap();
export function setBurden(s, channel, value) {
  s.burdens[channel] = value === 0 ? 0 : value ?? NaN;
  list(s);
  applyBurden(s, channel);
}
function list(s) {
  const {tree, base} = s.doc;
  const device = tree.device ??= {}, listed = base.device?.burden;
  if (!plan(s)) { if (listed === undefined) delete device.burden; else device.burden = structuredClone(listed); }
  else device.burden = [...s.burdens];
}
// Restoring an input or its model must not undo a separate resistor edit.
export function applyBurden(s, channel) {
  const {tree, base} = s.doc, x = tree.inputs?.[channel], old = base.inputs?.[channel], value = s.burdens[channel];
  if (x?.type !== 'CT' || !valid(value)) return;
  if (value > 0) {
    if (parked.has(x) && x.turns === undefined && x.cal === undefined) Object.assign(x, parked.get(x));
    parked.delete(x);
    if (num(x.turns) > 0) x.cal = value === s.fitted[channel] && old?.type === 'CT' && equal(x.turns, old.turns) ? old.cal : ctFactor(x.turns, value);
  } else if (x.turns !== undefined) {
    // Turns say nothing without a resistor, and the old calibration would be wrong.
    parked.set(x, {turns: x.turns, cal: x.cal});
    delete x.turns;
    delete x.cal;
  }
}
const incomplete = s => s.damaged || s.known < CHANNELS;
// Only roll back to a list that was actually in flash, never to assumptions.
export function plan(s) {
  if (incomplete(s) ? !s.checkedBurdens : !s.owed && equal(s.burdens, s.fitted)) return;
  return {was: s.damaged || s.flash === null ? undefined : s.flash ?? s.fitted, now: s.burdens};
}
// Discarding must not make the list of a failed save the stored one: keep a
// change that puts back what the meter had. Loaded again, s.flash is that list.
export const before = s => s.owed && !incomplete(s) ? [...s.fitted] : undefined;
export function putBack(s, was) {
  if (!was || !s.doc || equal(s.flash, was)) return;
  Object.assign(s, {owed: true, flash: [...was], fitted: [...was], burdens: [...was]});
  list(s);
  s.touch();
}
const changed = s => s.burdens.map((value, i) => i).filter(i => s.burdens[i] !== s.fitted[i]);

export function burdenChanges(s) {
  const changes = [], add = (what, from, to) => changes.push({page: 'inputs', at: 'burden', title: 'Burden resistors', what, from, to});
  if (s.checkedBurdens && s.damaged) add('List in flash', 'damaged', 'stored again');
  else if (s.owed) add('List in flash', 'from the failed save', 'stored again');
  s.burdens.forEach((value, i) => {
    const assumed = i >= s.known;
    if (value !== s.fitted[i] || (s.checkedBurdens && assumed)) add(`Input ${i}`, ohms(s.fitted[i]) + (assumed ? ', assumed' : ''), ohms(value));
  });
  return changes;
}
export function burdenProblems(s) {
  const found = [], add = (at, text) => found.push({page: 'inputs', at, text});
  if (incomplete(s) && !s.checkedBurdens && (s.owed || changed(s).length)) add('burden', 'Check the burden of every input before saving the list.');
  for (const [i, now] of s.burdens.entries()) {
    const x = s.doc.tree.inputs?.[i];
    // The built-in UI can leave turns there. The meter ignores them, so what is stored may stay.
    const stored = now === s.fitted[i] && equal(x?.turns, s.doc.base.inputs?.[i]?.turns);
    if (!stored && now === 0 && x?.type === 'CT' && x.turns !== undefined) add(i, 'A CT with turns needs a burden resistor. Choose a CT with a voltage output or check the burden.');
    if (now === s.fitted[i]) continue;
    if (!valid(now)) add('burden', `Enter the burden of input ${i} in ohms, 0 or more.${Number.isNaN(now) ? ' Write decimals with a point.' : ''}`);
    else if (now > 0 && x?.type === 'CT' && !(num(x.turns) >= 1)) add(i, 'This input has a burden now. Choose a CT with a current output or enter the turns.');
    else if (now > 0 && x?.type === 'CT' && num(x.cal) !== ctFactor(x.turns, now)) add(i, 'Check the turns. The calibration does not match the new burden.');
  }
  return found;
}
// Allowed, but probably a slip. Models from the list are known to be right.
export function turnsWarning(x, burden) {
  if (x?.type !== 'CT' || x.model !== 'generic' || !(burden > 0) || !(num(x.turns) >= 1)) return '';
  const cal = calibration(x, burden);
  return cal >= usual[0] && cal <= usual[1] ? '' : `That is ${fmt(cal, 'A', cal < 10 ? 1 : 0)} per volt. With ${ohms(burden)} the usual range is ${fmt(Math.ceil(usual[0] * burden))} to ${fmt(Math.floor(usual[1] * burden))} turns. Check for a wrong digit.`;
}
export function burdenWarnings(s) {
  const {tree, base} = s.doc, moved = new Set(changed(s));
  return (tree.inputs ?? []).flatMap((x, i) => {
    if (!x || (equal(x, base.inputs?.[i]) && !moved.has(i))) return [];
    const text = x.type === 'VT' && moved.has(i) && s.burdens[i] > 0 ? 'It is a voltage input, and those have no burden resistor.' : turnsWarning(x, s.burdens[i]);
    return text ? [{name: x.name, text}] : [];
  });
}

export function burdenView(s, back) {
  const {tree} = s.doc;
  const rows = Array.from({length: CHANNELS}, (_, i) => {
    const x = tree.inputs?.[i];
    return field(`Input ${i}${x ? ` · ${x.name}` : ''}`, number(Number.isFinite(s.burdens[i]) ? s.burdens[i] : undefined, value => { setBurden(s, i, value); s.touch(); }), {focus: 'burden' + i,
      error: () => {
        const found = s.problems.find(p => p.page === 'inputs' && (p.at === 'burden' ? p.text.includes(`input ${i} `) : p.at === i && s.burdens[i] !== s.fitted[i]));
        return found?.at === i && s.burdens[i] === 0 && tree.inputs[i].cal === undefined ? 'The CT here needs a resistor. Choose one with a voltage output under this input first.' : found?.text;
      },
      help: () => {
        const now = s.burdens[i], was = s.fitted[i], input = tree.inputs?.[i];
        const before = i >= s.known ? `Assumed ${ohms(was)}. The meter has no value. ` : now === was ? '' : `It was ${ohms(was)}. `;
        if (!valid(now)) return before;
        if (input?.type === 'CT' && now > 0 && num(input.turns) >= 1) return `${before}${turnsWarning(input, now) || `${fmt(num(input.turns))} turns make ${fmt(calibration(input, now), 'A', 1)} per volt.`}`;
        if (input?.type === 'CT' && now === 0) return `${before}${model(s.tables, input)?.type === 'V' ? 'This CT has its own resistor.' : 'No resistor: for a CT with a voltage output.'}`;
        return before;
      }});
  });
  const view = el('div', {class: 'su-panel su-editor'}, back,
    group('Burden resistors',
      el('p', {}, 'They sit inside the meter and turn the current of a CT into a voltage that it can measure. The factory values suit the usual CTs, and most people never change this page.'),
      el('p', {}, 'If a resistor was replaced, enter its new value in ohms. 0 means that the input has none, as for voltage inputs and CTs with a voltage output.'),
      el('p', {class: 'su-says', 'data-level': 'warn'}, 'A wrong value makes the power and energy of that input wrong from then on. It can’t be corrected later. The review shows each reading with the new values before you save.')),
    incomplete(s) && group('Check the whole list',
      s.damaged && note('The list in flash is damaged. Check every input, including any values taken from the configuration.', 'warn'),
      s.known < CHANNELS && note(`No stored value for ${s.known === CHANNELS - 1 ? `input ${s.known}` : `inputs ${s.known} to ${CHANNELS - 1}`}. Saving this list stores a value for every input, even unused ones.`, 'warn'),
      toggle('I checked the burden of every input', s.checkedBurdens, checked => { s.checkedBurdens = checked; list(s); s.touch(); })),
    el('div', {class: 'su-group su-ohms'}, ...rows));
  view.sync = () => rows.forEach(row => row.sync());
  view.sync();
  return view;
}
