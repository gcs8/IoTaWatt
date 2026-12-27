// Setup / Integrators: energy in and out counted separately, each with a log of
// its own. The rules are in setup-integrators-model.js.
import {exclusive, get} from './api.js';
import {blocked} from './tools-install.js';
import {send} from '../../recovery/steadfast-api.v1.js';
import {watch, judge, names} from './integrators.js';
import {editable, memory, stored, references, mixed, mixedText, add, remove, nameTrouble, rename, undo, loss, again, oneWay} from './setup-integrators-model.js';
import {calculator, valueOf, show} from './setup-outputs.js';
import * as script from './script.js';
import {duration} from './format.js';
import {el, field, text, group, note, button, link, swap} from './setup-ui.js';

const home = '#/setup/integrators';
// One reader per visit to Setup. A save starts a new base, and the meter needs a moment.
const readers = new WeakMap();
// Restarts by name: what is on its way, and how the last one ended. A page that is
// drawn again, or left and opened again, must know it.
const restarts = new Map();
function states(s, changed) {
  let r = readers.get(s);
  if (!r) readers.set(s, r = {watch: watch(get), base: s.doc?.base});
  if (r.base !== s.doc?.base) { r.base = s.doc?.base; r.watch.changed(); }
  r.watch.read().then(news => { if (news) changed?.(); });
  return r.watch;
}
const listed = row => row.behind > 90 && row.state !== 'Up to date' ? `${row.state}, ${duration(row.behind)} ${['Stuck', 'Waiting'].includes(row.state) ? 'behind' : 'to go'}` : row.state;

// Rows for a reader who may not see the configuration.
export const integratorStates = s => states(s).list();
export const integratorRows = rows => (rows ?? []).map(row => el('li', {}, el('b', {}, row.name), el('span'), el('output', {'data-level': row.level}, listed(row))));

// The energy PVOutput gets from an integrator is wrong, see mixed().
export function energyNote(kind, node) {
  const line = note(mixedText, 'warn');
  line.sync = () => { line.hidden = !mixed(kind, node); };
  return line;
}

