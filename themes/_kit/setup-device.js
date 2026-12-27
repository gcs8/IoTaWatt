// Setup / Device: name, clock, service type, phase labels and references.
import {services, lines, refs as places, tag, label} from './phases.js';
import {names} from './setup-phases.js';
import {vts, set, put, flat, setTariff, currencies} from './setup-model.js';
import {tariff} from './energy.js';
import {zones, zoneOf, browserZone, useZone, useOffset, useRule, ruleOf} from './setup-zones.js';
import {timeFields, networkFields, pageFields} from './setup-extras.js';
import {el, field, text, number, select, group, note, swap} from './setup-ui.js';

export const serviceNames = {single: 'Single phase', split: 'Split phase', three: 'Three phase, wye', three_delta: 'Three phase, delta'};
const about = {
  '': 'Phases are not shown.',
  single: 'One line and neutral, for example 230 V.',
  split: 'Two 120 V lines and neutral, 240 V between them. Usual in North America.',
  three: 'Three lines and neutral.',
  three_delta: 'Three lines without neutral.',
};

// A stored tag that this service does not offer, so that it stays visible.
export const stray = (svc, vt) => tag(vt) && !places(svc).includes(tag(vt)) ? [[tag(vt), `${tag(vt)} (does not fit this service)`]] : [];

