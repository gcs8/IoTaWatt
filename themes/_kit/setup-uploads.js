// Setup / Uploads: where the meter sends its values by itself, and who may fetch
// them. The rules are in setup-uploads-model.js.
import {kinds, flag, metricsMode} from './uploads.js';
import {units, statuses, secrets, editable, shown, inside, loginOf, typeAddress, dropLogin, secure, ported, dayOf, setDay, put, memory, stored, add, bringBack, wake, fixedUnit} from './setup-uploads-model.js';
import {restore, set} from './setup-model.js';
import {calculator, valueOf, show} from './setup-outputs.js';
import * as script from './script.js';
import {duration} from './format.js';
import {energyNote} from './setup-integrators.js';
import {el, field, text, select, number, group, note, button, link, swap, toggle} from './setup-ui.js';

const others = {prometheus: 'Prometheus', syslog: 'Syslog', proxy: 'HTTPS proxy'};
const about = {
  influxdb: 'A database for time series, version 1.x, usually in your own network.',
  influxdb2: 'A database for time series, version 2.x, in your own network or in the cloud.',
  emoncms: 'Open energy monitoring, at emoncms.org or on your own server.',
  pvoutput: 'A public site to log and compare solar power and consumption.',
};
const listed = {influxdb: 'Measurements', influxdb2: 'Measurements', emoncms: 'Emoncms inputs', pvoutput: 'Values'};
const plain = x => x !== null && typeof x === 'object' && !Array.isArray(x);
const count = (n, what) => `${n} ${what}${n === 1 ? '' : 's'}`;

