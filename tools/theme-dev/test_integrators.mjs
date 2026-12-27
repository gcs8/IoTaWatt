// Integrators without a browser: what the meter's answer means, and what a
// rename, a removal and a new calculation do to the configuration.
import assert from 'node:assert/strict';
import test from 'node:test';
import {join} from 'node:path';

const kit = join(import.meta.dirname, '../../themes/_kit/');
const {judge, troubles, watch, names} = await import(kit + 'integrators.js');
const model = await import(kit + 'setup-integrators-model.js');
const uploads = await import(kit + 'setup-uploads-model.js');
const {problems, support} = await import(kit + 'setup-model.js');
const {parse} = await import(kit + 'config-json.js');

const out = (name, units, script) => ({name, units, script});
const start = (extra = {}) => ({format: 2, timezone: 0, device: {name: 'meter'},
  inputs: [{channel: 0, name: 'Volts', type: 'VT', cal: 10}, {channel: 1, name: 'Main_1', type: 'CT', cal: 100, signed: true}, {channel: 2, name: 'Main_2', type: 'CT', cal: 100}],
  outputs: [out('Imported', 'Wh', '!+Net'), out('Both', 'Wh', '!+Net-!-Net+!Netto*#2'), out('Total', 'Watts', '@1+@2')],
  integrators: [{...out('Net', 'Wh', '@1+@2'), future: 1}, out('Netto', 'Wh', '@1')],
  influxdb: {type: 'influxdb', revision: 7, url: 'http://192.0.2.20:8086', outputs: [out('in', 'Wh', '!+Net'), out('w', 'Watts', '@1')]},
  pvoutput: {type: 'pvoutput', revision: 1, outputs: [out('consumption', 'Watts', '!+Net')]}, ...extra});
function open(config) {
  const text = JSON.stringify(config), doc = parse(text);
  const made = {tree: doc.root, base: JSON.parse(text), text, print: doc.print, entries: [...doc.root.outputs ?? []], slots: [...doc.root.inputs ?? []]};
  uploads.settle(made);
  model.integratorProblems(made);
  return made;
}
const said = doc => model.integratorProblems(doc).map(p => p.text);
const changed = doc => model.integratorChanges(doc).map(c => [c.title, c.what, c.from, c.to].filter(x => x !== undefined).join(' | '));
const told = doc => model.integratorWarnings(doc).map(w => `${w.name}: ${w.text}`).join('\n');

test('each state of the meter in plain words', () => {
  const row = (state, failures = 0) => ({name: 'Net', state, failures, last_error_age_s: null});
  const log = (id, first, last) => Object.fromEntries([['id', id], ['firstkey', first], ['lastkey', last]]);
  const one = (r, logs, names, more) => judge({integrations: r ? [r] : [], datalogs: logs}, names, more)[0];
  assert.deepEqual([one(row('ok')).state, one(row('ok')).level], ['Up to date', 'ok']);
  assert.deepEqual([one(row('recovering')).state, one(row('recovering')).level], ['Catching up', 'info']);
  assert.deepEqual([one(row('quarantined')).state, one(row('quarantined')).level], ['Set aside', 'warn']);
  assert.deepEqual([one(row('backoff', 2)).state, one(row('backoff', 2)).stuck], ['Waiting', false]);
  assert.deepEqual([one(row('backoff', 40)).state, one(row('backoff', 40)).level, one(row('backoff', 40)).stuck], ['Stuck', 'bad', true]);
  assert.equal(one(row('new-word')).level, 'warn', 'an unknown word is not good news');
  const seen = one(row('recovering'), [log('Current', 1, 9000), log('History', 1, 9000), log('Net', 2000, 5400)]);
  assert.deepEqual([seen.since, seen.behind], [2000, 3600]);
  assert.equal(one(null, [], ['Net']).state, 'Not running');
  assert.equal(one(null, [], ['Net'], {loading: true}).level, 'info');
  assert.equal(judge({}, ['Net']), null, 'not reported is not "none"');
  assert.deepEqual(troubles(judge({integrations: [row('ok'), row('recovering'), row('backoff')]})).map(i => i.state), ['Waiting']);
});

