// Rules for the upload sections of a configuration, for Prometheus, syslog and
// the HTTPS proxy. No page code. Checked against Firmware/IotaWatt/uploaders.
// Keys nobody edits stay, among them `heap`, which no page shows.
import {equal} from './config-json.js';
import {parse, check as checkScript, describe} from './script.js';
import {kinds, flag, metricsMode} from './uploads.js';
import {set} from './setup-model.js';

export const units = ['Watts', 'Volts', 'Amps', 'Hz', 'PF', 'VA', 'Wh', 'kWh', 'VAR', 'VARh'];
export const statuses = ['generation', 'consumption', 'voltage', 'extended_1(v7)', 'extended_2(v8)', 'extended_3(v9)', 'extended_4(v10)', 'extended_5(v11)', 'extended_6(v12)'];
const keys = Object.keys(kinds), influx = kind => kind.startsWith('influxdb');
const plain = x => x !== null && typeof x === 'object' && !Array.isArray(x);
const blank = x => x === undefined || x === null || x === '';
export const secrets = {influxdb: 'pwd', influxdb2: 'authtoken', emoncms: 'apikey', pvoutput: 'apikey'};
// As pairs: the checks take a name with a value after it for a leaked credential.
const labels = Object.fromEntries([
  ['url', 'Server address'], ['database', 'Database'], ['bucket', 'Bucket'], ['orgid', 'Organization ID'], ['retp', 'Retention policy'], ['user', 'User name'], ['pwd', 'Password'], ['authtoken', 'Token'], ['apikey', 'API key'],
  ['node', 'Node'], ['userid', 'User ID'], ['systemid', 'System ID'], ['postInterval', 'Interval'], ['bulksend', 'Intervals per request'], ['begdate', 'Start date'], ['reload', 'Reload history'], ['measurement', 'Measurement'], ['fieldkey', 'Field key'], ['stop', 'Uploads'],
]);

// Can this page edit it without guessing?
export const editable = node => plain(node) && ['outputs', 'tagset'].every(name => node[name] === undefined || (Array.isArray(node[name]) && node[name].every(plain)));

// ---- Addresses. One may carry a login: never show that part. ----