export function uploadsView(s, chosen, sub) {
  const {doc} = s, {tree, base} = doc, items = {...Object.fromEntries(Object.entries(kinds).map(([kind, k]) => [kind, k.name])), ...others};
  const at = Object.hasOwn(items, chosen ?? '') ? chosen : undefined;
  memory(doc);
  const list = el('ul', {class: 'su-list su-uploads'}), side = el('div', {class: 'su-side'});
  const view = el('div', {class: 'su-split', 'data-open': at ? '' : undefined},
    el('div', {class: 'su-panel'}, el('div', {class: 'su-title'}, el('h3', {}, 'Uploads')), list), side);
  const live = kind => s.sends?.()?.find(row => row.kind === kind);
  const edit = change => { change(); s.touch(); };
  const again = change => { change(); s.touch(); build(); view.sync(); };
  const error = (name, n) => () => s.problems.find(p => p.page === 'uploaders' && p.at === at && p.field === name && p.sub === n)?.text;
  const home = '#/setup/uploaders';

  // ---- The list ----

  const access = () => {
    const mode = metricsMode(tree.metrics), {admin, readMode} = s.access ?? {};
    if (mode === 'off') return 'Nothing can be read.';
    if (mode === 'open') return 'No login or token needed.';
    if (admin === false) return 'No login needed, because the meter has no admin password.';
    return {open: 'No login needed at the moment, because everyone may read the meter.',
      lan: 'No login needed in the meter’s own subnet. From elsewhere Prometheus needs the metrics token.',
      login: 'Prometheus needs the metrics token, because reading needs a login.'}[readMode] ?? 'Reading may need the metrics token.';
  };
  const summary = kind => {
    if (kind === 'prometheus') return {off: 'Off', on: 'On', open: 'Open for anyone', invalid: 'Not valid'}[metricsMode(tree.metrics)];
    if (kind === 'syslog') return plain(tree.syslog) ? 'On' : 'Off';
    if (kind === 'proxy') return tree.device?.httpsproxy ? 'Set' : 'Not set';
    const now = tree[kind];
    if (now === undefined) return base[kind] === undefined ? 'Not set up' : 'Removed';
    if (base[kind] === undefined) return 'New';
    if (plain(now) && flag(now.stop) !== flag(base[kind].stop)) return flag(now.stop) ? 'Will stop' : 'Will start';
    return live(kind)?.state ?? (flag(now?.stop) ? 'Stopped' : '…');
  };
  const detail = kind => {
    if (kind === 'prometheus') return metricsMode(tree.metrics) === 'off' ? 'Prometheus fetches the readings from the meter' : access();
    if (kind === 'syslog') return plain(tree.syslog) ? `Copies messages to ${tree.syslog.host || '…'}` : 'Copies the message log to a collector';
    if (kind === 'proxy') return tree.device?.httpsproxy ? shown(tree.device.httpsproxy) : 'Needed for HTTPS addresses';
    const now = tree[kind];
    if (now === undefined) return about[kind];
    if (!editable(now)) return 'Kept as it is';
    return `${kind === 'pvoutput' ? 'pvoutput.org' : shown(now.url) || 'No address yet'} · ${count(now.outputs?.length ?? 0, 'value')}`;
  };
  function rows() {
    Object.entries(items).forEach(([kind, name], i) => {
      const row = list.children[i] ?? list.appendChild(el('li')), wrong = s.problems.some(p => p.page === 'uploaders' && p.at === kind), changed = s.changes.some(c => c.page === 'uploaders' && c.at === kind);
      const state = summary(kind), level = plain(tree[kind]) && base[kind] !== undefined && kind in kinds ? live(kind)?.level : undefined;
      const sign = JSON.stringify([state, level, detail(kind), wrong, changed]);
      if (row.dataset.shown === sign) return;
      row.dataset.shown = sign;
      swap(row, el('a', {href: `${home}/${kind}`, 'aria-current': kind === at ? 'true' : undefined, 'data-k': 'row' + kind, 'data-state': wrong ? 'wrong' : changed ? 'changed' : undefined},
        el('b', {}, name), el('output', {'data-level': level}, state), el('span', {class: 'su-formula'}, detail(kind)), changed && el('i', {class: 'su-dot'}, 'edited')));
    });
  }

  // ---- Fields ----

  // A stored secret is never written into the page, not even as dots of its length.
  function secret(label, node, old, name, {optional, help} = {}) {
    const had = Boolean(old?.[name]), kept = had && node[name] === old[name], typed = !kept && Boolean(node[name]);
    const type = () => {
      const input = el('input', {type: 'password', autocomplete: 'new-password', spellcheck: false, placeholder: optional ? 'Optional' : '', oninput: e => edit(() => put(doc, at, name, name === 'pwd' ? e.target.value : e.target.value.trim()))});
      return field(label, input, {help, error: error(name), focus: name});
    };
    if (!kept && !typed) {
      const row = type();
      if (had) row.querySelector('input').after(button('Keep the old one', () => again(() => { node[name] = old[name]; })));
      return row;
    }
    const swapped = () => { const row = type(); shownRow.replaceWith(row); parts.splice(parts.indexOf(shownRow), 1, row); row.sync(); row.querySelector('input').focus(); };
    const replace = button('Replace', () => { edit(() => set(node, name, undefined)); swapped(); if (had) parts.find(p => p.querySelector?.('input[type=password]'))?.querySelector('input').after(button('Keep the old one', () => again(() => { node[name] = old[name]; }))); }, {'aria-label': `Replace: ${label}`});
    const shownRow = field(label, replace, {help, error: error(name), focus: name});
    replace.before(el('span', {class: 'su-set'}, kept ? 'Set, unchanged' : 'New value entered'));
    replace.after(typed && had && button('Keep the old one', () => again(() => { node[name] = old[name]; })) || '', optional && button('Clear', () => again(() => set(node, name, undefined)), {'aria-label': `Clear: ${label}`}) || '');
    replace.parentNode.classList.add('su-secret');
    return shownRow;
  }
  const plainText = (label, node, name, {help, optional, ...props} = {}) => field(label, text(node[name], value => edit(() => {
    put(doc, at, name, value.trim());
  }), {placeholder: optional ? 'Optional' : '', ...props}), {help, error: error(name), focus: name});
  const same = (old, name, value) => old && Number(old[name]) === value ? old[name] : value;
  // What becomes of a login in the address, which is never shown.
  function loginNote(place, url) {
    const text_ = el('span'), drop = button('Remove the login', () => again(() => dropLogin(doc, place))), line = el('p', {class: 'su-help su-login'}, text_, ' ', drop);
    line.sync = () => {
      const kept = inside(url()) !== undefined, spare = !kept && memory(doc).logins[place];
      line.hidden = !kept && !spare;
      drop.hidden = !kept;
      text_.textContent = kept ? 'This address contains a login, which is not shown. It is kept.' : spare ? 'The login of the old address is left out, because this is another server. If this one needs a login, write it into the address: http, then name:password@server.' : '';
    };
    loginOf(doc, place);
    return line;
  }
  function server(node, old) {
    const url = field('Server address', text(shown(node.url), value => edit(() => typeAddress(doc, at, value.trim())), {inputMode: 'url', placeholder: 'http://192.168.1.20:8086'}), {error: error('url'), focus: 'url', help: () =>
      [secure(node.url) ? 'Goes through the HTTPS proxy.' : 'Goes unencrypted. That is fine in your own network.',
        !ported(node.url) && (at === 'influxdb' ? 'Without a port the meter uses 8086.' : at === 'influxdb2' && 'Without a port the meter uses 80. InfluxDB usually listens on 8086.')].filter(Boolean).join(' ')});
    return [url, loginNote(at, () => node.url)];
  }
  function timing(node, old) {
    const days = 'The meter asks the server for its newest value and continues from there, or from this date if that is later. Without a date it starts now if the server has nothing yet. It can’t fill gaps before the newest value.';
    return [
      field('Interval, seconds', number(node.postInterval, value => edit(() => { node.postInterval = same(old, 'postInterval', value); }), {whole: true}), {error: error('postInterval'), focus: 'postInterval', help: 'Each value is the average over this time. 5 to 3600, in steps of 5. Best is a time that fits evenly into a minute or an hour.'}),
      field('Intervals per request', number(node.bulksend, value => edit(() => { node.bulksend = same(old, 'bulksend', value); }), {whole: true}), {error: error('bulksend'), focus: 'bulksend', help: () => {
        const every = Number(node.postInterval) * Math.min(10, Number(node.bulksend));
        return `${every > 0 ? `One request every ${every < 60 ? `${every} s` : duration(every)}. ` : ''}${Number(old?.bulksend) > 10 && node.bulksend === old.bulksend ? 'The meter uses 10, its limit. ' : ''}A larger number means fewer requests and later values. Over the internet 6 or more is kinder.`;
      }}),
      start(() => node.type === 'emoncms' && node.userid ? 'With a user ID the meter keeps its position on the SD card and continues from there. The date counts only for a new server, node or user ID. Without a date it then starts now.' : days),
    ];
  }
  const start = help => field('Start date', el('input', {type: 'date', value: dayOf(tree, at), oninput: e => edit(() => { if (e.target.validity.badInput) tree[at].begdate = NaN; else setDay(doc, at, e.target.value); })}), {error: error('begdate'), focus: 'begdate', help});

  function tags(node) {
    const box = el('div', {class: 'su-tags'}), all = node.tagset ?? [];
    const cell = (tag, name, i) => el('input', {type: 'text', value: tag[name] ?? '', placeholder: name[0].toUpperCase() + name.slice(1), 'aria-label': `Tag ${i + 1}, ${name}`, 'data-k': `tag${i}${name}`, spellcheck: false, autocomplete: 'off', oninput: e => edit(() => { tag[name] = e.target.value.trim(); })});
    box.append(...all.map((tag, i) => el('div', {}, cell(tag, 'key', i), '=', cell(tag, 'value', i), button('×', () => again(() => all.splice(i, 1)), {'aria-label': `Remove tag ${i + 1}`, 'data-k': 'untag' + i}))));
    const more = button('Add a tag', () => { again(() => { (node.tagset ??= []).push({key: '', value: ''}); }); side.querySelector(`[data-k=tag${node.tagset.length - 1}key]`)?.focus(); }, {disabled: all.length >= 16, 'aria-label': 'Add a tag'});
    const row = field('Tags', more, {error: error('tagset'), focus: 'tagset', help: 'Optional. InfluxDB finds data by tags quickly. If several meters write to the same place, the tags together must be unique to this one, for example device = $device.'});
    more.before(box);
    return row;
  }

  function values(node, kind) {
    const box = el('ul', {class: 'su-list su-outputs'}), title = el('span');
    const extra = () => again(() => {
      const all = node.outputs ??= [], free = kind === 'emoncms' ? [...Array(99).keys()].map(n => n + 1).find(n => !all.some(o => Number(o.name) === n))
        : kind === 'pvoutput' ? statuses.find(n => !all.some(o => o.name === n)) : '';
      all.push({name: free ?? '', units: 'Watts', script: ''});
      s.go(`${home}/${kind}/${all.length - 1}`);
      s.find('Name')?.focus();
    });
    const node_ = el('section', {class: 'su-values'}, el('div', {class: 'su-title'}, el('h3', {}, listed[kind]), title, button('Add a value', extra)), el('p', {class: 'su-error', role: 'alert', hidden: true}), box);
    node_.sync = () => {
      const all = node.outputs ?? [], wrong = error('outputs')();
      title.textContent = all.length ? String(all.length) : '';
      const alert = node_.querySelector('.su-error');
      if (alert.textContent !== (wrong ?? '')) alert.textContent = wrong ?? '';
      alert.hidden = !wrong;
      const have = [...box.children];
      all.forEach((o, i) => {
        const row = have[i]?.querySelector('a') ? have[i] : have[i] ? (have[i].replaceChildren(), have[i]) : box.appendChild(el('li'));
        const old = stored(doc, kind, o), bad = s.problems.some(p => p.at === kind && p.sub === i), unit = fixedUnit(kind, o) ?? (o.units || 'Watts');
        const sign = JSON.stringify([o, old, bad, tree.inputs?.map(x => x?.name)]);
        if (row.dataset.shown !== sign) {
          row.dataset.shown = sign;
          const {tokens} = script.parse(o.script), changed = !s.same(old ?? null, o);
          swap(row, el('a', {href: `${home}/${kind}/${i}`, 'data-k': 'value' + i, 'data-state': bad ? 'wrong' : undefined}, el('b', {}, o.name === '' ? 'No name' : String(o.name)), el('output'),
            el('span', {class: 'su-formula'}, `${tokens ? script.describe(tokens, tree.inputs) || 'Empty' : String(o.script ?? 'Empty')} · ${unit}`), changed && el('i', {class: 'su-dot'}, old ? 'edited' : 'new')));
        }
        const now = row.querySelector('output'), value = energy(unit) ? '' : show(valueOf(s, o, unit), unit);
        if (now.textContent !== value) now.textContent = value;
      });
      have.slice(all.length).forEach(row => row.remove());
      if (!all.length) box.replaceChildren(el('li', {class: 'su-none'}, 'Nothing to send yet.'));
    };
    return node_;
  }
  const energy = unit => /h$/i.test(unit) && !/^hz$/i.test(unit);

  // ---- One uploader ----

  let parts = [];
  const back = (href, title) => el('a', {class: 'su-back', href, 'data-up': href === home ? undefined : ''}, `← ${title}`);
  const head = (small, title, now) => el('div', {class: 'su-head'}, el('div', {}, el('small', {}, small), el('h3', {}, title)), now);
  const panel = (...children) => swap(side, el('div', {class: 'su-panel su-editor'}, ...children));

  function uploader(kind) {
    const node = tree[kind], old = plain(base[kind]) ? base[kind] : undefined, {name} = kinds[kind];
    if (node === undefined) {
      panel(back(home, 'All uploads'), head('Upload', name), el('p', {class: 'su-help'}, about[kind]), el('div', {class: 'su-actions su-end'},
        button(`Add ${name}`, () => { again(() => add(doc, kind)); side.querySelector('input:not([type=checkbox])')?.focus(); }, {class: 'su-primary'}),
        old && button('Undo the removal', () => again(() => bringBack(doc, kind, restore)))));
      return;
    }
    if (!editable(node)) {
      panel(back(home, 'All uploads'), head('Upload', name), el('div', {class: 'su-group'}, note('These settings have a form this page doesn’t know. They are kept exactly as they are. The built-in UI may show them.', 'warn')));
      return;
    }
    const now = el('div', {class: 'su-state'}), state = el('strong'), since = el('span'), why = el('p');
    now.append(state, since, why);
    now.sync = () => {
      const row = old && live(kind), value = old ? summary(kind) : 'Not saved yet';
      if (state.textContent !== value) state.textContent = value;
      state.dataset.level = row?.level ?? '';
      since.textContent = row?.lag == null ? '' : `last sent: ${duration(row.lag)} ago`;
      why.textContent = row ? [row.note, row.message && `The meter says: ${row.message}`].filter(Boolean).join(' ') : '';
      why.hidden = !why.textContent;
    };
    const run = toggle('Send to ' + name, !flag(node.stop), on => edit(() => { if (on) delete node.stop; else node.stop = old && flag(old.stop) ? old.stop : true; if (old && flag(old.stop) === flag(node.stop)) set(node, 'stop', old.stop); }), 'While this is off the settings stay, and the values wait in the log.');
    // Stopped by the meter: only a new revision starts it again.
    const retry = button('Start it again', () => again(() => wake(doc, kind)));
    retry.sync = () => { retry.hidden = !old || live(kind)?.state !== 'Stopped by the meter' || flag(node.stop) || node.revision !== old.revision; };
    const sections = [];
    if (kind === 'influxdb') sections.push(group('Server', ...server(node, old), plainText('Database', node, 'database', {help: 'It must exist on the server.'}),
      plainText('Retention policy', node, 'retp', {optional: true, help: 'Leave it empty for the database’s default.'}), plainText('User name', node, 'user', {optional: true}), secret('Password', node, old, 'pwd', {optional: true})));
    if (kind === 'influxdb2') sections.push(group('Server', ...server(node, old), plainText('Bucket', node, 'bucket', {help: 'It must exist on the server.'}),
      plainText('Organization ID', node, 'orgid', {help: '16 digits, not the name. InfluxDB shows it under About.'}), secret('Token', node, old, 'authtoken', {help: 'An API token that may read and write this bucket. It has 88 characters.'})));
    if (kind === 'emoncms') {
      sections.push(group('Server', ...server(node, old), plainText('Node', node, 'node', {help: 'Groups the values of this meter in Emoncms.'}), secret('API key', node, old, 'apikey', {help: 'The read & write key from your Emoncms account, 32 digits.'}),
        plainText('User ID', node, 'userid', {placeholder: 'Optional', inputMode: 'numeric', help: () => node.userid ? 'The values are sent encrypted.' : (node.username ? `The old setting "username" (${node.username}) has no effect. If that is your user ID, enter it here. ` : '') + 'Recommended. With it the meter encrypts what it sends. It is at the top of My Account in Emoncms.'})));
    }
    if (kind === 'pvoutput') {
      sections.push(group('Account', secret('API key', node, old, 'apikey', {help: '40 digits, from pvoutput.org under Settings.'}), plainText('System ID', node, 'systemid', {inputMode: 'numeric', help: 'From pvoutput.org under Settings, Registered Systems. The time zone there must be the meter’s.'}),
        tree.device?.httpsproxy ? note('Goes encrypted through the HTTPS proxy.') : note('Without the HTTPS proxy the API key goes to pvoutput.org unencrypted.', 'warn')),
      group('When', note('The interval is the one of your system on pvoutput.org: 5, 10 or 15 minutes.'),
        start('The meter continues after the newest value PVOutput has, or from this date if that is later. PVOutput takes at most the last 14 days, 90 with a donation.'),
        toggle('Reload history', flag(node.reload), on => edit(() => { set(node, 'reload', on || undefined); if (old && flag(old.reload) === on) set(node, 'reload', old.reload); }), 'Overwrites what PVOutput has. It can take hours and repeats after every restart, so turn it off when it is done.')));
    } else sections.push(group('When', ...timing(node, old)));
    if (kind.startsWith('influxdb')) sections.push(group('Names in the database', plainText('Measurement', node, 'measurement', {optional: true, placeholder: '$name', help: 'Text with $name, $units and $device, for example $name.$units. Empty means $name.'}),
      plainText('Field key', node, 'fieldkey', {optional: true, placeholder: 'value', help: 'The same words work here. Empty means "value".'}), tags(node)));
    const undo = old && button('Undo changes here', () => again(() => bringBack(doc, kind, restore)));
    if (undo) undo.sync = () => { undo.hidden = !s.changes.some(c => c.page === 'uploaders' && c.at === kind); };
    const list_ = values(node, kind);
    panel(back(home, 'All uploads'), head('Upload', name, now), el('div', {class: 'su-group'}, run, retry), ...sections, list_,
      el('div', {class: 'su-actions su-end'}, undo, button('Remove', () => {
        if (!confirm(`Remove ${name}? ${secrets[kind] && old ? 'Its password or key leaves the meter too. ' : ''}Data on the server stays.`)) return;
        again(() => { delete tree[kind]; });
      }, {class: 'su-danger'})));
    parts = [now, retry, ...side.querySelectorAll('.su-field, .su-login'), list_, ...(undo ? [undo] : [])];
  }

  // ---- One value ----

  function value(kind, i) {
    const node = tree[kind], o = node?.outputs?.[i], up = `${home}/${kind}`;
    if (!o) return uploader(kind);
    const old = stored(doc, kind, o), fixed = () => fixedUnit(kind, o), unit = () => fixed() ?? (o.units || 'Watts');
    const taken = node.outputs.filter(x => x !== o).map(x => x.name);
    const name = kind === 'pvoutput' ? field('Name', select([...statuses, ...(statuses.includes(o.name) ? [] : [o.name])].map(n => [n, taken.includes(n) ? `${n} (already sent)` : n]), o.name, n => again(() => { o.name = n; })), {error: error('name', i), help: 'The extended values work only with a donation to PVOutput.'})
      : field('Name', text(o.name, v => edit(() => { o.name = old && String(old.name) === v.trim() ? old.name : v.trim(); }), {inputMode: kind === 'emoncms' ? 'numeric' : 'text'}), {error: error('name', i),
        help: kind === 'emoncms' ? 'The number of the input in Emoncms, 1 to 99.' : '$name stands for it. The same name may appear twice if $units tells them apart.'});
    const current = units.find(u => u.toLowerCase() === String(o.units || 'Watts').toLowerCase()) ?? o.units;
    const what = fixed() ? note(o.name === 'voltage' ? 'PVOutput always gets volts.' : 'PVOutput always gets watts and watt-hours. Negative values are left out.')
      : field('Unit', select([...units, ...(units.includes(current) ? [] : [current])].map(u => [u, u]), current, u => edit(() => { o.units = old && u.toLowerCase() === String(old.units || 'Watts').toLowerCase() ? old.units : u; if (o.units === undefined) delete o.units; })), {});
    const now = el('div', {class: 'su-live'}), strong = el('strong'), span = el('span'), heading = el('h3');
    now.append(el('small', {}, 'Result now'), strong, span);
    now.sync = () => {
      const u = unit(), v = energy(u) ? null : valueOf(s, o, u);
      strong.textContent = show(v, u);
      span.textContent = v !== null ? 'from the current readings' : energy(u) ? 'energy is counted in the meter’s logs' : '';
      heading.textContent = o.name === '' ? 'No name' : String(o.name);
    };
    const box = el('div', {class: 'su-group'}), wrong = energyNote(kind, o, s.can);
    const undo = old && button('Undo changes here', () => again(() => restore(o, old)));
    if (undo) undo.sync = () => { undo.hidden = s.same(o, old); };
    panel(back(up, kinds[kind].name), el('div', {class: 'su-head'}, el('div', {}, el('small', {}, `Value for ${kinds[kind].name}`), heading), now), el('div', {class: 'su-pair'}, name, what, wrong), box,
      el('div', {class: 'su-actions su-end'}, link('Done', up, {class: 'su-done'}), undo, button('Remove', () => {
        if (!confirm(`Remove ${o.name === '' ? 'this value' : o.name}?`)) return;
        node.outputs.splice(node.outputs.indexOf(o), 1);
        s.touch();
        s.go(up);
      }, {class: 'su-danger'})));
    parts = [now, name, wrong, ...(what.sync ? [what] : []), ...(undo ? [undo] : []), ...calculator(s, o, box, edit, build, fixed())];
  }

  // ---- Prometheus, syslog, proxy ----

  function prometheus() {
    const mode = metricsMode(tree.metrics), web = `${location.origin}/metrics`;
    const pick = (id, title, line) => el('label', {}, el('input', {type: 'radio', name: 'su-metrics', value: id, checked: mode === id, 'data-k': 'metrics' + id, onchange: () => again(() => {
      if (metricsMode(base.metrics) === id) { if (base.metrics === undefined) delete tree.metrics; else tree.metrics = base.metrics; }
      else set(tree, 'metrics', {off: undefined, on: true, open: 'open'}[id]);
    })}), el('span', {}, el('b', {}, title), el('small', {}, line)));
    const box = el('input', {type: 'text', readOnly: true, value: web, onfocus: e => e.target.select()});
    const told = el('span', {class: 'su-help', role: 'status'});
    const address = field('Address', box, {help: () => mode === 'off' ? 'It answers after you turn it on and save.' : `${access()} In Prometheus the target is ${location.host}. The path is its default.`});
    box.after(button('Copy', async () => {
      try { await navigator.clipboard.writeText(web); told.textContent = 'Copied.'; } catch {
        // Browsers offer the clipboard only on HTTPS and localhost.
        box.select();
        told.textContent = document.execCommand?.('copy') ? 'Copied.' : 'Selected. Copy it with the keyboard.';
      }
    }), told);
    box.parentNode.classList.add('su-copy');
    panel(back(home, 'All uploads'), head('Fetched by others', 'Prometheus'), el('p', {class: 'su-help'}, 'Prometheus collects numbers over time. It is not an upload: Prometheus asks the meter whenever it wants the readings.'),
      el('div', {class: 'su-group'}, mode === 'invalid' && note('The stored setting is not valid, so nothing can be read. Choose one.', 'warn'), el('div', {class: 'su-cards', role: 'radiogroup', 'aria-label': 'Who may read the metrics'},
        pick('off', 'Off', 'Nobody can read the metrics.'), pick('on', 'On', 'Who may see the readings may read the metrics too. A login in the browser doesn’t help Prometheus, a metrics token does.'),
        pick('open', 'Open for anyone', 'Everyone who reaches the meter can read channel names, consumption and device health, without a login.')), address),
      mode === 'on' && s.access?.admin && el('div', {class: 'su-group'}, el('h3', {}, 'Login and token'), el('p', {class: 'su-help'}, 'Who may read, and the metrics token, are set under Passwords. The meter doesn’t say whether a token exists.'),
        el('div', {class: 'su-actions'}, link('Open Passwords', '#/setup/passwords'))));
    parts = [address];
  }
  function syslog() {
    const node = plain(tree.syslog) ? tree.syslog : undefined, old = plain(base.syslog) ? base.syslog : undefined;
    const turn = toggle('Send messages to a syslog collector', node, on => again(() => { if (!on) delete tree.syslog; else tree.syslog = old ? structuredClone(old) : {host: '', port: 514}; }), 'Each new line of the message log goes out once, over UDP and unencrypted. Lines can be lost on the way. The log on the meter stays complete.');
    const fields = node ? [field('Address', text(node.host, v => edit(() => { node.host = v.trim(); }), {inputMode: 'decimal', placeholder: '192.168.1.20'}), {error: error('host'), focus: 'host', help: 'The IPv4 address of the collector. Use one in your own network: messages can contain names and addresses.'}),
      field('Port', number(node.port ?? 514, v => edit(() => { if (v === undefined || (v === 514 && old && old.port === undefined)) delete node.port; else node.port = v; }), {whole: true}), {error: error('port'), focus: 'port', help: 'Usually 514.'})] : [];
    panel(back(home, 'All uploads'), head('Message log', 'Syslog'), el('div', {class: 'su-group'}, turn, ...fields));
    parts = fields;
  }
  function proxy() {
    const device = tree.device ??= {}, users = Object.entries(kinds).filter(([kind]) => plain(tree[kind]) && (kind === 'pvoutput' || secure(tree[kind].url))).map(([, k]) => k.name);
    const url = field('Address', text(shown(device.httpsproxy), v => edit(() => typeAddress(doc, 'proxy', v.trim())), {inputMode: 'url', placeholder: 'http://192.168.1.10:8080'}), {error: error('httpsproxy'), focus: 'httpsproxy',
      help: 'A small server in your own network that passes the uploads on with HTTPS, because the meter can’t encrypt by itself. The documentation says how to set one up. Leave it empty if you have none.'}), login = loginNote('proxy', () => device.httpsproxy);
    panel(back(home, 'All uploads'), head('Encryption', 'HTTPS proxy'), el('div', {class: 'su-group'}, url, login, users.length ? note(`Used by ${users.join(' and ')}.`) : null));
    parts = [url, login];
  }

  function build() {
    parts = [];
    if (!at) panel(el('p', {class: 'su-help su-hint'}, 'Choose a service to see and change its settings.'));
    else if (at in others) ({prometheus, syslog, proxy})[at]();
    else if (/^\d+$/.test(sub ?? '') && editable(tree[at])) value(at, Number(sub));
    else uploader(at);
    parts.forEach(p => p.sync?.());
  }
  build();
  view.sync = () => { rows(); parts.forEach(p => p.sync?.()); };
  view.sync();
  return view;
}