test('the meter is asked at most every 30 seconds, and later after a refusal', async () => {
  let asked = 0, fail = false;
  const reader = watch(async () => { asked++; if (fail) throw Object.assign(new Error('busy'), {retryAfter: 2}); return {integrations: []}; });
  assert.equal(reader.list(), undefined);
  await reader.read(); await reader.read();
  assert.equal(asked, 1);
  assert.deepEqual(reader.list(), []);
  reader.changed(); fail = true;
  assert.equal(await reader.read(), false);
  await reader.read();
  assert.equal(asked, 2);
});

test('after a change the old answer counts no more, also one that is on its way', async () => {
  const answers = [];
  const reader = watch(() => new Promise((done, fail) => answers.push({done, fail}))), say = (state, failures = 0) => ({integrations: [{name: 'Net', state, failures}]});
  let read = reader.read();
  answers.shift().done(say('backoff', 40));
  await read;
  assert.equal(reader.list()[0].stuck, true);
  reader.changed();
  assert.equal(reader.list(['Net', 'New']), undefined, 'neither stuck nor "not running" from before');
  // Asked before the change, answered after it.
  read = reader.read();
  reader.changed();
  answers.shift().done(say('backoff', 40));
  assert.equal(await read, false);
  assert.equal(reader.list(), undefined);
  // And its refusal does not hold back the question that counts.
  read = reader.read();
  reader.changed();
  answers.shift().fail(Object.assign(new Error('busy'), {retryAfter: 60}));
  await read;
  read = reader.read();
  answers.shift().done(say('quarantined'));
  assert.equal(await read, true);
  assert.equal(reader.list()[0].state, 'Set aside');
});

test('an integrator list in another form is no error', async () => {
  const {check, parse: tokens} = await import(kit + 'script.js');
  assert.deepEqual(check(tokens('!Net').tokens, {integrators: {Net: '@1'}}).map(p => p.level), ['error']);
  assert.deepEqual(names({integrators: {Net: '@1'}}), []);
  assert.deepEqual(names({integrators: [{name: 'Net'}, null, {}]}), ['Net']);
});

test('a rename takes everyone along, and only them', () => {
  const doc = open(start()), [net] = doc.tree.integrators;
  assert.deepEqual(model.references(doc.tree, 'Net').map(r => [r.page, r.at, r.sub, r.name]), [['outputs', 0, undefined, 'Imported'], ['outputs', 1, undefined, 'Both'], ['uploaders', 'influxdb', 0, 'in'], ['uploaders', 'pvoutput', 0, 'consumption']]);
  model.rename(doc, net, 'Grid');
  assert.deepEqual(doc.tree.outputs.map(o => o.script), ['!+Grid', '!+Grid-!-Grid+!Netto*#2', '@1+@2']);
  uploads.settle(doc);
  assert.deepEqual([doc.tree.influxdb.outputs[0].script, doc.tree.influxdb.revision, doc.tree.pvoutput.revision], ['!+Grid', 8, 2], 'the meter must load the uploads again');
  assert.deepEqual(said(doc), []);
  assert.deepEqual(problems(doc, support()), []);
  assert.deepEqual(changed(doc), ['Integrator · Net | Name | Net | Grid']);
  assert.match(told(doc), /Grid: The log of “Net” is deleted.*all its totals.*last 24 hours/);
  model.undo(doc, net);
  uploads.settle(doc);
  assert.equal(doc.print(), doc.text, 'undo leaves no trace');
});