export function deviceView(s) {
  const {tree, base} = s.doc, device = tree.device ??= {};
  const body = el('div', {class: 'su-columns'});
  let parts = [], other = false; // other: the owner wants to type an offset
  const error = match => () => s.problems.find(p => p.page === 'device' && match.test(p.text))?.text;
  const edit = change => { change(); s.touch(); };
  const again = change => { change(); build(); s.touch(); };

  function clock() {
    const zone = other ? undefined : zoneOf(tree), own = browserZone();
    const options = [...zones.map(z => [z[0], z[1]]), ['', 'Other: enter the offset']];
    const pick = field('Time zone', select(options, zone?.[0] ?? '', id => again(() => { other = !id; if (id) useZone(tree, id); })), {help: () => {
      if (!zone) return '';
      const now = new Date().toLocaleTimeString([], {timeZone: zone[0], weekday: 'short', hour: 'numeric', minute: '2-digit'});
      return `Local time there: ${now}. UTC${zone[2] < 0 ? '−' : '+'}${Math.abs(zone[2])}${zone[3] ? ', with daylight time' : ', no daylight time'}.${zone === own ? ' This browser uses it too.' : ''}`;
    }});
    if (zone) return [pick];
    // Back at the stored values nothing has changed, not even the zone's name.
    const custom = change => edit(() => {
      change();
      if (base.device?.tz !== undefined && s.same([base.timezone, base.dstrule], [tree.timezone, tree.dstrule])) device.tz = base.device.tz;
    });
    const kept = ruleOf(s.doc.base) === 'own';
    return [pick,
      field('UTC offset, hours', number(tree.timezone, hours => custom(() => useOffset(tree, Number(base.timezone) === hours ? base.timezone : hours))), {help: 'Standard time, for example −3.5.', error: error(/offset/)}),
      field('Daylight time', select([['', 'None'], ['Americas', 'United States and Canada'], ['Europe', 'Europe'], ['Australia', 'Australia'], ['NewZealand', 'New Zealand'], ...(kept ? [['own', 'Own rule (kept)']] : [])],
        ruleOf(tree), name => custom(() => useRule(tree, name, s.doc.rule))))];
  }

  function service() {
    const svc = device.service, labels = names(device);
    const list = el('div', {class: 'su-cards', role: 'radiogroup', 'aria-label': 'Service type'}, ['', ...Object.keys(services)].map(id =>
      el('label', {}, el('input', {type: 'radio', name: 'su-service', value: id, checked: (svc ?? '') === id, 'data-k': 'svc' + id, onchange: () => again(() => {
        set(device, 'service', id);
        // Labels go with the number of lines. Put the owner's own back if they fit again.
        const old = base.device?.phase_labels;
        if (!id) delete device.phase_labels;
        else device.phase_labels = id === base.device?.service && old ? [...old] : [...services[id]];
        if (id === (base.device?.service ?? '') && !old) delete device.phase_labels;
      })}), el('span', {}, el('b', {}, serviceNames[id] ?? 'Off'), el('small', {}, about[id])))));
    if (!svc) return [list];
    const own = lines(svc).map((line, i) => el('input', {type: 'text', value: labels[i] ?? '', maxLength: 8, 'aria-label': `Label for line ${i + 1}`, 'data-k': 'label' + i, oninput: e => edit(() => {
      device.phase_labels = names(device).map((l, n) => n === i ? e.target.value.trim() : l);
    })}));
    const presets = svc.startsWith('three') ? [['A', 'B', 'C'], ['L1', 'L2', 'L3']] : [];
    const bad = i => s.problems.some(p => p.lines?.includes(i));
    const row = field(lines(svc).length > 1 ? 'Phase labels' : 'Line label', own[0], {help: 'Shown instead of the internal names. Changing a label never changes a measurement.', error: error(/label/)});
    own[0].after(...own.slice(1), ...presets.map(set => el('button', {type: 'button', 'data-k': set.join(), onclick: () => again(() => { device.phase_labels = [...set]; })}, set.join(' '))));
    own[0].parentNode.classList.add('su-row');
    const {sync} = row, notes = own[0].getAttribute('aria-describedby');
    row.sync = () => {
      sync();
      own.forEach((input, i) => { input.setAttribute('aria-invalid', String(bad(i))); input.setAttribute('aria-describedby', notes); });
    };
    const refs = svc === 'single' ? [note('With one line there is nothing to assign: every input is on it.')] : [
      ...vts(tree).map(vt => field(vt.channel === 0 ? `Main reference · ${vt.name}` : `Input ${vt.channel} · ${vt.name}`,
        select([['', svc === 'three_delta' ? 'Choose the two lines' : 'Choose the line'], ...places(svc).map(l => [l, label(l, labels)]), ...stray(svc, vt)], tag(vt) ?? '', l => edit(() => put(vt, base.inputs?.[vt.channel], 'phase_tag', l || undefined))),
        {focus: 'ref' + vt.channel, help: () => !tag(vt) ? svc === 'three_delta' ? 'Which two lines does this voltage input measure between? Phases stay unknown until you say.' : 'Which line is this voltage input plugged in on? Phases stay unknown until you say.'
          : places(svc).includes(tag(vt)) ? `This voltage input measures ${label(tag(vt), names(device))}.` : 'Delta has no neutral, so it measures between two lines. Choose which.'})),
      ...(vts(tree).length ? [] : [note('There is no voltage input yet. Add one under Inputs.', 'warn')])];
    return [list, row, ...refs];
  }

  // What was typed stays here while the price is empty or incomplete.
  const {rate, currency, export: credit} = flat(base) ? tree.ui?.tariff ?? {} : {}, price = {rate, currency, credit};
  function cost() {
    if (!flat(base)) return [note('Set elsewhere. The configuration has a price that is more than one flat rate, for example by time of day. It is kept as it is.')];
    const change = (name, value) => edit(() => { price[name] = value; setTariff(s.doc, price); });
    const codes = [...new Set([...currencies, ...price.currency ? [price.currency] : []])];
    let names;
    try { names = new Intl.DisplayNames(undefined, {type: 'currency'}); } catch { /* The codes alone will do. */ }
    const called = code => { try { return names?.of(code) ?? code; } catch { return code; } };
    const unit = field('Currency', select([['', 'Choose'], ...codes.map(code => [code, called(code) === code ? code : `${code} · ${called(code)}`])], price.currency ?? '', code => change('currency', code || undefined)), {error: error(/currency/)});
    const paid = field('Export rate per kWh', number(price.credit, value => change('credit', value)), {error: error(/export rate/), help: 'Optional. What you are paid for energy you send out. Without it a net export has no value.'});
    const later = [unit, paid].map(node => {
      const {sync} = node, control = node.querySelector('input, select');
      return Object.assign(node, {sync: () => { sync(); control.disabled = price.rate === undefined; }});
    });
    return [field('Price per kWh', number(price.rate, value => change('rate', value)), {error: error(/the price as/), help: () => {
      const shown = tariff(tree.ui?.tariff);
      return shown ? `${shown.text} for each kWh. Dashboards that show cost multiply net energy by it.` : 'Leave it empty to show no cost.';
    }}), ...later];
  }

  function build() {
    const clocks = [...clock(), ...timeFields(s, edit, error)], phases = service(), costs = cost();
    const name = field('Name', text(device.name, value => edit(() => { device.name = value.trim(); }), {maxLength: 8, disabled: s.locked}), {
      help: () => s.locked ? 'The name is part of the login. Remove the passwords to change it.'
        : device.name !== base.device?.name ? `After saving, the meter's address is ${device.name}.local, and you can restart it from there. If Home Assistant connects by name, change it there too.` : '4 to 8 letters and digits.', error: error(/device name/)});
    parts = [name, ...clocks, ...costs, ...phases].filter(x => x.sync);
    swap(body, el('div', {class: 'su-panel'}, group('Meter', name), group('Clock', ...clocks), group('Electricity cost', ...costs)),
      el('div', {class: 'su-panel'}, group('Electrical service', ...(s.can.phases ? [] : [
        note('This firmware does not use the service type, phases or roles itself. They are stored with the settings, and themes use them for admins.', 'warn')]), ...phases), group('Wi-Fi', ...networkFields(s, edit)), group('Built-in UI', ...pageFields(s, edit))));
    parts.forEach(p => p.sync());
  }
  build();
  body.sync = () => parts.forEach(p => p.sync());
  return body;
}
