// Setup / Device, the rest: time servers, how often to ask them, Wi-Fi roaming
// and the switch for web pages from the SD card. Rules first, then the fields.
import {equal} from './config-json.js';
import {el, field, text, number, toggle, link} from './setup-ui.js';

// What the firmware does (setConfig.cpp, ntpCheck.h, wifiRoam.h): the interval
// is in seconds, nothing or 0 means an hour, and anything else is moved into
// 5 minutes to a day. Names over 79 characters are skipped.
const HOUR = 3600, LEAST = 300, MOST = 86400, SERVERS = 3, LONGEST = 79;
export const interval = value => {
  const seconds = Math.trunc(Number(value)) || 0;
  return seconds ? Math.min(MOST, Math.max(LEAST, seconds)) : HOUR;
};
const servers = value => String(value ?? '').split(/[ ,;\t\r\n]+/).filter(Boolean);
// As jBool(): true, "true" and any number but 0.
const on = value => typeof value === 'string' ? /^(t|[+-]?0*[1-9])/.test(value) : Math.trunc(Number(value ?? 0)) !== 0;
const minutes = seconds => Number((seconds / 60).toFixed(2));

// An edit that means what the file already said puts the file's own value back.
function put(doc, name, value, same) {
  const device = doc.tree.device ??= {}, old = doc.base.device?.[name];
  const next = same(old, value) ? old : value;
  if (next === undefined) delete device[name];
  else device[name] = next;
}
export const setServers = (doc, value) => put(doc, 'ntp', value.trim() || undefined, (a, b) => String(a ?? '').trim() === (b ?? ''));
export const setInterval = (doc, value) => put(doc, 'ntpinterval', value === undefined ? undefined : Math.round(value * 60),
  (a, b) => b === undefined ? !Number(a) : a !== undefined && Number(a) === b);
export const setFlag = (doc, name, value) => put(doc, name, value || undefined, (a, b) => on(a) === Boolean(b));

export function extraProblems({tree, base}) {
  const found = [], now = tree.device ?? {}, old = base.device ?? {};
  if (!equal(now.ntp, old.ntp)) {
    const list = servers(now.ntp), wrong = list.find(name => !/^[\w.-]+$/.test(name) || name.length > LONGEST);
    if (wrong) found.push(`"${wrong.length > 30 ? wrong.slice(0, 30) + '…' : wrong}" is not a time server name. Use host names or IPv4 addresses.`);
    else if (now.ntp !== undefined && !list.length) found.push('Enter a time server name, or leave the field empty.');
    else if (list.length > SERVERS) found.push(`Use at most ${SERVERS} time servers.`);
  }
  const {ntpinterval: every} = now;
  if (unusable({tree, base})) {
    found.push(`Set the time sync interval to ${LEAST / 60} to ${MOST / 60} minutes, or leave it empty.${Number.isNaN(every) ? ' Write decimals with a point.' : ''}`);
  }
  return found.map(message => ({page: 'device', text: message}));
}

export function extraChanges({tree, base}) {
  const list = [], now = tree.device ?? {}, old = base.device ?? {};
  const add = (name, what, show) => { if (!equal(old[name], now[name]) && show(old[name]) !== show(now[name])) list.push({page: 'device', title: 'Device', what, from: show(old[name]), to: show(now[name])}); };
  add('ntp', 'Time servers', value => servers(value).join(', ') || 'automatic');
  add('ntpinterval', 'Time sync interval', value => value === now.ntpinterval && unusable({tree, base}) ? 'not usable' : `${minutes(Number(value) || HOUR)} minutes`);
  add('roam', 'Move to the strongest access point', value => on(value) ? 'on' : 'off');
  add('sdwebui', 'Built-in pages from the SD card', value => on(value) ? 'on' : 'off');
  return list;
}

// ---- Fields ----

// What was typed as the interval, while it is no usable number. The page can be
// drawn again before that is put right, and an empty box would hide the reason.
const typed = new WeakMap();
const unusable = ({tree, base}) => {
  const every = tree.device?.ntpinterval;
  return every !== undefined && !equal(every, base.device?.ntpinterval) && !(every >= LEAST && every <= MOST);
};

export function timeFields(s, edit, error) {
  const {doc} = s, device = doc.tree.device ?? {};
  const every = number(unusable(doc) ? typed.get(doc) : Number(device.ntpinterval) ? minutes(Number(device.ntpinterval)) : undefined,
    value => { typed.set(doc, every.value); edit(() => setInterval(doc, value)); }, {placeholder: '60'});
  return [
    field('Time servers', text(device.ntp, value => edit(() => setServers(doc, value)), {placeholder: 'automatic', autocapitalize: 'off'}), {error: error(/time server/),
      help: () => servers(doc.tree.device?.ntp).length ? 'Asked in turn. If they fail, the meter tries the ones your network offers, then time1 to time4.google.com.'
        : `Optional. Up to ${SERVERS} names or IPv4 addresses, with commas between them. Empty: the servers your network offers, otherwise time1 to time4.google.com.`}),
    field('Time sync interval, minutes', every, {error: error(/sync interval/),
      help: () => {
        const stored = Number(doc.tree.device?.ntpinterval), used = interval(stored);
        return stored && used !== stored && equal(doc.tree.device?.ntpinterval, doc.base.device?.ntpinterval) ? `The file says ${minutes(stored)} minutes, but the meter uses ${minutes(used)}.`
          : `How often the meter asks for the time. ${LEAST / 60} to ${MOST / 60}, empty means ${HOUR / 60}.`;
      }}),
  ];
}
export function networkFields(s, edit) {
  const {device = {}} = s.doc.tree;
  return [toggle('Move to the strongest Wi-Fi access point', on(device.roam), value => edit(() => setFlag(s.doc, 'roam', value)),
    'For several access points with the same network name. If the signal is weaker than −70 dBm, the meter looks every 5 minutes for one that is at least 8 dB stronger. It moves at most once in 10 minutes. Off by default.')];
}
export function pageFields(s, edit) {
  const {device = {}} = s.doc.tree;
  return [toggle('Built-in pages from the SD card', on(device.sdwebui), value => edit(() => setFlag(s.doc, 'sdwebui', value)),
    'For testing changed pages. The built-in UI then comes from files on the card, which may not match this firmware. Off by default.'),
  el('p', {class: 'su-help'}, 'If a page from the card does not work, turn this off in ', link('Recovery', '/recovery'), '.')];
}