export function integratorsView(s, chosen) {
  const {doc} = s, {tree} = doc;
  memory(doc);
  const at = /^\d+$/.test(chosen ?? '') ? Number(chosen) : undefined, fits = editable(tree), o = fits ? tree.integrators?.[at] : undefined;
  const list = el('ul', {class: 'su-list su-uploads'}), side = el('div', {class: 'su-side'}), count = el('span');
  const view = el('div', {class: 'su-split', 'data-open': o ? '' : undefined},
    el('div', {class: 'su-panel'}, el('div', {class: 'su-title'}, el('h3', {}, 'Integrators'), count, fits && button('Add an integrator', () => {
      const node = add(doc);
      s.touch();
      s.go(`${home}/${tree.integrators.indexOf(node)}`);
      s.find('Name')?.focus();
    })), list), side);
  const reader = () => states(s, () => { if (view.isConnected) view.sync(); });
  const live = node => { const old = stored(doc, node); return old && reader().list(names(doc.base))?.find(row => row.name === old.name); };
  const summary = node => {
    if (!stored(doc, node)) return {state: 'New', level: undefined};
    const row = live(node), seen = reader().list();
    return row ? {...row, state: listed(row)} : {state: seen === null ? 'Not reported' : '…', level: undefined};
  };
  const formula = node => { const {tokens} = script.parse(node.script); return tokens ? script.describe(tokens, tree.inputs) || 'Empty' : String(node.script ?? 'Old format'); };

  function rows() {
    const all = fits ? tree.integrators ?? [] : [], have = [...list.children];
    count.textContent = all.length ? String(all.length) : '';
    all.forEach((node, i) => {
      const row = have[i] ?? list.appendChild(el('li')), {state, level} = summary(node), wrong = s.wrong('integrators', i), old = stored(doc, node);
      const sign = JSON.stringify([node, old, state, level, wrong, formula(node)]);
      if (row.dataset.shown === sign) return;
      row.dataset.shown = sign;
      swap(row, el('a', {href: `${home}/${i}`, 'aria-current': node === o ? 'true' : undefined, 'data-k': 'row' + i, 'data-state': wrong ? 'wrong' : undefined},
        el('b', {}, node.name || 'No name'), el('output', {'data-level': level}, state), el('span', {class: 'su-formula'}, formula(node)), !s.same(old ?? null, node) && el('i', {class: 'su-dot'}, old ? 'edited' : 'new')));
    });
    have.slice(all.length).forEach(row => row.remove());
    if (!all.length) list.replaceChildren(el('li', {class: 'su-none'}, fits ? 'No integrators yet.' : 'The integrators are stored in a form this page doesn’t know. They are kept exactly as they are.'));
  }

  // ---- The editor ----

  let parts = [];
  const edit = change => { change(); s.touch(); };
  const build = () => { editor(); view.sync(); };
  const users = name => el('ul', {class: 'su-users'}, ...references(tree, name).map(({page, at: i, sub, what, name: user, node}) =>
    el('li', {}, link(`${what} · ${user === '' ? 'no name' : user}`, ['#/setup', page, i, sub].filter(x => x !== undefined).join('/')), mixed(i, node) && note(mixedText, 'warn'))));

  function naming(old) {
    if (!old) {
      return field('Name', text(o.name, value => edit(() => rename(doc, o, value.trim())), {maxLength: 16}), {error: () => nameTrouble(doc, o), help: 'Up to 16 letters, digits and "_". Choose it well: a new name later costs the log.'});
    }
    const box = el('div', {class: 'su-field'}, el('span', {}, 'Name'), el('div', {class: 'su-secret'}, el('span', {class: 'su-set'}, o.name === old.name ? o.name : `${o.name}, was ${old.name}`), button('Rename', open)));
    function open() {
      let wish = o.name;
      const input = text(o.name, value => { wish = value.trim(); line.sync(); }, {maxLength: 16}), line = field('New name', input, {error: () => wish === o.name ? '' : nameTrouble(doc, o, wish)});
      const affected = references(tree, o.name).length;
      const form = el('form', {class: 'su-ask', noValidate: true, onsubmit: e => {
        e.preventDefault();
        if (wish === o.name) return close();
        if (nameTrouble(doc, o, wish)) return input.focus();
        edit(() => rename(doc, o, wish));
        close();
      }}, line, note(`A new name starts a new log. ${loss(old.name)} ${again}`, 'warn'),
      affected ? el('div', {}, el('p', {class: 'su-help'}, 'These use it and get the new name with it:'), users(o.name)) : el('p', {class: 'su-help'}, 'Nothing uses it.'),
      el('div', {class: 'su-actions'}, el('button', {type: 'submit', class: 'su-primary'}, 'Use the new name'), button('Keep the name', () => close())));
      const close = () => { build(); s.find('Rename')?.focus(); };
      box.replaceWith(form);
      line.sync();
      input.select();
      input.focus();
    }
    return box;
  }

  // Only for one that is stuck. The meter would also do it to one that is well
  // again, and refuses it without an admin password.
  function restart(old) {
    const box = el('section', {class: 'su-group', hidden: true}), said = el('p', {class: 'su-note', role: 'status', hidden: true});
    const go = button('Restart this integrator', async () => {
      if (blocked() || restarts.get(old.name)?.busy || !confirm(`Restart “${old.name}”?\n\nIts totals start again. The old log is kept as a copy on the card, but no page reads that copy. ${again}`) || blocked()) return; // another tab can have started one meanwhile
      const tell = (line, level, busy = false) => restarts.set(old.name, {line, level, busy, at: Date.now()});
      tell('Asking the meter…', 'info', true);
      box.sync();
      try {
        await exclusive(async () => {
          // It may have recovered since this page last asked.
          const now = judge(JSON.parse((await send('/status?integrations')).text))?.find(row => row.name === old.name);
          if (!now?.stuck) throw Object.assign(new Error('recovered'), {kind: 'recovered'});
          await send('/command?resetintegration=' + encodeURIComponent(old.name));
        });
        tell('It starts again. The old log is kept in /iotawatt/integrations on the card.', 'info');
      } catch (error) {
        tell(error.kind === 'recovered' ? 'Nothing was changed. The meter does not report this integrator as stuck any more.'
          : error.status === 409 ? 'Nothing was changed. The meter is not ready for it, or it is already building a new log. Wait and look again.'
            : error.status === 423 || error.status === 401 ? 'Nothing was changed. The meter wants the admin login for this.'
              : error.status === 404 ? 'The meter does not know this integrator. Load the page again.'
                : error.status === 500 ? 'The copy of the old log failed. Check the card and the message log before you try again.'
                  : error.status ? `Nothing was changed. The meter said: ${error.message}` : 'The meter did not answer. It may have started all the same, so look at the state above before you try again.', 'warn');
      }
      readers.get(s)?.watch.changed();
      if (view.isConnected) view.sync();
    }, {class: 'su-danger'});
    const why = el('p', {class: 'su-help'}, 'The meter does this only if it has an admin password. ', link('Set one under Passwords', '#/setup/passwords'), '.');
    box.append(el('h3', {}, 'If it stays like this'), el('p', {class: 'su-help'}, 'First check the card: other logs in trouble mean the card is at fault. If only this one is stuck, restart it. ', el('b', {}, 'Its totals start again.')), said, el('div', {class: 'su-actions'}, go), why);
    box.sync = () => {
      const row = live(o), open = s.access?.admin === false;
      // Well again: leave the last word for a minute.
      if (row?.level === 'ok' && !restarts.get(old.name)?.busy && Date.now() - restarts.get(old.name)?.at > 60000) restarts.delete(old.name);
      const last = restarts.get(old.name), line = last?.line ?? '';
      if (said.textContent !== line) said.textContent = line;
      said.dataset.level = last?.level ?? '';
      said.hidden = !line;
      box.hidden = !row?.stuck && !last;
      go.hidden = !row?.stuck && !last?.busy;
      go.disabled = Boolean(last?.busy) || open;
      why.hidden = !open || !row?.stuck;
    };
    return box;
  }

  function editor() {
    parts = [];
    if (!o) {
      swap(side, el('div', {class: 'su-panel su-hint'}, el('p', {}, 'An integrator adds up energy that flows in and energy that flows out, each on its own. You need one where a clamp measures both ways, for example at the mains with solar. Then make two outputs from it: its positive part is what you import, its negative part what you export.')));
      return;
    }
    const old = stored(doc, o);
    const state = el('div', {class: 'su-state'}), what = el('strong'), since = el('span'), why = el('p');
    state.append(what, since, why);
    state.sync = () => {
      const {state: word, level, note: reason, since: first} = summary(o);
      if (what.textContent !== word) what.textContent = word;
      what.dataset.level = level ?? '';
      since.textContent = first ? `totals since ${new Date(first * 1000).toLocaleDateString([], {dateStyle: 'medium'})}` : '';
      why.textContent = old ? reason ?? '' : 'It starts after you save.';
      why.hidden = !why.textContent;
    };
    const heading = el('h3');
    heading.sync = () => { heading.textContent = o.name || 'No name'; };
    const now = el('p', {class: 'su-says'});
    now.sync = () => {
      const w = valueOf(s, o, 'Watts');
      now.textContent = w === null ? 'No result at the moment.' : `Now ${show(Math.abs(w))}, counted as ${w < 0 ? 'negative: energy that flows out' : 'positive: energy that flows in'}.`;
    };
    const single = note('No input here allows negative readings, so there is only one direction to count. If the clamp measures both ways, turn on “Allow negative readings” for it.');
    single.sync = () => { single.hidden = !oneWay(tree, o.script); };
    const box = el('div', {class: 'su-group'});
    // The same calculator, without the integrators: one can't use another.
    const inner = Object.create(s, {doc: {value: {...doc, tree: {...tree, integrators: false}}}});
    const used = references(tree, o.name).length;
    const undoing = old && button('Undo changes here', () => { edit(() => undo(doc, o)); build(); });
    if (undoing) undoing.sync = () => { undoing.hidden = s.same(o, old); };
    const name = naming(old), stuck = old && restart(old);
    swap(side, el('div', {class: 'su-panel su-editor'}, el('a', {class: 'su-back', href: home}, '← All integrators'),
      el('div', {class: 'su-head'}, el('div', {}, el('small', {}, 'Integrator'), heading), state), stuck, el('div', {class: 'su-group'}, name), box,
      el('div', {class: 'su-group'}, now, single),
      group('Used by', used ? users(o.name) : el('p', {class: 'su-help'}, 'Nothing yet. After you save it, make an output with its positive part and one with its negative part, in Wh.')),
      el('div', {class: 'su-actions su-end'}, undoing, button('Remove', () => {
        const by = references(tree, o.name).map(x => `– ${x.what} · ${x.name}`);
        if (!confirm(`Remove “${o.name}”?${old ? ` ${loss(old.name)}` : ''}${by.length ? `\n\nThese use it. Change or remove them too, or you can’t save:\n${by.join('\n')}` : ''}`)) return;
        edit(() => remove(doc, o));
        s.go(home);
      }, {class: 'su-danger'}))));
    parts = [state, heading, now, single, ...(name.sync ? [name] : []), ...(stuck ? [stuck] : []), ...(undoing ? [undoing] : []), ...calculator(inner, o, box, edit, build, 'Watts')];
  }

  editor();
  view.sync = () => { rows(); parts.forEach(p => p.sync()); };
  view.sync();
  return view;
}
