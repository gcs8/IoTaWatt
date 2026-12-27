import {el, text, reading, panel, badge, mark, link, channel} from './dom.js';
import {channelTable} from './table.js';
import {blamed} from '../../_kit/health.js';
import {fmt, fault} from '../../_kit/format.js';
import {sum} from '../../_kit/power.js';

const plural = (n, one) => `${n} ${one}${n === 1 ? '' : 's'}`;

// Sums that count an idle channel as zero, or split a line-to-line load.
const about = rough => rough ? '≈' : '';
const none = {total: [], trends: new Map()};

export function mount(root, {feed, admin}) {
  let parts = [], top, table, trends, shown, gone = false, near = false;
  const broken = () => feed.stats?.sd_ok === false;
  function build() {
    top?.close();
    top = undefined;
    if (!feed.model.inputs.length) {
      shown = broken();
      parts = [];
      root.replaceChildren(empty());
      return;
    }
    table = channelTable(feed);
    table.build();
    top = band();
    const phases = balance(), derived = computed(), virtual = outputs();
    parts = [top, table, phases, derived, virtual];
    root.replaceChildren(el('div', {className: feed.model.inputs.length < 7 ? 'dash few' : 'dash'}, top.node, table.node,
      el('div', {className: 'side'}, phases.node, derived.node), virtual.node));
  }
  function empty() {
    return el('section', {className: 'panel note'}, el('h1', null, shown ? 'No readings without the SD card' : 'No inputs configured'),
      el('p', null, shown ? 'The meter keeps its configuration on the card and cannot use it now.'
        : 'Start with a voltage reference, then add current transformers.'),
      shown ? link('Open Recovery', '/recovery') : link('Open setup in the built-in UI', '/?ui=classic'));
  }

  // The logs and the chart code come after the live readings.
  import('./trends.js').then(module => {
    trends = module;
    if (!gone) past();
  }, () => top?.history({...none, note: 'The trends did not load. Reload the page.'}));
  function past() {
    if (!trends || !top || feed.log?.show) return;
    const log = feed.log || trends.open(feed);
    if (typeof log === 'string') return show({...none, note: log});
    feed.log = log;
    log.show = show;
    log.zoom(near);
    log.active(true);
  }
  function show(data) {
    top.history(data);
    table.history({...trends, ...data});
  }

  function band() {
    const {selected, scope, ref} = feed.model;
    const names = selected.map(row => row.name);
    const cell = (title, ...children) => el('div', null, el('h2', null, title), ...children);
    const total = el('strong'), basis = el('p', {className: 'quiet'});
    const volts = el('strong'), others = el('p', {className: 'quiet'});
    const hertz = el('strong');
    const today = el('strong'), month = el('p', {className: 'quiet'}), taken = el('p', {className: 'quiet'});

    const plot = el('div'), caption = el('p', {className: 'quiet'}), status = el('p', {className: 'quiet', role: 'status'});
    let chart;
    const modes = ['12 hours', '10 min'].map((title, i) => el('button', {type: 'button', 'aria-pressed': String(near === (i === 1)), onclick: () => {
      near = i === 1;
      modes.forEach((button, n) => button.setAttribute('aria-pressed', String(n === i)));
      feed.log?.zoom(near);
    }}, title));

    const node = el('section', {className: 'panel band'},
      el('div', {className: 'total'}, el('div', null, el('h2', null, 'Total power'), total, basis),
        el('div', {className: 'trend'}, plot, el('div', {className: 'under'}, caption, status,
          el('div', {className: 'switch', role: 'group', 'aria-label': 'Period of the chart'}, ...modes)))),
      cell('Voltage' + (ref?.phaseName && ref.phaseName !== 'Unknown' ? ' ' + ref.phaseName : ''), volts, others),
      cell('Frequency', hertz, el('p', {className: 'quiet'}, ref ? 'From ' + channel(ref.ch) : '')),
      cell('Net energy today', today, month, taken));
    plot.className = 'plot';

    return {node, close() { chart?.close(); }, history(data) {
      if (trends && data.total.length) {
        chart ||= trends.totals(plot, caption);
        chart.draw(data, scope);
      }
      const {today: day, month: whole, note, metered} = data;
      text(status, feed.stats?.time_valid === false ? 'The log needs a valid clock' : note || (names.length ? '' : 'There is no current input to add up.'));
      reading(today, fmt(day?.kwh, 'kWh', 1));
      text(month, whole ? `This month ${fmt(whole.kwh, 'kWh', 1)}` : '');
      text(taken, day ? `Read at ${trends.hour(day.at, data.offset)}` : metered === false ? 'Not available for these channels' : note ? '' : 'Not read yet today');
    }, update() {
      const {model, frame} = feed;
      reading(total, fmt(model.total, 'W'));
      const missing = model.selected.filter(row => row.value === null).length;
      text(basis, !names.length ? 'No current channels' : missing ? `Withheld. ${missing} of ${plural(names.length, 'channel')} has no reading.`
        : scope === 'Grid mains' ? `${plural(names.length, 'mains channel')}, ${about(model.approx && model.amps !== null)}${fmt(model.amps, 'A', 1)}`
        : scope.startsWith('CT sum') ? 'Sum of every CT. They may overlap, so this is not a service total.'
        : `Sum of ${plural(names.length, 'circuit')}. No mains channel here.`);
      reading(volts, fmt(model.ref?.value, 'V', 1));
      const extra = model.inputs.filter(row => row.vt && row !== model.ref);
      const assumed = model.balance?.rows.filter(row => !row.measured).map(row => row.name) || [];
      text(others, model.ref?.fault ? 'Fault: ' + fault(model.ref.fault)
        : extra.length ? extra.map(row => `${row.phaseName && row.phaseName !== 'Unknown' ? row.phaseName : channel(row.ch)} ${fmt(row.value, 'V', 1)}`).join(', ')
        : assumed.length ? `${assumed.join(' and ')} not measured` : model.ref ? 'Reference ' + channel(0) : 'No voltage reference');
      reading(hertz, fmt(model.ref ? model.ref.hz : frame.hz, 'Hz', 2));
    }};
  }

  function balance() {
    const {svc, balance: phases, scope} = feed.model;
    if (!phases) {
      return {node: panel('Phases', 'phases', el('p', {className: 'pad quiet'},
        'The service type is not set in Setup, so readings are not split by phase.')), update() {}};
    }
    if (phases.rows.length === 1) return {update() {}};
    const title = {split: 'Split phase', three: 'Three phase wye', three_delta: 'Three phase delta'}[svc];
    const lines = phases.rows.map(row => {
      const bar = el('i'), watts = el('strong'), more = el('span', {className: 'quiet'});
      const node = mark(el('div', {className: 'line'}, badge(row.tag, row.name), el('div', {className: 'bar'}, bar, el('u')), watts, more), row.tag);
      return {node, bar, watts, more};
    });
    const cell = name => {
      const value = el('strong'), note = el('p', {className: 'quiet'});
      return {node: el('div', null, el('small', null, name), value, note), value, note};
    };
    const uneven = cell('Imbalance'), neutral = cell('Neutral, estimated');
    const wye = svc !== 'three_delta';
    const missing = el('p', {className: 'pad quiet'});
    const node = panel(title, wye ? 'phases' : 'phases single', el('p', {className: 'aside quiet'}, scope), ...lines.map(line => line.node),
      el('div', {className: 'cells'}, uneven.node, wye ? neutral.node : null), missing);
    return {node, update() {
      const {balance: now, selected} = feed.model;
      const known = now.rows.map(row => row.watts).filter(watts => watts !== null);
      const largest = Math.max(1, ...known.map(Math.abs));
      const mean = !now.missing && known.length === now.rows.length && known.every(watts => watts >= 0) ? known.reduce((a, b) => a + b) / known.length : null;
      now.rows.forEach((row, i) => {
        const {node: line, bar, watts, more} = lines[i];
        reading(watts, about(row.approx && row.watts !== null) + fmt(row.watts, 'W'));
        bar.style.width = 100 * Math.abs(row.watts) / largest + '%';
        line.classList.toggle('export', row.watts < 0);
        line.style.setProperty('--mean', mean === null ? '-9px' : 100 * mean / largest + '%');
        text(more, [row.amps !== null && about(row.ampsApprox) + fmt(row.amps, 'A', 1), row.volts == null ? 'voltage not measured'
          : `${fmt(row.volts, 'V', 1)} ${row.measured ? 'measured' : 'assumed'}`].filter(Boolean).join(', '));
      });
      const loads = now.rows.map(row => row.watts);
      const heavy = now.rows[loads.indexOf(Math.max(...loads))];
      reading(uneven.value, fmt(now.imbalance, '%', 1));
      text(uneven.note, now.imbalance != null ? (now.imbalance < 0.05 ? 'Even' : `${heavy.name} carries the most. The line marks the mean.`)
        : now.missing ? 'A channel is missing or has no phase' : 'Needs over 50 W on every phase');
      reading(neutral.value, now.neutral == null ? '—' : fmt(now.neutral, 'A', 1));
      text(neutral.note, now.neutral != null ? ''
        : now.missing ? 'A channel is missing or has no phase' : selected.some(row => row.value < 0) ? 'Not estimated while exporting'
        : now.rows.some(row => row.approx) ? 'Not estimated with line-to-line loads in the sum' : 'A phase has no current reading');
      missing.hidden = !now.missing;
      text(missing, `${plural(now.missing, 'channel')} without a phase or a reading, so these bars are incomplete.`);
    }};
  }

  function computed() {
    const {scope} = feed.model;
    const cell = (name, title = '') => {
      const value = el('strong');
      return {node: el('div', {title}, el('small', null, name), value), value};
    };
    const pf = cell('Power factor'), va = cell('Apparent'), reactive = cell('Reactive', 'Sum of the channels, without direction'), current = cell('Current');
    return {node: panel('Derived', 'derived', el('p', {className: 'aside quiet'}, scope),
      el('div', {className: 'cells'}, pf.node, va.node, reactive.node, current.node)), update() {
      const {selected, va: apparent, amps, approx} = feed.model;
      const real = selected.every(row => row.value !== null) ? selected.reduce((all, row) => all + Math.abs(row.value), 0) : null;
      reading(pf.value, real >= 60 && apparent > 0 ? fmt(real / apparent, '', 2) : '—');
      reading(va.value, about(approx && apparent !== null) + fmt(apparent, 'VA'));
      const vars = sum(selected, 'reactive');
      reading(reactive.value, about(approx && vars !== null) + fmt(vars, 'var'));
      reading(current.value, about(approx && amps !== null) + fmt(amps, 'A', 1));
    }};
  }

  function outputs() {
    const {outputs: all, inputs} = feed.model;
    if (!all.length) {
      return {node: panel('Virtual outputs', 'outputs', el('p', {className: 'pad quiet'},
        'None. An output is a formula over the inputs, such as a sum of circuits.')), update() {}};
    }
    const known = all.some(output => output.feeds);
    const cards = all.map(({name, feeds}) => {
      const value = el('strong'), why = el('small', {className: 'why'});
      return {value, why, node: el('li', null, el('b', null, name), value, why, feeds && el('small', null,
        feeds.length ? 'From ' + feeds.map(ch => inputs.find(row => row.ch === ch)?.name || channel(ch)).join(', ') : 'Uses no inputs'))};
    });
    const doubt = el('p', {className: 'pad why'});
    return {node: panel(`Virtual outputs (${all.length})`, all.length > 16 ? 'outputs many' : 'outputs', el('ul', null, ...cards.map(card => card.node)), doubt, known ? null
      : el('p', {className: 'pad quiet'}, admin ? 'The formulas could not be read.' : 'Log in as admin to see which inputs feed each output.')),
    update() {
      const {outputs: now, inputs: rows} = feed.model;
      now.forEach((output, i) => {
        const {value, unit} = output, names = blamed(output, rows);
        reading(cards[i].value, names.length ? 'Withheld' : value === null ? 'Unavailable'
          : fmt(value, {Watts: 'W', Volts: 'V', Amps: 'A'}[unit] || unit, unit === 'Watts' || unit === 'VA' ? 0 : 2));
        text(cards[i].why, names.length ? `Input fault: ${names.join(', ')}` : '');
      });
      text(doubt, !known && rows.some(row => row.fault) ? 'An input has a fault. Any output that uses it is wrong.' : '');
    }};
  }

  function refresh(reset) {
    if (!feed.model) return;
    if (reset || !top && shown !== broken()) build();
    for (const part of parts) part.update();
    past();
  }
  refresh(true);
  const unwatch = feed.watch(refresh);
  return () => {
    gone = true;
    unwatch();
    top?.close();
    if (feed.log) feed.log.show = null;
    feed.log?.active(false);
  };
}