test('names are checked before anyone follows', () => {
  const doc = open(start()), [net, netto] = doc.tree.integrators;
  for (const [name, why] of [['', /name/], ['1st', /letter/], ['a b', /letters, digits/], ['total', /Another/], ['NETTO', /Another/], ['Main_1', /Another/], ['x'.repeat(17), /16/]]) assert.match(model.nameTrouble(doc, net, name), why, name);
  // Typing a new name for a new one: others keep the last good name until the next.
  const fresh = model.add(doc);
  assert.equal(fresh.name, 'Net_2');
  doc.tree.outputs.push(out('New', 'Wh', '!Net_2'));
  model.rename(doc, fresh, '');
  assert.equal(doc.tree.outputs.at(-1).script, '!Net_2');
  model.rename(doc, fresh, 'Solar');
  assert.equal(doc.tree.outputs.at(-1).script, '!Solar');
  // A name that is free only since this draft still has its log on the meter.
  model.remove(doc, netto);
  assert.match(model.nameTrouble(doc, net, 'Netto'), /still has the log/);
  model.rename(doc, fresh, 'Netto');
  assert.ok(said(doc).some(text => /still has the log/.test(text)));
});

test('what uses a removed one stops the save', () => {
  const doc = open(start()), [net] = doc.tree.integrators;
  model.remove(doc, net);
  const found = model.integratorProblems(doc);
  assert.deepEqual(found.map(p => [p.page, p.at, p.sub]), [['outputs', 0, undefined], ['outputs', 1, undefined], ['uploaders', 'influxdb', 0], ['uploaders', 'pvoutput', 0]]);
  assert.match(found[0].text, /Imported uses the integrator “Net”, which you removed/);
  assert.match(told(doc), /Net: The log of “Net” is deleted/);
  doc.tree.outputs.splice(0, 2);
  doc.tree.influxdb.outputs.shift();
  doc.tree.pvoutput.outputs[0].script = '@1';
  assert.deepEqual(said(doc), []);
  assert.deepEqual(changed(doc), ['Integrator · Net | Removed']);
  // One that was missing before is an old oddity and doesn't block.
  assert.deepEqual(said(open(start({outputs: [out('Odd', 'Wh', '!Gone')]}))), []);
});

test('scripts: none inside another, and a new one keeps the totals', () => {
  const doc = open(start()), [net] = doc.tree.integrators;
  net.script = '!Netto';
  assert.deepEqual(said(doc), ['An integrator can’t use another integrator.']);
  net.script = '';
  assert.equal(said(doc).length, 1);
  net.script = '@1';
  assert.deepEqual(said(doc), []);
  assert.match(told(doc), /Net: Its totals go on/);
  assert.doesNotMatch(told(doc), /deleted/);
  assert.equal(net.future, 1);
  assert.deepEqual([model.oneWay(doc.tree, '@2'), model.oneWay(doc.tree, '@1+@2'), model.oneWay(doc.tree, '#5-@2'), model.oneWay(doc.tree, '')], [true, false, false, false]);
});

test('no trace of one that was added and removed, and other forms are left alone', () => {
  const bare = start({outputs: []});
  delete bare.integrators; delete bare.influxdb; delete bare.pvoutput;
  const doc = open(bare), node = model.add(doc);
  assert.deepEqual(node, {name: 'Net', units: 'Wh', script: ''});
  model.remove(doc, node);
  assert.equal(doc.print(), doc.text);
  const odd = open(start({integrators: {Net: '@1'}, outputs: []}));
  assert.equal(model.editable(odd.tree), false);
  assert.deepEqual([said(odd), changed(odd), told(odd)], [[], [], '']);
});

test('PVOutput: separate directions are safe, but daily totals can mix terms', () => {
  const doc = open(start());
  const warnings = (script, fw = '26_12_00') => {
    doc.tree.pvoutput.outputs[0].script = script;
    return model.integratorWarnings(doc, support({fw})).map(w => w.text).join(' ');
  };
  assert.equal(warnings('!-Net'), '');
  assert.equal(warnings('!-Net|'), '');
  assert.equal(warnings('#0-!-Net'), '');
  assert.match(warnings('!-Net', '02_08_03'), /wrong energy/);
  for (const script of ['!Net|', '(!Net+!Netto)>#0', '@1<@2']) assert.match(warnings(script), /daily energy/);
  doc.tree.pvoutput.outputs[0].name = 'extended_1(v7)';
  assert.equal(warnings('!Net|'), '');
});
