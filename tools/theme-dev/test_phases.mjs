import assert from 'node:assert/strict';
import test from 'node:test';
import {suggestion} from '../../themes/_template/phases.js';
import {readings, wiring} from '../../themes/_kit/power.js';

test('legacy grid roles need matching series names before the CT sum is classified', () => {
  const config = wiring({device: {service: 'split'}, inputs: [null,
    {name: 'Main A', role: 'grid'}, {name: 'Main B', role: 'grid'}, {name: 'Branch'}]});
  const data = {legacy: true, in: [[1, 3250], [2, 3011], [3, 3382]],
    meta: {in: [1, 2, 3].map(ch => ({ch, n: `Input ${ch}`})), out: []}};
  const pending = readings(data, config);
  assert.equal(pending.total, 9643);
  assert.equal(pending.scope, 'CT sum · roles unknown');
  for (const row of data.meta.in) row.n = config.inputs[row.ch].name;
  const resolved = readings(data, config);
  assert.equal(resolved.scope, 'Grid mains');
  assert.equal(resolved.total, 6261);
});

test('one unmatched role is enough to give up on a service total (#135)', () => {
  const config = wiring({device: {service: 'split'}, inputs: [{name: 'Volts', type: 'VT', role: 'grid'},
    {name: 'Main A', role: 'grid'}, {name: 'Main B', role: 'grid'}, {name: 'Branch', role: 'circuit'}]});
  const read = names => readings({legacy: true, in: [[0, 120], [1, 3250], [2, 3011], [3, 3382]],
    meta: {in: names.map((n, ch) => ({ch, n, t: ch ? 'P' : 'V'})), out: []}}, config);
  for (const names of [['Volts', 'Main A', 'Input 2', 'Branch'], ['Volts', 'Input 1', 'Input 2', 'Branch']]) {
    assert.equal(read(names).scope, 'CT sum · roles unknown');
    assert.equal(read(names).total, 9643);
  }
  assert.equal(read(['Volts', 'Main A', 'Main B', 'Branch']).total, 6261);
  // A role on a VT adds nothing to a total and must not hide one.
  assert.equal(read(['Input 0', 'Main A', 'Main B', 'Branch']).scope, 'Grid mains');
});

// Watts, PF as older firmware reports them: 0 and 0 for anything under 2 W.
function legacy(service, rows, wire = {}) {
  const names = ['Volts', ...rows.map((_, i) => 'CT ' + (i + 1))];
  const config = wiring({device: {service}, inputs: [{name: 'Volts', type: 'VT', phase_tag: 'A', ...wire},
    ...rows.map(({tag, vmult}, i) => ({name: names[i + 1], role: 'circuit', phase_tag: tag, vmult}))]});
  return readings({legacy: true, meta: {in: names.map((n, ch) => ({ch, n, t: ch ? 'P' : 'V'})), out: []},
    in: [[0, 120, 60], ...rows.map(({w, pf, fault}, i) => [i + 1, w, undefined, fault, pf])]}, config);
}
const near = (actual, wanted) => assert.ok(Math.abs(actual - wanted) < 1e-6, `${actual}, not ${wanted}`);

test('an idle channel counts as zero in a sum, a faulted or missing one withholds it', () => {
  const idle = legacy('split', [{tag: 'A', w: '1200', pf: 1}, {tag: 'B', w: ' 0', pf: 0}]);
  assert.deepEqual([idle.va, idle.amps, idle.approx], [1200, 10, true]);
  assert.deepEqual(idle.balance.rows.map(row => [row.amps, row.ampsApprox]), [[10, false], [0, true]]);
  assert.equal(idle.balance.neutral, 10);
  assert.equal(idle.inputs[2].pf, null);
  assert.equal(legacy('split', [{tag: 'A', w: '1200', pf: 1}, {tag: 'B', w: '600', pf: 1}]).approx, false);
  for (const bad of [{w: ' 0', pf: 0, fault: 2}, {w: null, pf: 0}, {w: ' 0'}, {w: '600', pf: 0}]) {
    const {amps, va} = legacy('split', [{tag: 'A', w: '1200', pf: 1}, {tag: 'B', ...bad}]);
    assert.deepEqual([amps, va], [null, null]);
  }
});

test('a phase with one unread CT shows no partial sum', () => {
  const {rows, missing} = legacy('split', [{tag: 'A', w: '1200', pf: 1}, {tag: 'A', w: '900', pf: 1, fault: 3}, {tag: 'B', w: '600', pf: 1}]).balance;
  assert.deepEqual(rows.map(row => [row.watts, row.amps]), [[null, null], [600, 5]]);
  assert.equal(missing, 1);
});

