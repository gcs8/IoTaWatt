// Setup / Outputs: the list with its order, and the calculation editor.
import {voltageScale, tags, label} from './phases.js';
import {names} from './setup-phases.js';
import {before, taking, restore, entities, consequence} from './setup-model.js';
import * as script from './script.js';
import {phaseMark} from './setup-inputs.js';
import {fmt, number as num} from './format.js';
import {el, field, text, select, group, note, button, swap} from './setup-ui.js';

const short = {watts: 'W', volts: 'V', amps: 'A', hz: 'Hz', va: 'VA', var: 'VAR', varh: 'VARh', wh: 'Wh', kwh: 'kWh', vah: 'VAh', pf: ''};
export const show = (value, unit = 'Watts') => {
  const u = String(unit).toLowerCase(), n = num(value);
  const digits = u === 'pf' ? 2 : ['amps', 'volts', 'hz'].includes(u) || (n !== null && Math.abs(n) < 10 && n % 1) ? 1 : 0;
  return fmt(n, short[u] ?? unit, digits);
};
const problemsOf = (s, o, unit = o.units) => {
  const {tokens, reason} = script.parse(o.script), {tree} = s.doc;
  return tokens ? script.check(tokens, {inputs: tree.inputs ?? [], integrators: tree.integrators, unit}) : [{level: 'info', text: reason}];
};

// Integrators, simulated solar and energy need the meter's logs, so they have no value here.
export function valueOf(s, o, unit = o.units) {
  const {tokens} = script.parse(o.script), {base} = s.doc;
  if (!tokens || !s.inputs || problemsOf(s, o, unit).some(p => p.level === 'error')) return null;
  return script.evaluate(tokens, unit, script.channels(s.inputs, n => {
    const x = base.inputs?.[n]; // the readings were taken with the stored settings
    return x ? {vt: Number(x.vchan ?? 0), scale: voltageScale(x)} : {vt: 0, scale: 1};
  }));
}