const address = /^([a-z]+:\/\/)?(?:([^/?]*)@)?(.*)$/i;
export const shown = url => { const [, scheme = '', , rest] = address.exec(String(url ?? '')) ?? [, '', , '']; return scheme + rest; };
export const inside = url => address.exec(String(url ?? ''))?.[2];
const host = url => /^[^/?:]*/.exec(address.exec(String(url ?? ''))?.[3] ?? '')[0].toLowerCase();
export const secure = url => /^https\b/i.test(address.exec(String(url ?? ''))?.[1] ?? '');
export const ported = url => /:\d+$/.test(/^[^/?]*/.exec(address.exec(String(url ?? ''))?.[3] ?? '')[0]);
function addressProblem(url, {proxy, plainOnly} = {}) {
  if (blank(url)) return 'Enter the address of the server.';
  const part = /^(?:([a-z]+):\/\/)?(?:[^/?\s]*@)?[a-z0-9](?:[a-z0-9._-]*[a-z0-9])?(?::(\d+))?(?:\/[^\s?#]*)?$/i.exec(url);
  if (!part || (part[1] && !/^https?$/i.test(part[1])) || part[2] < 1 || part[2] > 65535) return 'Write a name or IP address, with the port if it needs one, like in the empty field. No spaces and no "?".';
  if (plainOnly) return secure(url) ? 'The meter reaches the proxy itself without encryption, so this address can’t be HTTPS.' : undefined;
  if (secure(url) && !proxy) return 'An HTTPS address needs the HTTPS proxy. Set the proxy up in the list on this page too, or use HTTP.';
}

// The login to keep with an address, and the server it is for. It comes from the
// stored address or from one that was typed with a login, never from half-typed
// text. place is a kind or 'proxy'.
const spot = (doc, place) => place === 'proxy' ? [doc.tree.device ??= {}, 'httpsproxy', doc.base.device?.httpsproxy] : [doc.tree[place], 'url', doc.base[place]?.url];
export function loginOf(doc, place) {
  const {logins} = memory(doc), [node, name, old] = spot(doc, place);
  if (!(place in logins)) logins[place] = inside(old) === undefined ? null : {login: inside(old), host: host(old)};
  // One that was typed whole.
  if (inside(node[name]) !== undefined) logins[place] = {login: inside(node[name]), host: host(node[name])};
  return logins[place];
}
export function typeAddress(doc, place, typed) {
  if (!(place in memory(doc).logins)) loginOf(doc, place);
  const kept = memory(doc).logins[place], [node, name, old] = spot(doc, place);
  const [, scheme = '', own, rest] = address.exec(typed) ?? [];
  const next = kept && own === undefined && host(typed) === kept.host ? `${scheme}${kept.login}@${rest}` : typed;
  if (next === old) node[name] = old;
  else if (place === 'proxy') set(node, name, next);
  else node[name] = next;
}
// Final: only typing a login again brings one back.
export function dropLogin(doc, place) {
  const [node, name] = spot(doc, place);
  memory(doc).logins[place] = null;
  node[name] = shown(node[name]);
}

// ---- Start date. PVOutput counts in local time, the others in UTC. ----

const shift = (tree, kind) => kind === 'pvoutput' ? 0 : 3600 * (Number(tree.timezone) || 0);
export function dayOf(tree, kind) {
  const t = Number(tree[kind]?.begdate);
  return t > 0 ? new Date(1000 * (t + shift(tree, kind))).toISOString().slice(0, 10) : '';
}
export function setDay(doc, kind, day) {
  const node = doc.tree[kind], old = doc.base[kind];
  // The day that is stored already keeps its exact second.
  if (plain(old) && dayOf(doc.base, kind) === day) { if ('begdate' in old) node.begdate = old.begdate; else delete node.begdate; }
  else if (!day) delete node.begdate;
  else node.begdate = Date.parse(day + 'T00:00:00Z') / 1000 - shift(doc.tree, kind);
}

// Text from a field. Back at the stored value nothing has changed, not even its
// type: a system ID can be a number in the file, and an empty name can be there.
export function put({tree, base}, kind, name, value) {
  const old = base[kind]?.[name];
  if (old !== undefined && String(old ?? '') === value) tree[kind][name] = old;
  else set(tree[kind], name, value);
}

// ---- The stored version of each part ----

const memories = new WeakMap();
// Taken before the first edit: identity tells a renamed value from a new one.
export function memory(doc) {
  if (!memories.has(doc)) memories.set(doc, {wake: new Set(), logins: {}, nodes: Object.fromEntries(keys.map(kind => [kind, doc.tree[kind]])),
    outputs: Object.fromEntries(keys.map(kind => [kind, Array.isArray(doc.tree[kind]?.outputs) ? [...doc.tree[kind].outputs] : []]))});
  return memories.get(doc);
}
export const stored = (doc, kind, output) => doc.base[kind]?.outputs?.[memory(doc).outputs[kind].indexOf(output)];

export function add(doc, kind) {
  memory(doc).logins[kind] = null;
  const {tree} = doc, channels = Number(tree.device?.channels) || tree.inputs?.length || 0;
  const inputs = Array.from({length: channels}, (_, i) => ({name: i + 1, units: 'Watts', script: '@' + i}));
  const every = {type: kind, revision: 0, postInterval: 10, bulksend: 1};
  tree[kind] = {
    influxdb: () => ({...every, url: '', database: 'iotawatt', tagset: [], outputs: []}),
    influxdb2: () => ({...every, bulksend: 6, url: '', bucket: 'iotawatt', orgid: '', authtoken: '', tagset: [], outputs: []}),
    emoncms: () => ({type: kind, revision: 0, node: tree.device?.name ?? '', postInterval: 10, bulksend: 1, url: 'http://emoncms.org', apikey: '', userid: '', outputs: inputs}),
    pvoutput: () => ({type: kind, revision: 0, interval: 300, apikey: '', systemid: '', outputs: []}),
  }[kind]();
}
// The object the file came with, so that nothing is left of a removal.
export function bringBack(doc, kind, restore) {
  const node = memory(doc).nodes[kind];
  node.outputs = doc.base[kind].outputs === undefined ? undefined : memory(doc).outputs[kind].slice();
  if (!node.outputs) delete node.outputs;
  node.outputs?.forEach((o, i) => restore(o, doc.base[kind].outputs[i]));
  restore(node, doc.base[kind]);
  memory(doc).wake.delete(kind);
  delete memory(doc).logins[kind];
  doc.tree[kind] = node;
}

// Start one that the meter has stopped by itself, with the same settings.
export const wake = (doc, kind) => { memory(doc).wake.add(kind); };

// The meter ignores a section whose revision it already has. Raise it once per
// save, and only if the section changed or something it uses did.
const bare = ({revision, ...rest}) => rest;
const says = (node, word) => JSON.stringify([node.measurement, node.fieldkey, node.tagset]).includes(word);
// A new device name moves the data, if a name at the server contains it.
const renamed = ({tree, base}, kind) => influx(kind) && says(tree[kind], '$device') && tree.device?.name !== base.device?.name;
export function settle(doc) {
  const {tree, base} = doc;
  memory(doc);
  for (const kind of keys) {
    const now = tree[kind], old = base[kind];
    if (!plain(now) || !plain(old)) continue;
    const moved = memory(doc).wake.has(kind) || !equal(bare(now), bare(old)) || renamed(doc, kind) ||
      (kind !== 'pvoutput' && secure(now.url) && !equal(tree.device?.httpsproxy, base.device?.httpsproxy));
    const n = Number(old.revision);
    if (moved) now.revision = Number.isInteger(n) && n >= 0 && n < 2 ** 31 - 1 ? n + 1 : 1;
    else if (old.revision === undefined) delete now.revision;
    else now.revision = old.revision;
  }
}
// Just before a save. The meter refuses Emoncms numbers out of order.
export function tidy(doc) {
  for (const kind of keys) {
    const now = doc.tree[kind], old = doc.base[kind];
    if (!editable(now)) continue;
    if (now.outputs && !equal(now.outputs, old?.outputs)) {
      now.outputs.sort((a, b) => kind === 'emoncms' ? Number(a.name) - Number(b.name) : String(a.name).localeCompare(String(b.name)));
    }
  }
}

// ---- What stops a save ----

const whole = (x, low, high) => typeof x !== 'object' && !blank(x) && Number.isInteger(Number(x)) && Number(x) >= low && Number(x) <= high;
const hex = (x, n) => new RegExp(`^[0-9a-f]{${n}}$`, 'i').test(x ?? '');
const word = /^[^\s'"\\]+$/;
const unitOf = o => blank(o.units) ? 'Watts' : String(o.units);
// PVOutput takes these in fixed units, whatever the file says.
export const fixedUnit = (kind, o) => kind !== 'pvoutput' ? undefined : {generation: 'Watts', consumption: 'Watts', voltage: 'Volts'}[o.name];

const rules = {
  influxdb: [
    ['database', x => blank(x) ? 'Enter the database.' : String(x).length > 128 ? 'The database name is too long.' : undefined],
    ['retp', x => String(x ?? '').length > 128 ? 'The retention policy name is too long.' : undefined],
    ['user', (x, node) => blank(x) && !blank(node.pwd) ? 'Enter the user name too. The meter sends a password only together with one.' : /:/.test(x ?? '') ? 'A user name can’t contain ":".' : undefined],
    ['pwd', (x, node) => blank(x) && !blank(node.user) ? 'Enter the password too. The meter sends a user name only together with one.' : String(x ?? '').length > 128 ? 'The password is too long.' : undefined],
  ],
  influxdb2: [
    ['bucket', x => blank(x) ? 'Enter the bucket.' : String(x).length > 128 || /^_/.test(x) ? 'A bucket name has up to 128 characters and does not start with "_".' : undefined],
    ['orgid', x => hex(x, 16) ? undefined : 'The organization ID has 16 digits (0–9, a–f). It is not the name of the organization.'],
    ['authtoken', x => /^[!-~]{88}$/.test(x ?? '') ? undefined : 'The meter takes only tokens with exactly 88 characters.'],
  ],
  emoncms: [
    ['node', x => blank(x) ? 'Enter a node name.' : /^[\w.:-]+$/.test(x) ? undefined : 'Use only letters, digits and "_ - . :" for the node.'],
    ['apikey', x => hex(x, 32) ? undefined : 'The API key has 32 digits (0–9, a–f). Use the read & write key.'],
    ['userid', x => /^\d*$/.test(x ?? '') ? undefined : 'The user ID is a number.'],
  ],
  pvoutput: [
    ['apikey', x => hex(x, 40) ? undefined : 'The API key has 40 digits (0–9, a–f).'],
    ['systemid', x => /^[1-9]\d*$/.test(x ?? '') ? undefined : 'The system ID is a number.'],
  ],
};

function outputProblems(doc, kind, say) {
  const node = doc.tree[kind], {inputs, integrators} = doc.tree, seen = new Map();
  node.outputs.forEach((o, i) => {
    const old = stored(doc, kind, o), name = String(o.name ?? '').trim();
    if (!old || !equal(old.name, o.name)) {
      if (!name) say('name', kind === 'emoncms' ? 'Enter the number of the Emoncms input.' : 'Give it a name.', i);
      else if (kind === 'emoncms' && !whole(name, 1, 99)) say('name', 'The Emoncms input is a whole number from 1 to 99.', i);
      else if (influx(kind) && !/^[\w$%&'()*+,./-]+$/.test(name)) say('name', 'Use letters, digits and "_ - . / + $", without spaces.', i);
      else if (kind === 'pvoutput' && !statuses.includes(name)) say('name', 'Choose one of the values PVOutput knows.', i);
    }
    // InfluxDB may have one name twice, with $units to tell them apart.
    const same = kind === 'emoncms' ? Number(name) : name;
    if (!influx(kind) && name && seen.has(same)) say('name', `${kind === 'emoncms' ? `Number ${name}` : `"${name}"`} is used twice.`, i);
    seen.set(same, i);
    if (old && equal(old.script, o.script)) return;
    const {tokens, reason} = parse(o.script);
    const wrong = !tokens ? reason : tokens.length ? checkScript(tokens, {inputs, integrators, unit: fixedUnit(kind, o) ?? unitOf(o)}).find(p => p.level === 'error')?.text : 'Its calculation is empty.';
    if (wrong) say('script', wrong, i);
  });
}
// The meter refuses the section if a series name gets too long or empty.
// In one pass and with the meter's own spelling of the unit, as varStr() does.
const spelled = ['Watts', 'Volts', 'Amps', 'VA', 'VAh', 'Hz', 'Wh', 'kWh', 'PF', 'VAR', 'VARh'];
const fill = (text, o, tree) => String(text).replace(/\$(device|name|units)/g, (_, word) =>
  word === 'device' ? tree.device?.name ?? '' : word === 'name' ? o.name ?? '' : spelled.find(u => u.toLowerCase() === unitOf(o).toLowerCase()) ?? 'Watts');
function series(node, o, tree) {
  const parts = [fill(blank(node.measurement) ? '$name' : node.measurement, o, tree), fill(blank(node.fieldkey) ? 'value' : node.fieldkey, o, tree), ...(node.tagset ?? []).map(t => fill(t.value ?? '', o, tree))];
  return {parts, length: parts.join('').length + (node.tagset ?? []).reduce((n, t) => n + String(t.key ?? '').length + 2, 0)};
}
// InfluxDB keeps one value for each time, measurement, tag set and field. Two
// values with the same ones overwrite each other there, without a message.
// Returns [{i, one, other, old}]; old: the stored configuration has this pair too.
function clashes(doc, kind) {
  const at = (node, o, tree) => JSON.stringify(series(node, o, tree).parts), first = new Map(), found = [];
  (doc.tree[kind].outputs ?? []).forEach((one, i) => {
    if (blank(one.name)) return;
    const place = at(doc.tree[kind], one, doc.tree), other = first.get(place), [a, b] = [one, other].map(o => o && stored(doc, kind, o));
    if (other) found.push({i, one, other, old: Boolean(a && b) && at(doc.base[kind], a, doc.base) === at(doc.base[kind], b, doc.base)});
    else first.set(place, one);
  });
  return found;
}
const both = ({one, other}) => `"${one.name}" (${unitOf(one)}) and "${other.name}" (${unitOf(other)}) have the same measurement, tags and field, so one overwrites the other in InfluxDB. Give one another name, or use $name or $units in the measurement, the field key or a tag.`;

// {page, at, field, sub, text}. Like all of Setup it judges what was changed, so
// an old oddity does not block an unrelated edit.
export function uploadProblems(doc) {
  const {tree, base} = doc, found = [];
  const put = (at, field, text, sub) => { if (text) found.push({page: 'uploaders', at, field, sub, text}); };
  const proxy = tree.device?.httpsproxy, proxied = !equal(proxy, base.device?.httpsproxy);
  for (const kind of keys) {
    const now = tree[kind], old = plain(base[kind]) ? base[kind] : {};
    if (!editable(now) || (plain(base[kind]) && equal(bare(now), bare(old)) && !(proxied && secure(now.url)) && !renamed(doc, kind))) continue;
    const {name} = kinds[kind], changed = (...names) => names.some(n => !equal(now[n], old[n])) || !plain(base[kind]);
    const say = (field, text, sub) => put(kind, field, text && `${name}: ${text}`, sub);
    if (kind !== 'pvoutput') {
      if (changed('url') || (proxied && secure(now.url))) say('url', addressProblem(now.url, {proxy}));
      if (changed('postInterval') && !(whole(now.postInterval, 5, 3600) && now.postInterval % 5 === 0)) say('postInterval', 'The interval is 5 to 3600 seconds, in steps of 5.');
      if (changed('bulksend') && !whole(now.bulksend, 1, 10)) say('bulksend', 'The meter puts 1 to 10 intervals into one request.');
      const length = [now.url, now.database, now.retp, now.bucket].reduce((n, x) => n + encodeURIComponent(x ?? '').length, 80);
      if (changed('url', 'database', 'retp', 'bucket') && length > 500) say('url', 'The address with its names is longer than the 500 characters the meter can send.');
    }
    for (const [field, rule] of rules[kind]) if (changed(field, ...(['user', 'pwd'].includes(field) ? ['user', 'pwd'] : []))) say(field, rule(now[field], now));
    if (now.begdate !== undefined && changed('begdate') && !(Number(now.begdate) > 0)) say('begdate', 'Enter the whole date, or leave it empty.');
    if (influx(kind)) {
      for (const field of ['measurement', 'fieldkey']) if (changed(field) && !blank(now[field]) && !word.test(now[field])) say(field, `The ${labels[field].toLowerCase()} can’t contain spaces, quotes or "\\".`);
      const tags = now.tagset ?? [];
      if (changed('tagset')) {
        if (tags.length > 16) say('tagset', 'The meter takes at most 16 tags.');
        if (tags.some(t => !word.test(t.key ?? '') || !word.test(t.value ?? ''))) say('tagset', 'Each tag needs a key and a value, without spaces or quotes.');
        else if (new Set(tags.map(t => t.key)).size < tags.length) say('tagset', 'Two tags have the same key.');
      }
      const bad = tags.every(t => !blank(t.value)) && (now.outputs ?? []).map(o => series(now, o, tree)).find(x => x.length > 320 || x.parts.some(p => !p));
      if (bad) say('measurement', bad.length > 320 ? 'Measurement, field key and tags are too long together. The meter allows 320 characters.' : 'A measurement, field key or tag would be empty.');
    }
    if (now.outputs) outputProblems(doc, kind, say);
    if (influx(kind)) for (const clash of clashes(doc, kind)) if (!clash.old) say('name', both(clash), clash.i);
    if (changed('outputs')) {
      if (kind === 'pvoutput' ? !now.outputs?.some(o => ['generation', 'consumption'].includes(o.name)) : !now.outputs?.length) {
        say('outputs', kind === 'pvoutput' ? 'Add generation or consumption. PVOutput needs one of them.' : 'Add at least one value to send.');
      }
    }
  }
  if (proxied && !blank(proxy)) put('proxy', 'httpsproxy', addressProblem(proxy, {plainOnly: true}));
  if (!equal(tree.metrics, base.metrics) && metricsMode(tree.metrics) === 'invalid') put('prometheus', 'metrics', 'Choose who may read the metrics.');
  if (tree.syslog !== undefined && !equal(tree.syslog, base.syslog)) {
    const {host: to, port, ...more} = plain(tree.syslog) ? tree.syslog : {}, bytes = String(to ?? '').split('.');
    if (bytes.length !== 4 || !bytes.every(b => /^(0|[1-9]\d{0,2})$/.test(b) && b < 256) || bytes[0] < 1 || bytes[0] > 223 || Number(bytes[0]) === 127) put('syslog', 'host', 'Syslog: enter the IPv4 address of the collector, for example 192.168.1.20. Names don’t work here.');
    if (port !== undefined && !(typeof port === 'number' && whole(port, 1, 65535))) put('syslog', 'port', 'Syslog: the port is a number from 1 to 65535.');
    if (Object.keys(more).length) put('syslog', 'host', 'Syslog has a setting this firmware refuses. Turn it off and on again.');
  }
  return found;
}

// ---- What a save would change. Never the value of a secret. ----

const seconds = x => `${x} s`;
const loginFate = (a, b) => { const [x, y] = [a, b].map(inside); return x === y ? x !== undefined && 'kept' : y === undefined ? 'removed' : x === undefined ? 'set' : 'changed'; };
export function uploadChanges(doc) {
  const {tree, base} = doc, list = [];
  for (const kind of keys) {
    const now = tree[kind], old = base[kind], title = `Upload · ${kinds[kind].name}`;
    const line = (what, from, to) => list.push({page: 'uploaders', at: kind, title, what, ...(from !== undefined && {from}), ...(to !== undefined && {to})});
    if (old === undefined && now === undefined) continue;
    if (now === undefined) { line('Removed'); continue; }
    if (old === undefined) { line('Added', undefined, kind === 'pvoutput' ? 'pvoutput.org' : shown(now.url)); continue; }
    if (!editable(now) || !editable(old)) continue;
    for (const [field, what] of Object.entries(labels)) {
      const a = old[field], b = now[field];
      if (equal(a, b) || (blank(a) && blank(b))) continue;
      if (field === secrets[kind]) line(what, undefined, blank(b) ? 'removed' : blank(a) ? 'set' : 'replaced');
      else if (field === 'stop') { if (flag(a) !== flag(b)) line(what, flag(a) ? 'stopped' : 'running', flag(b) ? 'stopped' : 'running'); }
      else if (field === 'reload') { if (flag(a) !== flag(b)) line(what, flag(a) ? 'on' : 'off', flag(b) ? 'on' : 'off'); }
      else if (field === 'begdate') line(what, dayOf(base, kind) || 'not set', dayOf(tree, kind) || 'not set');
      else if (field === 'url') {
        if (shown(a) !== shown(b)) line(what, shown(a) || 'not set', shown(b) || 'not set');
        const fate = loginFate(a, b);
        if (fate) line('Login in the address', undefined, fate);
      } else { const show = x => blank(x) ? 'not set' : field === 'postInterval' ? seconds(x) : String(x); line(what, show(a), show(b)); }
    }
    if (memory(doc).wake.has(kind)) line('Start it again');
    const tags = node => (node.tagset ?? []).map(t => `${t.key}=${t.value}`).join(', ') || 'none';
    if (tags(now) !== tags(old)) line('Tags', tags(old), tags(now));
    const say = (o, from) => { const {tokens} = parse(o.script); return `${tokens ? describe(tokens, from.inputs) || 'empty' : String(o.script)}${fixedUnit(kind, o) ? '' : `, ${unitOf(o)}`}`; };
    const outputs = Array.isArray(now.outputs) ? now.outputs : [], before = memory(doc).outputs[kind];
    for (const o of outputs) {
      const was = stored(doc, kind, o);
      if (!was) line(`New value ${o.name}`, undefined, say(o, tree));
      else {
        if (String(was.name) !== String(o.name)) line('Value renamed', String(was.name), String(o.name));
        if (say(was, base) !== say(o, tree) && !equal([was.script, unitOf(was)], [o.script, unitOf(o)])) line(`Value ${o.name}`, say(was, base), say(o, tree));
      }
    }
    before.forEach((o, i) => { if (!outputs.includes(o)) line('Value removed', String(old.outputs[i].name)); });
  }
  const other = (at, title, what, from, to) => { if (from !== to) list.push({page: 'uploaders', at, title, what, from, to}); };
  const modes = {off: 'off', on: 'on', open: 'open for anyone', invalid: 'not valid'};
  other('prometheus', 'Prometheus', 'Metrics', modes[metricsMode(base.metrics)], modes[metricsMode(tree.metrics)]);
  const target = x => plain(x) ? `${x.host ?? ''}:${x.port ?? 514}` : 'off';
  other('syslog', 'Syslog', 'Send messages to', target(base.syslog), target(tree.syslog));
  if (!equal(tree.device?.httpsproxy, base.device?.httpsproxy)) {
    const [a, b] = [base, tree].map(x => x.device?.httpsproxy), fate = loginFate(a, b);
    other('proxy', 'HTTPS proxy', 'Address', shown(a) || 'not set', shown(b) || 'not set');
    if (fate) list.push({page: 'uploaders', at: 'proxy', title: 'HTTPS proxy', what: 'Login in the address', to: fate});
  }
  return list;
}

// ---- What the reader should know before that: lost, repeated or opened data. ----

export function uploadWarnings(doc) {
  const {tree, base} = doc, found = [];
  for (const kind of keys) {
    const now = tree[kind], old = base[kind], {name} = kinds[kind], say = (text, fix) => found.push({kind, name, text, ...(fix && {fix})});
    if (plain(old) && now === undefined) {
      say('It stops, and its settings with the password or key leave the meter. Data on the server stays. If you may need it again, stop it instead.');
      continue;
    }
    // Also when something else was changed: one of the two is being lost all the time.
    if (influx(kind) && editable(now)) for (const clash of clashes(doc, kind)) if (clash.old) say(both(clash));
    if (!editable(now) || (old !== undefined && !editable(old)) || (plain(old) && equal(bare(now), bare(old)) && tree.device?.name === base.device?.name && !memory(doc).wake.has(kind))) continue;
    const was = plain(old) ? old : {}, fresh = !plain(old), changed = (...names) => names.some(n => !equal(now[n], was[n]) && !(blank(now[n]) && blank(was[n])));
    const day = dayOf(tree, kind), begin = day ? `from ${day} on, as far as the meter's log goes back` : 'now';
    if (!fresh && flag(now.stop) && !flag(was.stop)) say('While it is stopped nothing is lost: the values stay in the log, and it sends them after a start.');
    if (Number(now.begdate) - (kind === 'pvoutput' ? 3600 * (Number(tree.timezone) || 0) : 0) > Date.now() / 1000) say(`The start date ${day} is in the future. It sends nothing until then.`);
    if (kind === 'pvoutput') {
      if (flag(now.reload) && !flag(was.reload)) say('Reload overwrites what PVOutput has for the last 14 days (90 with a donation) and can take hours. It repeats after every restart until you turn it off.');
      // Any change loads the settings again, and with Reload that starts over.
      if (!fresh && flag(now.reload) && flag(was.reload) && !flag(now.stop) && now.revision !== old.revision) {
        say('Reload is still on, so this save makes it send the last 14 days (90 with a donation) again and overwrite them there.', {label: 'Turn Reload off', run: () => set(now, 'reload', undefined)});
      }
      if (!fresh && changed('systemid')) say('This is another system. It continues from what PVOutput has there, at most 14 days back (90 with a donation).');
      if (!fresh && changed('begdate') && day && !(flag(now.reload))) say('A later start date skips what was not sent before it. An earlier one does not fill in older data.');
      continue;
    }
    // A place the server has no data for: the meter starts at the date, or now.
    const place = kind === 'emoncms' ? ['url', 'node', 'userid'] : kind === 'influxdb' ? ['url', 'database', 'retp', 'measurement', 'fieldkey', 'tagset'] : ['url', 'bucket', 'orgid', 'measurement', 'fieldkey', 'tagset'];
    const moved = !fresh && renamed(doc, kind);
    if (!fresh && (changed(...place) || moved)) {
      const what = [...place.filter(n => changed(n)).map(n => n === 'tagset' ? 'tags' : labels[n].toLowerCase()), ...(moved ? ['device name'] : [])].join(', ');
      say(`New ${what}: this is a new place for the data. If the server has nothing from this meter there, it starts ${begin}.${day ? ' That can send a lot again.' : ' Values it has not sent yet are skipped. Set a start date to send older ones.'}`);
    } else if (fresh) say(`If the server has nothing from this meter yet, it starts ${begin}.${day ? '' : ' Set a start date to send older values too.'}`);
    else if (changed('begdate') && day) say('A later start date skips what was not sent before it. An earlier one does not fill in older data where the server has newer.');
    if (influx(kind) && !fresh && (now.outputs ?? []).some(o => { const w = stored(doc, kind, o); return w && !equal(series(now, o, tree).parts, series(now, w, tree).parts); }) && !changed('measurement', 'fieldkey', 'tagset')) {
      say('A new name or unit makes a new series. The old one stays on the server and ends here.');
    }
    if (kind === 'emoncms' && !blank(was.userid) && blank(now.userid)) say('Without the user ID the values and the API key go unencrypted.');
  }
  if (!blank(base.device?.httpsproxy) && blank(tree.device?.httpsproxy) && plain(tree.pvoutput)) found.push({kind: 'proxy', name: 'HTTPS proxy', text: 'Without it the PVOutput API key and values go unencrypted.'});
  if (metricsMode(tree.metrics) === 'open' && metricsMode(base.metrics) !== 'open') found.push({kind: 'prometheus', name: 'Prometheus', text: 'Anyone who reaches the meter can read channel names, consumption and device health, without a login.'});
  return found;
}
