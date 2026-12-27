// What a draft does to the readings: every input and output whose value would
// be another one, by today's readings.
import {preview, vtOf, before, calibration} from './setup-model.js';
import {voltageScale} from './phases.js';
import {parse, evaluate, channels} from './script.js';
import {fmt} from './format.js';
import {show} from './setup-outputs.js';
import {el} from './setup-ui.js';

// tree is the draft, or a copy of it with something to try out.
export function effects(s, tree = s.doc.tree) {
  const {base} = s.doc, rows = [];
  if (!s.inputs) return rows;
  const factor = channel => {
    const a = base.inputs?.[channel], b = tree.inputs?.[channel];
    return a?.type === 'VT' && b?.type === 'VT' ? calibration(b) / calibration(a) : NaN;
  };
  // Reverse on a voltage input turns the sign of every CT that uses it. The
  // meter shows a sign only for signed CTs, volts and VA have none.
  const turned = channel => (base.inputs?.[channel]?.reverse === true) !== (tree.inputs?.[channel]?.reverse === true);
  const next = s.inputs.map(row => {
    const old = base.inputs?.[row.ch], now = tree.inputs?.[row.ch], lost = {...row, value: null, va: null};
    if (!old || !now || row.value === null) return lost;
    if (row.vt) return now.type === 'VT' ? {...row, value: row.value * factor(row.ch)} : lost;
    const vt = Number(old.vchan ?? 0), volts = factor(vt), sign = old.signed && now.signed && turned(vt) ? -1 : 1;
    const at = value => preview(tree, old, now, s.burdens[row.ch], value), power = at(row.value);
    if (power.sign) return lost; // the meter hid the polarity, also needed by outputs
    const size = Math.abs(at(1).value) * volts;
    return Number.isFinite(size) ? {...row, value: power.value * volts * sign, va: row.va === null ? null : row.va * size} : lost;
  });
  const add = (name, unit, from, to, text) => { if (from !== null && to !== null && Number.isFinite(to) && text(from) !== text(to)) rows.push({name, from: text(from), to: text(to)}); };
  s.inputs.forEach((row, i) => add(tree.inputs?.[row.ch]?.name ?? row.name, '', row.value, next[i].value, value => fmt(value, row.vt ? 'V' : 'W', row.vt ? 1 : 0)));
  const wired = config => n => { const x = config.inputs?.[n]; return {vt: Number(x?.vchan ?? 0), scale: x ? voltageScale(x) : 1}; };
  const was = channels(s.inputs, wired(base)), will = channels(next, wired(tree));
  for (const o of tree.outputs ?? []) {
    const old = before(s.doc, o), {tokens} = parse(o.script);
    if (!old || old.script !== o.script || old.units !== o.units || !tokens) continue;
    add(o.name, o.units, evaluate(tokens, o.units, was), evaluate(tokens, o.units, will), value => show(value, o.units));
  }
  return rows;
}
export function effectTable(rows, most = 8) {
  const more = rows.length - most;
  return el('div', {}, el('table', {class: 'su-effect'}, el('thead', {}, el('tr', {}, ...['', 'Now', 'After saving'].map(t => el('th', {scope: 'col'}, t)))),
    el('tbody', {}, ...rows.slice(0, more === 1 ? undefined : most).map(r => el('tr', {}, el('th', {scope: 'row'}, r.name), el('td', {}, r.from), el('td', {}, r.to))))),
  more > 1 && el('p', {class: 'su-help'}, `And ${more} more.`));
}