export function outputsView(s, chosen) {
  const {doc} = s, {tree} = doc;
  const at = /^\d+$/.test(chosen ?? '') ? Number(chosen) : undefined;
  const o = tree.outputs?.[at];
  const list = el('ol', {class: 'su-list su-outputs'}), side = el('div', {class: 'su-side'}), title = el('span');
  const add = () => {
    tree.outputs ??= [];
    const taken = taking(tree);
    let i = tree.outputs.length + 1;
    while (taken.has('output_' + i)) i++;
    tree.outputs.push({name: 'Output_' + i, units: 'Watts', script: ''});
    s.touch();
    s.go('#/setup/outputs/' + (tree.outputs.length - 1));
    s.find('Name')?.focus();
  };
  const view = el('div', {class: 'su-split', 'data-open': o ? '' : undefined},
    el('div', {class: 'su-panel'}, el('div', {class: 'su-title'}, el('h3', {}, 'Virtual outputs'), title, button('Add an output', add)), list), side);
  // The meter's own result is shown while the script is unchanged.
  const result = out => {
    const old = before(doc, out);
    return valueOf(s, out) ?? (old && s.same([old.script, old.units], [out.script, out.units]) ? num(s.output(old.name)) : null);
  };

  const move = (i, by) => {
    const all = tree.outputs, open = o;
    [all[i], all[i + by]] = [all[i + by], all[i]];
    s.touch();
    if (open && all.indexOf(open) !== at) s.go('#/setup/outputs/' + all.indexOf(open));
    // If the open output moved, this list has been replaced by a new one.
    const target = s.find((by < 0 ? 'up' : 'down') + (i + by));
    (target?.disabled ? s.find((by < 0 ? 'down' : 'up') + (i + by)) : target)?.focus();
  };
  function rows() {
    const all = tree.outputs ?? [];
    title.textContent = all.length ? `${all.length}` : '';
    const existing = [...list.children];
    all.forEach((out, i) => {
      const row = existing[i] ?? list.appendChild(el('li'));
      const old = before(doc, out), wrong = s.wrong('outputs', i);
      const sign = JSON.stringify([out, old, i, all.length, wrong, tree.inputs?.map(x => x?.name)]);
      if (row.dataset.shown !== sign) {
        row.dataset.shown = sign;
        const {tokens} = script.parse(out.script), changed = !s.same(old ?? null, out);
        const line = tokens ? script.describe(tokens, tree.inputs) || 'Empty' : typeof out.script === 'string' ? out.script : 'Old format';
        swap(row, el('a', {href: '#/setup/outputs/' + i, 'aria-current': out === o ? 'true' : undefined, 'data-k': 'row' + i, 'data-state': wrong ? 'wrong' : changed ? 'changed' : undefined},
          el('b', {}, out.name), el('output'), el('span', {class: 'su-formula'}, line), changed && el('i', {class: 'su-dot'}, old ? 'edited' : 'new')),
        el('div', {class: 'su-order'}, ...[['up', -1, '↑'], ['down', 1, '↓']].map(([name, by, arrow]) =>
          el('button', {type: 'button', 'data-k': name + i, 'aria-label': `Move ${out.name} ${name}`, title: `Move ${name}`, disabled: !all[i + by], onclick: () => move(i, by)}, arrow))));
      }
      const now = row.querySelector('output'), value = show(result(out), out.units);
      if (now.textContent !== value) now.textContent = value;
    });
    existing.slice(all.length).forEach(row => row.remove());
    if (!all.length) list.replaceChildren(el('li', {class: 'su-none'}, 'No outputs yet. An output combines inputs, for example both mains into one total.'));
  }

  let parts = [];
  const back = () => el('a', {class: 'su-back', href: '#/setup/outputs'}, '← All outputs');

  function editor() {
    if (!o) {
      swap(side, el('div', {class: 'su-panel su-hint'}, el('p', {}, tree.outputs?.length ? 'Choose an output to see and change its calculation.' : 'Add an output to start a calculation.')));
      return;
    }
    const old = before(doc, o);
    const edit = change => { change(); s.touch(); };
    const say = match => () => s.problems.find(p => p.page === 'outputs' && tree.outputs[p.at] === o && match.test(p.text) && nameRule.test(p.text) === (match === nameRule))?.text;
    const told = what => old ? entities(doc).filter(e => e.what === what && e.from === old.name).map(consequence).join(' ') : '';
    const name = field('Name', text(o.name, value => edit(() => { o.name = value.trim(); }), {maxLength: 16}), {error: say(nameRule),
      help: () => told('renamed') || 'Up to 16 letters, digits and "_".'});
    const current = script.units.find(u => u.toLowerCase() === String(o.units ?? 'Watts').toLowerCase()) ?? o.units;
    const unit = field('Unit', select([...script.units, ...(script.units.includes(current) ? [] : [current])].map(u => [u, u]), current,
      u => edit(() => { o.units = u.toLowerCase() === String(old?.units).toLowerCase() ? old.units : u; })), {help: () => told('unit') || 'The meter reads this quantity from every input in the calculation.'});
    const value = el('strong'), value2 = el('span');
    const live = el('div', {class: 'su-live'}, el('small', {}, 'Result now'), value, value2);
    live.sync = () => {
      const now = result(o), log = !problemsOf(s, o).some(p => p.level === 'error') && script.parse(o.script).tokens?.some(t => t.type === 'integrator' || t.type === 'virtual');
      value.textContent = show(now, o.units);
      value2.textContent = now !== null ? 'from the current readings' : log ? 'known after saving, it needs the meter’s logs' : '';
    };
    const heading = el('h3');
    heading.sync = () => { heading.textContent = o.name || 'No name'; };
    const calculation = el('div', {class: 'su-group'});
    const undo = old && button('Undo changes here', () => { restore(o, old); s.touch(); editor(); view.sync(); });
    if (undo) undo.sync = () => { undo.hidden = s.same(o, old); };
    swap(side, el('div', {class: 'su-panel su-editor'}, back(), el('div', {class: 'su-head'}, el('div', {}, el('small', {}, 'Virtual output'), heading), live),
      el('div', {class: 'su-pair'}, name, unit), calculation,
      el('div', {class: 'su-actions su-end'}, undo, button('Remove', () => {
        if (!confirm(`Remove ${o.name}?`)) return;
        tree.outputs.splice(tree.outputs.indexOf(o), 1);
        s.touch();
        s.go('#/setup/outputs');
      }, {class: 'su-danger'}))));
    parts = [live, heading, name, unit, ...(undo ? [undo] : []), ...calculator(s, o, calculation, edit, editor)];
    parts.forEach(p => p.sync());
  }

  editor();
  view.sync = () => { rows(); parts.forEach(p => p.sync()); };
  view.sync();
  return view;
}
// The calculation editor for anything with a script: outputs and the values an
// uploader sends. edit(change) applies a change, redraw() builds the editor
// again, unit is for values whose unit is not their own. Returns parts to sync().
export function calculator(s, o, box, edit, redraw, unit) {
  const {tree} = s.doc;
  const parsed = script.parse(o.script);
  if (!parsed.tokens) {
    swap(box, el('h3', {}, 'Calculation'), note(`This script is kept exactly as it is, because the editor can’t show it. ${parsed.reason}`),
      el('pre', {tabIndex: 0}, typeof o.script === 'string' ? o.script : JSON.stringify(o.script)),
      button('Replace it with a new calculation', () => { if (confirm('Replace this script? Undo brings it back until you save.')) { edit(() => { o.script = ''; }); redraw(); } }));
    return [];
  }
  let state = {tokens: parsed.tokens, at: parsed.tokens.length};
  const expr = el('div', {class: 'su-expr', tabIndex: 0, role: 'textbox', 'aria-label': 'Calculation', 'aria-describedby': 'su-reads su-keys', 'data-k': 'expr'});
  const raw = el('input', {type: 'text', id: 'su-raw', spellcheck: false, autocomplete: 'off', autocapitalize: 'off', maxLength: 1024, 'data-k': 'raw'});
  const reads = el('p', {class: 'su-help'}), wrong = el('ul', {class: 'su-problems'});
  const spoken = el('div', {id: 'su-reads', class: 'su-reads', role: 'status'}, reads, wrong);
  const labels = names(tree.device);

  function draw(focus) {
    const bad = new Map(problemsOf(s, o, unit).filter(p => p.level === 'error').map(p => [p.at, p.text]));
    const caret = el('i', {class: 'su-caret'}), chips = state.tokens.map((t, i) => el('span', {class: 'su-chip', 'data-type': t.type, 'data-wrong': bad.has(i) ? '' : undefined, title: bad.get(i) ?? (t.type === 'input' ? t.raw : null),
      onclick: e => { e.stopPropagation(); state = {...state, at: i + 1}; draw(true); }}, script.text(t, tree.inputs), t.type === 'input' && el('small', {}, t.raw)));
    chips.splice(state.at, 0, caret);
    expr.replaceChildren(...chips);
    if (!state.tokens.length) expr.append(el('span', {class: 'su-ghost'}, 'Pick an input or type a number'));
    if (focus) expr.focus({preventScroll: true});
  }
  const change = next => {
    if (!next) return;
    const moved = next.tokens === state.tokens;
    state = next;
    if (!moved) edit(() => { o.script = script.print(state.tokens); });
    raw.value = o.script;
    raw.removeAttribute('aria-invalid');
    // Someone who works with the buttons or the list stays there.
    draw(!box.querySelector('.su-tools').contains(document.activeElement));
  };
  const press = stroke => change(script.press(state, stroke));
  expr.onclick = () => { state = {...state, at: state.tokens.length}; draw(true); };
  const named = {Backspace: 'back', Delete: 'delete', ArrowLeft: 'left', ArrowRight: 'right', Home: 'home', End: 'end', x: '*', X: '*', '×': '*', '÷': '/', ',': '.', '@': 'find'};
  expr.onkeydown = e => {
    if (e.ctrlKey || e.metaKey || e.altKey) return;
    const stroke = named[e.key] ?? e.key;
    if (stroke === 'find') { e.preventDefault(); return search.focus(); }
    const next = script.press(state, stroke);
    if (next && (e.key.length === 1 || named[e.key])) { e.preventDefault(); change(next); }
  };
  raw.oninput = () => {
    const typed = raw.value.replace(/\s+/g, ''), next = script.parse(typed);
    raw.setAttribute('aria-invalid', String(!next.tokens));
    if (!next.tokens) { state = {tokens: [], at: 0}; edit(() => { o.script = typed; }); return; }
    state = {tokens: next.tokens, at: next.tokens.length};
    edit(() => { o.script = typed; });
    draw();
  };
  raw.value = o.script;

  const names_ = {clear: ['C', 'Clear all'], back: ['⌫', 'Delete the last part'], sign: ['±', 'Change the sign of the number'], left: ['←', 'Move the cursor left'], right: ['→', 'Move the cursor right']};
  const keys = [...'clear back ( ) / 7 8 9 * | 4 5 6 - < 1 2 3 + > 0 . sign left right'.split(' ')].map(sign => {
    const [face, spoken] = names_[sign] ?? [script.symbols[sign] ?? sign, {'/': 'divided by', '*': 'times', '-': 'minus', '+': 'plus', '|': 'abs: absolute value', '<': 'min: the smaller of two', '>': 'max: the larger of two', '(': 'open parenthesis', ')': 'close parenthesis'}[sign]];
    // Keep the cursor in the calculation, so keys and keyboard mix freely.
    return el('button', {type: 'button', 'aria-label': spoken, title: spoken, 'data-pad': /^\d|\.$/.test(sign) ? 'digit' : names_[sign] ? sign : 'op', onmousedown: e => e.preventDefault(), onclick: () => press(sign)}, face);
  });
  const search = el('input', {type: 'search', placeholder: 'Find an input', 'aria-label': 'Find an input', oninput: () => filter(), onkeydown: e => {
    const act = {Enter: () => picks.querySelector('li:not([hidden]) button')?.click(), Escape: () => expr.focus()}[e.key];
    if (!act) return;
    e.preventDefault();
    act();
    search.value = '';
    filter();
  }});
  const live = [];
  const pick = (part, name, ...more) => el('li', {'data-name': `${name} ${part.raw}`.toLowerCase()}, el('button', {type: 'button', onmousedown: e => e.preventDefault(), onclick: () => change(script.insert(state, part))}, ...more));
  // Long names break after "_", not inside a word.
  const breakable = name => name.split(/(?<=_)/).flatMap(part => [part, el('wbr')]);
  const picks = el('ul', {class: 'su-picks'},
    ...(tree.inputs ?? []).flatMap((x, i) => {
      if (!x) return [];
      const now = el('output');
      live.push({sync: () => { const v = s.live(i)?.value; now.textContent = fmt(v ?? null, x.type === 'VT' ? 'V' : 'W', x.type === 'VT' ? 1 : 0); }});
      return pick(script.make.input(i), x.name, el('small', {}, '@' + i), el('span', {}, ...breakable(x.name)), phaseMark(tree, x), now);
    }),
    ...(Array.isArray(tree.integrators) ? tree.integrators : []).filter(i => i?.name).flatMap(i => [['', 'net'], ['+', 'positive'], ['-', 'negative']].map(([method, word]) =>
      pick(script.make.integrator(i.name, method), i.name, el('small', {}, 'Σ'), el('span', {}, `${i.name} ${word}`), el('span'), el('output')))));
  const filter = () => { for (const row of picks.children) row.hidden = !row.dataset.name.includes(search.value.trim().toLowerCase()); };

  swap(box, el('h3', {}, 'Calculation'), expr, spoken,
    el('div', {class: 'su-tools'}, el('div', {class: 'su-keypad', role: 'group', 'aria-label': 'Keypad'}, ...keys), el('div', {class: 'su-palette'}, search, picks)),
    el('p', {id: 'su-keys', class: 'su-help'}, 'The keyboard works too: digits, + − * / ( ), | for abs, < for min, > for max, @ to find an input.'),
    el('div', {class: 'su-field'}, el('label', {htmlFor: 'su-raw'}, 'Script as stored'), el('div', {}, raw)));
  draw();
  let shown;
  return [...live, {sync: () => {
    const found = problemsOf(s, o, unit), sign = JSON.stringify([found, o.script, tree.inputs?.map(x => x?.name), labels]);
    if (sign === shown) return;
    shown = sign;
    const {tokens} = script.parse(o.script);
    reads.textContent = tokens?.length ? `= ${script.describe(tokens, tree.inputs)}` : '';
    wrong.replaceChildren(...found.map(p => el('li', {'data-level': p.level}, p.text)));
    expr.setAttribute('aria-invalid', String(found.some(p => p.level === 'error')));
    if (document.activeElement !== expr) draw();
  }}];
}
const nameRule = /name|letter|characters/i;
