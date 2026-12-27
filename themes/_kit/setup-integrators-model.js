// Rules for the integrators of a configuration. No page code. Checked against
// configIntegrators() in setConfig.cpp and integrator.cpp:
// - The meter knows an integrator by its name alone, letter for letter. A new
//   name is a new integrator: the old log is deleted with all its totals, and
//   about the last 24 hours are read again.
// - With the same name the log goes on, also after its calculation changed.
// - A script that names an integrator which isn't there counts it as 0.
import {equal} from './config-json.js';
import {parse, check as checkScript, describe} from './script.js';
import {kinds} from './uploads.js';
import {nameProblem, restore} from './setup-model.js';

export const LIMIT = 32; // a script holds the place in the list in 5 bits
const plain = x => x !== null && typeof x === 'object' && !Array.isArray(x);
// Can this page edit them without guessing?
export const editable = tree => tree.integrators === undefined || (Array.isArray(tree.integrators) && tree.integrators.every(plain));
const listOf = tree => editable(tree) ? tree.integrators ?? [] : [];

// The stored entries, taken before the first edit, and for new ones the name
// under which others refer to them.
const memories = new WeakMap(), linked = new WeakMap();
export function memory(doc) {
  if (!memories.has(doc)) memories.set(doc, [...listOf(doc.tree)]);
  return memories.get(doc);
}
export const stored = (doc, node) => listOf(doc.base)[memory(doc).indexOf(node)];

// ---- Who refers to one ----

const mention = /!([+-]?)([^=+\-*/<>|()]+)/g;
const names = script => typeof script === 'string' ? [...script.matchAll(mention)].map(m => m[2]) : [];
// Everything with a script, except the integrators: they can't use each other.
function scripts(tree) {
  const found = (tree.outputs ?? []).map((node, at) => ({node, page: 'outputs', at, what: 'Output', name: node.name}));
  for (const [kind, {name}] of Object.entries(kinds)) {
    const list = tree[kind]?.outputs;
    if (Array.isArray(list)) list.forEach((node, sub) => { if (plain(node)) found.push({node, page: 'uploaders', at: kind, sub, what: name, name: node.name}); });
  }
  return found;
}
export const references = (tree, name) => scripts(tree).filter(x => names(x.node.script).includes(name));

// PVOutput subtracts the running total at midnight. abs of one direction is safe.
export function energyWarning(kind, node, can) {
  if (kind !== 'pvoutput' || !['generation', 'consumption'].includes(node.name) || typeof node.script !== 'string') return '';
  const script = node.script;
  if (can?.legacyEnergy && /![+-]/.test(script)) return 'This firmware sends PVOutput a wrong energy total for the positive or negative part of an integrator.';
  if (!/[|<>]/.test(script) || /^![+-]\w+\|$/.test(script.replace(/[()]/g, ''))) return '';
  return 'PVOutput applies abs, min and max to running totals. For net or combined values, daily energy can be wrong.';
}

// ---- Changes ----

export function add(doc) {
  const {tree} = doc, probe = {name: 'Net'};
  memory(doc);
  for (let i = 2; nameProblem(tree, probe, true) || mingled(doc, probe); i++) probe.name = `Net_${i}`;
  const node = {name: probe.name, units: 'Wh', script: ''};
  (tree.integrators ??= []).push(node);
  return node;
}
export function remove(doc, node) {
  const {tree} = doc;
  tree.integrators.splice(tree.integrators.indexOf(node), 1);
  if (!tree.integrators.length && doc.base.integrators === undefined) delete tree.integrators;
}
// Two in one save: the meter would go on with the old log and add the totals of
// something else to it.
const mingled = (doc, node) => listOf(doc.base).some(old => old.name === node.name && old !== stored(doc, node)) &&
  `The meter still has the log of the old “${node.name}” and would add to it. Save first, then use this name again.`;
// What is wrong with a name for this entry, before it gets it.
export function nameTrouble(doc, node, name = node.name) {
  const rest = {...doc.tree, integrators: listOf(doc.tree).filter(x => x !== node)};
  return nameProblem(rest, {name}, true) || (stored(doc, node)?.name === name ? undefined : mingled(doc, {name}) || undefined);
}
// Everyone who refers to it follows. While a name is not usable they keep the last good one.
export function rename(doc, node, name) {
  const from = linked.get(node) ?? node.name, good = !nameTrouble(doc, node, name);
  if (good && from !== name) {
    for (const {node: user} of references(doc.tree, from)) user.script = user.script.replace(mention, (all, method, who) => who === from ? `!${method}${name}` : all);
  }
  linked.set(node, good ? name : from);
  node.name = name;
}
export function undo(doc, node) {
  const old = stored(doc, node);
  rename(doc, node, old.name);
  restore(node, old);
}

