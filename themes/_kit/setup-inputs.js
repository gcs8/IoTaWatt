// Setup / Inputs: the channel list and the editor for one CT or voltage input.
import {refs as places, tags, tag, label, infer} from './phases.js';
import {wiring, explain, direct, names, degrees} from './setup-phases.js';
import {CHANNELS, roles, models, model, useModel, setTurns, addInput, changeType, calibration, users, vts, vtOf, put, set, restore, preview, entities, consequence} from './setup-model.js';
import {fmt} from './format.js';
import {calibrator, turnsWarning} from './setup-calibrate.js';
import {stray} from './setup-device.js';
import {el, link, field, text, number, select, toggle, group, note, button, swap, phase} from './setup-ui.js';

const unit = x => x?.type === 'VT' ? 'V' : 'W';
const digits = x => x?.type === 'VT' ? 1 : 0;
export const phaseOf = (tree, x) => x.type === 'VT' ? (tree.device?.service === 'single' ? 'A' : tag(x) ?? 'unknown') : infer(tree.device?.service, x, vtOf(tree, x));
export function phaseMark(tree, x) {
  const svc = tree.device?.service;
  if (!svc) return el('span');
  const found = phaseOf(tree, x), known = tags(svc).includes(found);
  return phase(known && found, known ? label(found, names(tree.device)) : 'Unknown', known && x.type === 'CT' && svc !== 'single' ? (tag(x) ? 'set' : 'auto') : null);
}