test('line-to-line currents add as vectors on three phases', () => {
  const delta = ['AB', 'BC', 'CA'].map(tag => ({tag, w: '2400', pf: 0.8, vmult: 1.732}));
  const each = 2400 / 0.8 / (120 * 1.732);
  for (const row of legacy('three', delta).balance.rows) {
    near(row.amps, each * Math.sqrt(3)); // not twice the current of one load
    assert.ok(row.ampsApprox);
  }
  // A resistive load on A leads or trails the pairs by 30 degrees.
  const {rows} = legacy('three', [{tag: 'A', w: '1200', pf: 1}, {tag: 'AB', w: '2078.4', pf: 1, vmult: 1.732}]).balance;
  near(rows[0].amps, Math.hypot(10 + 10 * Math.cos(Math.PI / 6), 10 * Math.sin(Math.PI / 6)));
  near(rows[1].amps, 10);
  // On split phase both legs share one axis.
  assert.deepEqual(legacy('split', [{tag: 'A', w: '1200', pf: 1}, {tag: 'AB', w: '2400', pf: 1, vmult: 2}]).balance.rows.map(row => row.amps), [20, 10]);
});

test('without the config, a VT across two lines leaves the scale unknown', () => {
  const amps = vt => readings({meta: {svc: 'three', in: [{ch: 0, n: 'V', t: 'V', ph: vt}, {ch: 1, n: 'L', t: 'P', ph: 'AB', vc: 0}], out: []},
    in: [[0, 120, 60], [1, 2078.46, 2078.46]]}).inputs[1].amps;
  assert.ok(Math.abs(amps('A') - 10) < 0.001);
  assert.equal(amps('AB'), null);
  assert.equal(amps('unknown'), null);
});

const vt = {type: 'VT', phase_tag: 'A'};
const pair = {phase: 0.1, double: true};
assert.equal(suggestion('split', pair, vt), null);
assert.equal(suggestion('split', {...pair, phase_tag: 'AB'}, vt), null);
assert.deepEqual(suggestion('split', {...pair, phase_tag: 'A'}, vt),
  {vphase: 0, vmult: 1, double: false});
for (const [phase_tag, vphase, vmult] of [['B', 120, 1], ['C', 240, 1], ['AB', -30, 1.732]]) {
  assert.equal(suggestion('three', {vphase, vmult}, vt), null);
  assert.equal(suggestion('three', {phase_tag, vphase, vmult}, vt), null);
  assert.deepEqual(suggestion('three', {phase_tag}, vt), {vphase, vmult, double: false});
}

test('a reversed split main already measures B; correcting scale keeps its polarity', () => {
  const main = {phase_tag: 'B', phase: 0.1, reverse: true, vphase: 0};
  assert.equal(suggestion('split', main, vt), null);
  const doubled = {...main, double: true};
  Object.assign(doubled, suggestion('split', doubled, vt));
  assert.deepEqual(doubled, {...main, vmult: 1, double: false});
  assert.equal(suggestion('split', doubled, vt), null);
  // A flipped clamp can also use reverse for orientation, not leg selection.
  assert.equal(suggestion('split', {...main, phase_tag: 'A'}, vt), null);
});

test('the starter never suggests a half turn, even when correcting the scale', () => {
  for (const [phase_tag, vphase] of [['A', 180], ['A', -180], ['A', 175], ['B', 0], ['B', 360]]) {
    const ct = {phase_tag, vphase};
    assert.equal(suggestion('split', ct, vt), null);
    assert.deepEqual(suggestion('split', {...ct, double: true}, vt), {vphase, vmult: 1, double: false});
  }
  assert.equal(suggestion('three', {phase_tag: 'B', reverse: true}, vt), null);
  assert.equal(suggestion('three', {phase_tag: 'C', reverse: true}, vt), null);
  assert.equal(suggestion('split', {phase_tag: 'B', vmult: -1}, vt), null);
});

test('equivalent rotations and voltage scales need no Apply', () => {
  assert.equal(suggestion('three', {phase_tag: 'B', vphase: -240}, vt), null);
  assert.equal(suggestion('three', {phase_tag: 'CA', vphase: 210, vmult: 1.73}, vt), null);
  assert.equal(suggestion('split', {phase_tag: 'AB', vmult: 2}, vt), null);
});

test('correct only the non-equivalent setting', () => {
  const ct = {phase_tag: 'CA', vphase: 210};
  Object.assign(ct, suggestion('three', ct, vt));
  assert.equal(ct.vphase, 210);
  assert.equal(ct.vmult, 1.732);
  const rounded = {phase_tag: 'AB', vmult: 1.73};
  Object.assign(rounded, suggestion('three', rounded, vt));
  assert.equal(rounded.vphase, -30);
  assert.equal(rounded.vmult, 1.73);
});