// ---- What stops a save ----

export function integratorProblems(doc) {
  const {tree, base} = doc, found = [];
  memory(doc);
  if (!editable(tree)) return found;
  listOf(tree).forEach((node, at) => {
    const old = stored(doc, node), say = text => text && found.push({page: 'integrators', at, text});
    if (node.name !== old?.name) say(nameTrouble(doc, node));
    if (old && equal(old.script, node.script)) return;
    const {tokens, reason} = parse(node.script);
    say(tokens ? checkScript(tokens, {inputs: tree.inputs, integrators: false, unit: 'Watts'}).find(p => p.level === 'error')?.text : reason);
  });
  if (listOf(tree).length > LIMIT && listOf(tree).length > listOf(base).length) found.push({page: 'integrators', at: listOf(tree).length - 1, text: `The meter can use at most ${LIMIT} integrators.`});
  // Without this the value would silently be wrong from now on.
  for (const {name} of listOf(base)) {
    if (listOf(tree).some(x => x.name === name)) continue;
    for (const {page, at, sub, what, name: user} of references(tree, name)) {
      found.push({page, at, ...(sub !== undefined && {sub, field: 'script'}), text: `${what} ${user} uses the integrator “${name}”, which you removed.`});
    }
  }
  return found;
}

// ---- What a save would change, and what that means ----

const show = (script, tree) => { const {tokens} = parse(script); return tokens ? describe(tokens, tree.inputs) || 'empty' : String(script); };
export function integratorChanges(doc) {
  const {tree, base} = doc, list = [];
  if (!editable(tree)) return list;
  const now = listOf(tree), had = memory(doc);
  now.forEach((node, at) => {
    const old = stored(doc, node), line = (what, from, to) => list.push({page: 'integrators', at, title: `Integrator · ${old?.name ?? node.name}`, what, ...(from !== undefined && {from}), to});
    if (!old) return line('Added', undefined, show(node.script, tree));
    if (old.name !== node.name) line('Name', String(old.name), String(node.name));
    // The name of an input can change without a change here.
    if (!equal(old.script, node.script)) line('Calculation', show(old.script, base), show(node.script, tree));
  });
  had.forEach((node, i) => { if (!now.includes(node)) list.push({page: 'integrators', title: `Integrator · ${base.integrators[i].name}`, what: 'Removed'}); });
  return list;
}

export const loss = name => `The log of “${name}” is deleted from the card with all its totals. This can’t be undone.`;
export const again = 'The meter reads only about the last 24 hours again, which takes about 10 minutes. Outputs that use it have no older values any more.';
export function integratorWarnings(doc, can) {
  const {tree, base} = doc, found = [];
  if (!editable(tree)) return found;
  const now = listOf(tree);
  now.forEach(node => {
    const old = stored(doc, node), say = text => found.push({name: node.name, text});
    if (!old) say('It starts with about the last 24 hours, which takes about 10 minutes. Until then, outputs that use it have no value.');
    else if (old.name !== node.name) say(`${loss(old.name)} ${again}`);
    else if (!equal(old.script, node.script)) say('Its totals go on. What was counted so far stays, and the new calculation counts from the save on.');
  });
  memory(doc).forEach((node, i) => { if (!now.includes(node)) found.push({name: base.integrators[i].name, text: loss(base.integrators[i].name)}); });
  const sent = tree.pvoutput?.outputs;
  if (Array.isArray(sent) && !equal(sent, base.pvoutput?.outputs)) {
    for (const text of new Set(sent.map(o => energyWarning('pvoutput', o, can)))) {
      if (text) found.push({name: 'PVOutput', text});
    }
  }
  return found;
}

// A clamp that never reads negative has only one direction to add up.
export function oneWay(tree, script) {
  const {tokens} = parse(script), used = (tokens ?? []).filter(t => t.type === 'input').map(t => tree.inputs?.[t.n]).filter(x => x?.type === 'CT');
  return used.length > 0 && !used.some(x => x.signed) && !tokens.some(t => t.type === 'op' && t.raw === '-');
}