export function inputsView(s, chosen) {
  const {tree, base} = s.doc;
  const n = /^\d+$/.test(chosen ?? '') && Number(chosen) < CHANNELS ? Number(chosen) : undefined;
  const list = el('ol', {class: 'su-list su-inputs'}), side = el('div', {class: 'su-side'});
  const count = tree.inputs?.filter(Boolean).length ?? 0;
  const view = el('div', {class: 'su-split', 'data-open': n === undefined && chosen !== 'burden' ? undefined : ''},
    el('div', {class: 'su-panel'}, el('div', {class: 'su-title'}, el('h3', {}, 'Inputs'), el('span', {}, `${count} of ${CHANNELS} in use`), el('a', {href: '#/setup/inputs/burden', 'aria-current': chosen === 'burden' ? 'true' : undefined}, 'Burden resistors')), list), side);
  const burden = i => s.burdens[i], assumed = i => i < s.known ? '' : ' (assumed, the meter has no value)';

  const rows = Array.from({length: CHANNELS}, (_, i) => {
    const row = el('li');
    list.append(row);
    let shown;
    return () => {
      const x = tree.inputs?.[i], live = s.live(i);
      const sign = JSON.stringify([x, base.inputs?.[i], tree.device?.service, tree.device?.phase_labels, x && phaseOf(tree, x), s.wrong('inputs', i)]);
      if (sign !== shown) {
        shown = sign;
        const changed = !s.same(x ?? null, base.inputs?.[i] ?? null);
        swap(row, el('a', {href: '#/setup/inputs/' + i, 'aria-current': i === n ? 'true' : undefined, 'data-k': 'row' + i, 'data-state': s.wrong('inputs', i) ? 'wrong' : changed ? 'changed' : undefined},
          el('span', {class: 'su-ch'}, String(i)),
          x ? el('b', {}, x.name) : el('span', {class: 'su-empty'}, 'Not set up'),
          x && el('span', {class: 'su-kind'}, `${x.type} · ${x.model}${x.double ? ' · ×2' : ''}${x.reverse ? ' · reversed' : ''}`),
          x ? phaseMark(tree, x) : el('span'),
          el('span', {class: 'su-role'}, x?.type === 'CT' ? roles[x.role ?? 'circuit']?.split(' (')[0] ?? x.role : x ? 'Voltage' : ''),
          el('output', {}), changed && el('i', {class: 'su-dot', title: 'Not saved yet'}, 'edited')));
      }
      const now = row.querySelector('output'), value = x ? live?.fault ? 'Fault' : fmt(live?.value ?? null, unit(x), digits(x)) : '';
      if (now.textContent !== value) now.textContent = value;
    };
  });

  let parts = [];
  const edit = change => { change(); s.touch(); };
  const again = change => { change(); editor(); s.touch(); };

  function empty() {
    const fits = burden(n) > 0;
    const add = type => again(() => {
      const x = addInput(tree, n, type, burden(n));
      const first = models(s.tables, type, burden(n)).find(m => m.model !== 'generic');
      if (type === 'VT' && first) useModel(x, s.tables.VT.find(m => m.model === base.inputs?.[0]?.model) ?? first, 0);
    });
    swap(side, el('div', {class: 'su-panel'}, back(), group(`Input ${n} is free`,
      el('p', {}, fits ? `It has a ${burden(n)} Ω burden${assumed(n)}, so it takes a CT with a current output.` : 'It has no burden resistor, so it takes a voltage input or a CT with a voltage output.'),
      el('div', {class: 'su-actions'}, base.inputs?.[n] && button(`Put ${base.inputs[n].name} back`, () => again(() => {
        restore(s.doc.slots[n], base.inputs[n]);
        tree.inputs[n] = s.doc.slots[n];
      })), button('Add a CT', () => add('CT')), button('Add a voltage input', () => add('VT'))),
      fits && note('A voltage input needs an input without a burden resistor. Check the board and the burden setting first.'))));
    parts = [];
  }
  const back = () => el('a', {class: 'su-back', href: '#/setup/inputs'}, '← All inputs');

  function sensor(x, old, burdened) {
    const known = model(s.tables, x), list = models(s.tables, x.type, burdened);
    const options = [['generic', 'Generic: enter the values'], ...list.filter(m => m.model !== 'generic').map(m => [m.model, m.mfg ? `${m.model} · ${m.mfg}` : m.model])];
    if (!options.some(([id]) => id === x.model)) options.unshift([x.model, `${x.model} · ${known ? 'does not fit this input' : 'not in the model list'}`]);
    const pick = field('Model', select(options, x.model, id => again(() => {
      if (id === old?.model) for (const sign of ['model', 'turns', 'cal', 'phase']) set(x, sign, old[sign]);
      else useModel(x, id === 'generic' ? undefined : s.tables[x.type].find(m => m.model === id), burdened);
    })));
    const free = x.model === 'generic' || !known, turns = x.type === 'CT' && burdened > 0;
    const values = [];
    if (turns && free) values.push(field('Turns', number(x.turns, value => edit(() => setTurns(x, value, burdened, old)), {whole: true}), {help: 'Turns ratio, for example 2000 for a 100 A : 50 mA CT. The meter takes whole numbers up to 65535.', error: wrong(/turns/)}));
    if (!turns) values.push(field(x.type === 'VT' ? 'Calibration' : 'Amps per volt', number(x.cal, value => edit(() => put(x, old, 'cal', value))), {error: wrong(/calibration/), help: () => {
      const listed = model(s.tables, x)?.cal;
      return x.type === 'VT' ? `A higher value gives a higher voltage.${listed ? ` The model list says ${listed}.` : ''}` : 'Full-scale amps divided by output volts.';
    }}));
    if (free) values.push(field('Sensor phase, degrees', number(x.phase, value => edit(() => put(x, old, 'phase', value))), {help: 'Phase lead of the sensor itself, from its data sheet. This is not the service phase.', error: wrong(/sensor phase/i)}));
    const summary = el('p', {class: 'su-help'});
    summary.sync = () => {
      const cal = calibration(x, burdened);
      summary.textContent = turns ? `${fmt(x.turns)} turns with the ${burdened} Ω burden${assumed(x.channel)}: ${fmt(cal, 'A', cal < 100 ? 1 : 0)} per volt.` : '';
      const slip = turnsWarning(x, burdened);
      if (slip) summary.textContent = slip;
      summary.className = slip ? 'su-error' : 'su-help';
      summary.hidden = !turns || !Number.isFinite(cal);
    };
    return [pick, ...values, summary];
  }
  const wrong = match => () => s.problems.find(p => p.page === 'inputs' && p.at === n && match.test(p.text))?.text;

  // Phase, voltage reference and what they do to the measurement.
  function measured(x, old) {
    const svc = tree.device?.service, own = names(tree.device);
    const others = vts(tree), reference = Number(x.vchan ?? 0);
    const refs = others.map(v => [String(v.channel), `${v.name} · input ${v.channel}${svc && svc !== 'single' ? ` · ${tag(v) ? label(tag(v), own) : 'phase unknown'}` : ''}`]);
    if (!others.some(v => v.channel === reference)) refs.unshift([String(reference), `Input ${reference} is not a voltage input`]);
    const items = [];
    if (svc && svc !== 'single') {
      const auto = infer(svc, {...x, phase_tag: undefined}, vtOf(tree, x));
      const known = tags(svc).includes(auto);
      const spans = t => t.length === 2 ? `${label(t, own)} (${svc === 'split' ? '240 V load' : 'between two lines'})` : label(t, own);
      const options = [['', `Automatic: ${known ? label(auto, own) : 'unknown'}`], ...tags(svc).map(t => [t, spans(t)])];
      if (tag(x) && !tags(svc).includes(tag(x))) options.push([tag(x), `${tag(x)} (not on this service)`]);
      items.push(field('Phase it measures', select(options, tag(x) ?? '', t => again(() => put(x, old, 'phase_tag', t || undefined))), {error: wrong(/does not exist/), help: () => {
        const now = infer(svc, {...x, phase_tag: undefined}, vtOf(tree, x)), fits = tags(svc).includes(now);
        return !tag(x) ? 'Follows from the voltage reference and the settings below.'
          : `You set ${label(tag(x), own)}. From the settings alone it would be ${fits ? label(now, own) : 'unknown'}.`;
      }}));
    }
    items.push(field('Voltage reference', select(refs, String(reference), v => again(() => put(x, old, 'vchan', Number(v)))), {error: wrong(/reference/), help: refs.length > 1 ? undefined : 'The only voltage input of this meter.'}));
    const says = el('p', {class: 'su-says'}), advice = el('div', {class: 'su-actions'});
    let shown;
    says.sync = () => {
      const vt = vtOf(tree, x), w = wiring(svc, x, vt), line = explain(svc, x, vt, own);
      const turn = w.line && !w.both && w.flipped && !w.assist && svc === 'split', straight = (w.settings || turn) && direct(svc, x, others);
      const sign = JSON.stringify([line, w, straight?.channel, turn]);
      if (sign === shown) return;
      shown = sign;
      says.textContent = line;
      says.dataset.level = w.settings || (svc && !tags(svc).includes(w.resolved)) ? 'warn' : 'ok';
      const use = values => again(() => { for (const [name, value] of Object.entries(values)) put(x, old, name, value); });
      const actions = [];
      if (straight) actions.push(button(`Use ${straight.name}, which is on ${label(tag(x), own)}`, () => use({vchan: straight.channel, ...wiring(svc, {...x, vchan: straight.channel}, straight).settings})));
      if (w.settings) {
        const {vphase, vmult, double} = w.settings;
        const what = [vphase !== w.shift && `set the shift to ${degrees(vphase)}`, double !== Boolean(x.double) && `turn Double ${double ? 'on' : 'off'}`,
          vmult !== Number(x.vmult ?? 1) && `set the multiplier to ${vmult}`].filter(Boolean).join(' and ');
        if (Math.abs(vphase) <= s.can.turn) actions.push(button(what[0].toUpperCase() + what.slice(1), () => use(w.settings)));
        else actions.push(note(`It would need a ${degrees(vphase)} shift, which this firmware ignores beyond ±90°.`, 'warn'));
      }
      if (w.both) actions.push(button('Turn on Double', () => use({double: true})));
      if (svc === 'split' && w.settings && w.resolved.length === 1 && Math.abs(Math.abs(w.scale) - 2) < 0.02) actions.push(button(`Set the phase to ${label('AB', own)}`, () => use({phase_tag: 'AB'})));
      if (turn) {
        actions.push(el('p', {class: 'su-help'}, 'If the arrow on the clamp points to the load, pick one of these. The reading changes its sign.'),
          ...(s.can.turn >= 180 ? [button('Use a 180° shift', () => use({vphase: 180}))] : []), button('Turn on Reverse', () => use({reverse: true})));
      }
      swap(advice, ...actions);
    };
    const expert = el('details', {class: 'su-more', open: Boolean(s.expert), ontoggle: e => { s.expert = e.target.open; }}, el('summary', {}, 'Shift and multiplier'),
      field('Shift, degrees', number(x.vphase, value => edit(() => put(x, old, 'vphase', value))), {help: 'Turns the voltage reference: 180 for the other leg, 120 or 240 for another phase.', error: wrong(/shift/)}),
      field('Voltage multiplier', number(x.vmult, value => edit(() => put(x, old, 'vmult', value))), {help: '1.732 for a line-to-line load on a wye service. Usually 1.', error: wrong(/multiplier/)}));
    return [...items, says, advice, expert];
  }

  function reading(x, old) {
    const big = el('strong'), more = el('span'), next = el('p', {class: 'su-next'});
    const node = el('div', {class: 'su-live'}, el('small', {}, 'Reading now'), big, more, next);
    node.sync = () => {
      const live = s.live(n), stored = base.inputs?.[n];
      big.textContent = live?.fault ? 'Sampling fault' : fmt(live?.value ?? null, unit(stored ?? x), digits(stored ?? x));
      more.textContent = !live || live.fault ? stored ? 'Waiting for the meter' : 'Not measured yet' : live.vt ? fmt(live.hz, 'Hz', 1) : [fmt(live.amps, 'A', 1), live.pf && `PF ${fmt(live.pf, '', 2)}`].filter(Boolean).join(' · ');
      const changed = stored && !s.same(stored, x), p = changed && preview(tree, stored, x, burden(n), live?.value);
      const text = !p ? '' : p.reason ? `After saving: ${p.reason.toLowerCase()}.` : `After saving about ${fmt(p.value, unit(x), digits(x))}${p.sign ? '. It can be negative, the meter hides the sign until then' : ''}`;
      next.textContent = Math.round(p?.value * 10) === Math.round(live?.value * 10) && !p?.sign ? '' : text;
      next.hidden = !next.textContent;
    };
    return node;
  }

  function editor() {
    if (chosen === 'burden') {
      const values = s.burdens.flatMap((value, i) => [
        el('dt', {}, `Input ${i} · ${tree.inputs?.[i]?.name || 'Not set up'}`),
        el('dd', {}, `${value} Ω${i < s.known ? '' : ' (assumed)'}`)]);
      swap(side, el('div', {class: 'su-panel su-editor'}, back(), group('Burden resistors',
        el('p', {}, 'These resistors turn the current from a CT into a voltage the meter can measure.'),
        el('p', {}, 'To change a value, open the ', link('built-in UI', '/?ui=classic'), ' and choose Burden resistors.'),
        el('dl', {}, ...values))));
      return;
    }
    if (n === undefined) {
      swap(side, el('div', {class: 'su-panel su-hint'}, el('p', {}, 'Choose an input to see and change its settings.')));
      parts = [];
      return;
    }
    const x = tree.inputs?.[n];
    if (!x) return empty();
    const old = base.inputs?.[n]?.type === x.type ? base.inputs[n] : undefined, stored = base.inputs?.[n];
    const live = reading(x, old), used = users(tree, n);
    const name = field('Name', text(x.name, value => edit(() => { x.name = value.trim(); }), {maxLength: 32}), {error: wrong(/name|letter|characters/i),
      help: () => entities(s.doc).filter(e => e.from === stored?.name && ['label', 'type'].includes(e.what)).map(consequence).join(' ')});
    const sensors = sensor(x, old, burden(n)), isCt = x.type === 'CT';
    const wires = isCt ? measured(x, old) : [];
    const flags = isCt ? [
      toggle('Reverse', x.reverse, on => edit(() => put(x, old, 'reverse', on)), 'Same as turning the clamp around.'),
      toggle('Allow negative readings', x.signed, on => edit(() => put(x, old, 'signed', on)), 'For mains with solar. When off, the meter shows negative power as positive, which hides a clamp that faces the wrong way.'),
      toggle('Double', x.double, on => again(() => put(x, old, 'double', on)), 'For a 240 V load with a CT on only one of its two wires, if both carry the same current. Leave it off if both wires pass the CT.'),
    ] : [toggle('Reverse', x.reverse, on => edit(() => put(x, old, 'reverse', on)), 'Same as turning the plug around. It changes the sign of every CT that uses this reference.')];
    const service = tree.device?.service;
    const place = !isCt && service && service !== 'single' ? field('Phase it measures', select([['', 'Choose the phase'], ...places(service).map(l => [l, label(l, names(tree.device))]), ...stray(service, x)], tag(x) ?? '', l => again(() => put(x, old, 'phase_tag', l || undefined))),
      {error: wrong(/does not exist/), help: service === 'three_delta' ? 'The two lines this voltage input measures between.' : 'The line this voltage input is plugged in on.'}) : null;
    const role = isCt && field('Role', select(Object.entries(roles).concat(x.role && !roles[x.role] ? [[x.role, x.role]] : []), x.role ?? 'circuit', r => edit(() => put(x, old, 'role', r))),
      {help: 'Only grid CTs count toward the service total. A subfeed is left out so nothing counts twice.'});
    const refs = used.filter(u => u.kind === 'reference').map(u => u.name), rest = used.filter(u => u.kind !== 'reference');
    const remove = () => {
      const what = rest.length ? ` ${rest.length} calculation${rest.length > 1 ? 's' : ''} use it and will count it as 0: ${[...new Set(rest.map(u => u.name))].slice(0, 6).join(', ')}${rest.length > 6 ? ' and more' : ''}.` : '';
      if (confirm(`Remove ${x.name}?${what}`)) again(() => { tree.inputs[n] = null; });
    };
    const other = isCt ? 'VT' : 'CT';
    swap(side, el('div', {class: 'su-panel su-editor'}, back(),
      el('div', {class: 'su-head'}, el('div', {}, el('small', {}, `Input ${n} · ${isCt ? 'CT' : 'Voltage input'}`), el('h3', {}, x.name || 'No name')), live),
      group('Name and role', name, role, place), group(isCt ? 'Sensor' : 'Transformer', ...sensors),
      isCt ? group('Phase and voltage', ...wires) : calibrator(s, n, x, stored, factor => {
        put(x, old, 'cal', factor);
        side.querySelector('[data-k=Calibration]').value = x.cal;
        s.touch();
      }), group('Options', ...flags),
      refs.length ? el('p', {class: 'su-help'}, `Voltage reference for ${refs.length} CT${refs.length > 1 ? 's' : ''}: ${refs.join(', ')}.`) : null,
      el('div', {class: 'su-actions su-end'},
        stored && button('Undo changes here', () => again(() => restore(x, stored))),
        button(isCt ? 'Make it a voltage input' : 'Make it a CT', () => { if (confirm(`Change input ${n}? Its sensor and phase settings start over.`)) again(() => changeType(x, other)); }, {disabled: refs.length > 0}),
        button('Remove', remove, {class: 'su-danger', disabled: refs.length > 0}))));
    parts = [live, name, role, place, ...sensors, ...wires, ...side.querySelectorAll('.su-more .su-field')].filter(p => p?.sync);
    const undo = [...side.querySelectorAll('button')].find(b => b.textContent === 'Undo changes here');
    if (undo) parts.push({sync: () => { undo.hidden = s.same(x, stored); }});
    const title = side.querySelector('.su-head h3');
    parts.push({sync: () => { title.textContent = x.name || 'No name'; }});
    parts.forEach(p => p.sync());
  }

  editor();
  view.sync = () => { rows.forEach(row => row()); parts.forEach(p => p.sync()); };
  view.sync();
  return view;
}
