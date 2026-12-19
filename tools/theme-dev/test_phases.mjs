import assert from 'node:assert/strict';
import {suggestion} from '../../themes/_template/phases.js';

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
