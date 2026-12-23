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
