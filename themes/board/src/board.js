import {fmt, watts, fault} from '../../_kit/format.js';
import {cost, tariff} from '../../_kit/energy.js';
import {every} from '../../_kit/history.js';
import {chart, paths, period, reading, summary, svg, timeOfDay} from '../../_kit/plot.js';
import {HOURS} from './logs.js';

export const $ = query => document.querySelector(query);
export function el(tag, ...children) {
  const node = document.createElement(tag);
  node.append(...children);
  return node;
}
export function link(text, href) {
  return Object.assign(el('a', text), {href});
}
export function list(pairs) {
  return pairs.flatMap(([key, value]) => [el('dt', key), el('dd', value)]);
}
const styled = (tag, className, ...children) => Object.assign(el(tag, ...children), {className});
const channel = ch => 'CH' + String(ch).padStart(2, '0');
const tone = row => row.phase?.length === 2 ? 'pair' : row.phase || 'off';
const primary = row => row.fault ? 'Fault' : row.vt ? fmt(row.value, 'V', 1) : watts(row.value);
const pins = new Map(), pads = new Map(), lines = new Map(), outputs = [];
let model, logs, inspected, price, ledger;

// A small graph on its own scale, with the lowest and highest value as its
// legend. Differences below `calm` are sensor noise and must look like it.
const small = (value, unit) => {
  const size = Math.abs(value);
  return unit === 'V' ? fmt(value, 'V', 1) : value === 0 ? '0 W' : size >= 1000 ? fmt(value / 1000, 'kW', 2) : fmt(value, 'W', size < 10 ? 1 : 0);
};
function spark(row, cells = []) {
  const {min, max} = summary(cells);
  const known = cells.filter(cell => Number.isFinite(cell.v));
  if (known.length < 2) {
    return {text: logs?.note ? 'No history yet' : 'No history', nodes: [styled('span', 'none', cells.some(c => c.v === undefined) || !cells.length ? 'No history yet' : 'No history')]};
  }
  const unit = row.vt ? 'V' : 'W';
  const calm = row.vt ? 1 : 10;
  const idle = !row.vt && Math.max(Math.abs(min), Math.abs(max)) < 10 && max - min < 5;
  const height = 36, middle = (min + max) / 2, span = Math.max(max - min, calm);
  const from = cells[0].t, to = cells[cells.length - 1].next;
  const x = cell => 2 + 176 * ((cell.t + cell.next) / 2 - from) / (to - from);
  const y = idle ? () => height - 3 : v => height / 2 - (height - 6) * (v - middle) / span;
  const {line, area} = paths(cells, x, y, height);
  const text = `Last ${HOURS} hours: lowest ${small(min, unit)}, highest ${small(max, unit)}`;
  const graph = svg('svg', {viewBox: `0 0 180 ${height}`, preserveAspectRatio: 'none', role: 'img', 'aria-label': text},
    ...idle ? [] : [svg('path', {d: area, class: 'area'})], svg('path', {d: line, class: 'line'}));
  graph.classList.toggle('idle', idle);
  return {text, nodes: [graph, styled('span', 'limits', el('i', small(max, unit)), el('i', small(min, unit)))]};
}

// Measure once after layout changes. The 15 physical pins are independent
// of the active pads, including holes in the middle of either bank.
function routeTraces() {
  const pcb = $('#pcb').getBoundingClientRect();
  if (!pcb.width || !$('#traces').getClientRects().length) return;
  const chip = $('#chip').getBoundingClientRect();
  const size = parseFloat(getComputedStyle(document.documentElement).fontSize) / 16;
  for (const [ch, {pin, path, flow, arrow}] of pins) {
    const odd = ch % 2;
    const y = chip.top - pcb.top + chip.height * (Math.floor(ch / 2) + 0.5) / 8;
    const x = (odd ? chip.right + 23 * size : chip.left - 23 * size) - pcb.left;
    pin.setAttribute('transform', `translate(${x - (odd ? 23 * size : 0)},${y}) scale(${size})`);
    const pad = pads.get(ch)?.node.getBoundingClientRect();
    if (!pad?.width) continue;
    const end = (odd ? pad.left : pad.right) - pcb.left;
    const top = pad.top - pcb.top + pad.height / 2;
    const bend = Math.min(Math.abs(top - y), Math.abs(end - x) * 0.65) * (odd ? 1 : -1);
    const middle = x + (end - x - bend) * 0.25; // longer at the pad, for the arrow
    const d = `M${x},${y} H${middle} L${middle + bend},${top} H${end}`;
    path.setAttribute('d', d);
    flow.setAttribute('d', d);
    arrow.dataset.at = `translate(${(middle + bend + end) / 2},${top}) scale(${size})`;
    point(pins.get(ch));
  }
}
const observer = new ResizeObserver(routeTraces);
// The arrow shows the direction even where animation is off.
function point({arrow, direction = 0, ch}) {
  const right = (ch % 2 ? 1 : -1) * direction > 0;
  arrow.setAttribute('transform', `${arrow.dataset.at || ''} rotate(${right ? 0 : 180})`);
}

const hint = 'Hover or focus a pad for its details. Select it to open its graph. Arrows show which way power flows. A thicker trace carries more.';
function inspect(ch) {
  inspected = ch;
  highlight(ch === undefined ? [] : [ch]);
  const row = model?.inputs.find(i => i.ch === ch);
  const probe = $('#probe b');
  if (!row) {
    probe.textContent = hint;
    return;
  }
  const details = [channel(ch), row.name, row.fault && 'Fault: ' + fault(row.fault), row.model, row.phaseName, row.source];
  if (!row.vt) {
    details.push(row.role, fmt(row.va, 'VA', 1), fmt(row.reactive, 'VAR magnitude', 1));
    if (row.vc != null) details.push(`VT ${channel(row.vc)}`);
    if (row.shift != null) details.push(fmt(row.shift, '° shift', 0, true));
  }
  details.push(spark(row, logs?.trends.get(ch)).text);
  probe.textContent = details.filter(Boolean).join(' · ');
}
function highlight(channels) {
  for (const [ch, {node}] of pads) {
    node.classList.toggle('lit', channels.includes(ch));
    pins.get(ch).group.classList.toggle('lit', channels.includes(ch));
  }
}
function build(card) {
  observer.disconnect();
  pads.clear();
  pins.clear();
  lines.clear();
  logs = undefined;
  inspected = undefined;
  outputs.length = 0;
  const {inputs} = model;
  const board = $('#pads'), traces = $('#traces'), bank = $('#bank');
  board.replaceChildren();
  traces.replaceChildren();
  bank.replaceChildren();
  const vts = inputs.filter(row => row.vt).length;
  $('#population').textContent = `${vts} VT · ${inputs.length - vts} CT · ${15 - inputs.length} unused`;
  $('#legend').replaceChildren();
  for (const line of model.balance?.rows || []) {
    const badge = el('span', line.name);
    badge.dataset.tone = line.tag;
    $('#legend').append(badge);
  }
  if (inputs.some(row => tone(row) === 'pair')) {
    const pair = el('span', 'Line pair');
    pair.dataset.tone = 'pair';
    $('#legend').append(pair);
  }
  for (let ch = 0; ch < 15; ch++) {
    const pin = svg('g'), path = svg('path', {class: 'trace'}), flow = svg('path', {class: 'flow'}),
      arrow = svg('path', {class: 'arrow', d: 'M-4,-4.5 L4,0 L-4,4.5 Z'});
    pin.append(svg('rect', {width: 23, height: 14, y: -7, rx: 1}),
      svg('text', {x: 11.5, y: 3.5, 'text-anchor': 'middle'}, String(ch).padStart(2, '0')));
    pin.classList.toggle('empty', !inputs.some(i => i.ch === ch));
    const group = svg('g', {class: 'still'}, path, flow, arrow);
    traces.append(group, pin);
    pins.set(ch, {ch, pin, group, path, flow, arrow});
  }
  const rows = [0, 0];
  for (const row of inputs) {
    const node = link('', '#/graphs/' + row.ch);
    const side = row.ch % 2;
    node.style.setProperty('--side', side ? 3 : 1);
    node.style.setProperty('--row', ++rows[side]);
    node.dataset.tone = tone(row);
    node.className = row.vt ? 'pad vt' : 'pad';
    node.onmouseenter = node.onfocus = () => inspect(row.ch);
    node.onmouseleave = node.onblur = () => inspect();
    const value = el('strong'), facts = el('span'), energy = el('span', row.vt ? row.model || 'Voltage reference' : ''), graph = styled('div', 'spark');
    node.append(styled('div', 'head', styled('span', 'ch', channel(row.ch)), el('b', row.name),
      el('small', row.phaseName || (row.vt ? 'VT' : 'CT')), value), styled('div', 'body', el('div', facts, energy), graph));
    pads.set(row.ch, {node, value, facts, energy, graph});
    board.append(node);
    observer.observe(node);
    const cells = Array.from({length: 7}, (_, i) => el(i === 1 ? 'th' : 'td'));
    cells[0].textContent = channel(row.ch);
    cells[1].append(link(row.name, '#/graphs/' + row.ch));
    cells[2].textContent = row.phaseName || (row.vt ? 'VT' : 'CT');
    cells[1].scope = 'row';
    if (row.vt) cells[6].className = 'hz';
    lines.set(row.ch, cells);
  }
  $('tbody').replaceChildren(...[...lines.values()].map(cells => el('tr', ...cells)));
  const tall = Math.max(...rows, 1);
  $('#pcb').style.setProperty('--rows', tall);
  $('#pcb').classList.toggle('roomy', tall < 4);
  $('#view').hidden = $('#flow').hidden = !inputs.length;
  const table = $('#pcb').classList.contains('compact');
  $('table').hidden = !inputs.length || !table;
  $('#probe').hidden = !inputs.length || table;
  observer.observe($('#pcb'));
  observer.observe($('#chip'));
  inspect();
  $('#count').textContent = model.outputs.length;
  for (const output of model.outputs) {
    const value = el('strong');
    const card = el('div', el('b', output.name), value);
    card.setAttribute('role', 'group');
    card.setAttribute('aria-label', output.name);
    if (output.feeds?.length) {
      const feeders = output.feeds.map(ch => {
        const row = inputs.find(i => i.ch === ch);
        const tag = el('span', row?.name || channel(ch));
        tag.dataset.tone = row ? tone(row) : 'off';
        return tag;
      });
      card.append(el('small', 'Fed by ', ...feeders));
      card.tabIndex = 0;
      card.onmouseenter = card.onfocus = () => highlight(output.feeds);
      card.onmouseleave = card.onblur = () => highlight([]);
    } else if (output.feeds) card.append(el('small', 'Uses no input'));
    bank.append(card);
    outputs.push(value);
  }
  if (!outputs.length) bank.append(card ? el('p', 'No virtual outputs configured. ', link('About outputs', '#/setup')) : el('p', 'Outputs are unavailable without the SD card.'));
}

function phases() {
  const box = $('#phases');
  const balance = model.balance;
  box.hidden = !balance || balance.rows.length < 2;
  if (box.hidden) return;
  const {rows, missing, imbalance, neutral} = balance;
  const service = {split: 'Split phase', three: 'Three phase · Wye', three_delta: 'Three phase · Delta'};
  box.replaceChildren(el('h2', service[model.svc]), el('small', model.scope));
  const maximum = Math.max(1, ...rows.map(row => Math.abs(row.watts)));
  for (const row of rows) {
    const item = el('div', el('b', row.name), el('strong', (row.approx && row.watts !== null ? '≈ ' : '') + watts(row.watts)),
      el('span', row.volts == null ? 'Not measured' : fmt(row.volts, 'V', 1) + (row.measured ? ' measured' : ' assumed')));
    item.dataset.tone = row.tag;
    item.style.setProperty('--load', 100 * Math.abs(row.watts) / maximum + '%');
    box.append(item);
  }
  if (missing) box.append(el('small', `Unassigned or missing: ${missing}`));
  if (imbalance != null) box.append(el('small', `Imbalance ${fmt(imbalance, '%', 1)}`));
  if (neutral != null) box.append(el('small', `Neutral estimate ${fmt(neutral, 'A', 1)}`));
}

const tile = (name, value, detail) => el('div', el('span', name), el('strong', value), ...detail ? [el('small', detail)] : []);
const paid = kwh => { const amount = cost(kwh, price); return amount === null ? '' : price.money(amount); };
function energy(name, kwh, digits, gap) {
  const box = tile(name, fmt(kwh, 'kWh', digits), paid(kwh));
  if (kwh === null || gap === undefined) return box;
  // A routine restart should not leave a warning up for the rest of the month.
  if (gap === null) box.append(el('span', 'Coverage unknown'));
  else if (Math.abs(gap) >= 300) {
    const seconds = Math.abs(gap);
    const duration = seconds < 3570 ? `${Math.round(seconds / 60)} min` : seconds < 172800 ? `${Math.round(seconds / 360) / 10} h` : `${Math.round(seconds / 8640) / 10} days`;
    box.append(el('span', duration + (gap > 0 ? ' not measured' : ' extra logged')));
  }
  return box;
}
let trend;
// Everything that comes from the logs. Called for new log rows and for every
// live frame, which extends the last cell.
export function showLogs(next) {
  logs = next;
  const note = next?.note || '';
  const reads = next && [...next.trends.values()].some(cells => cells.some(cell => Number.isFinite(cell.v)));
  $('#span').textContent = note || (reads ? `Small graphs: last ${HOURS} hours, each on its own scale` : '');
  for (const [ch, pad] of pads) {
    const row = model.inputs.find(i => i.ch === ch);
    pad.graph.replaceChildren(...spark(row, next?.trends.get(ch)).nodes);
    const kwh = next?.today.get(ch);
    if (!row.vt) {
      pad.energy.textContent = kwh === undefined ? '' : kwh === null ? 'Today unavailable' : `${fmt(kwh, 'kWh', 2)} today`;
      lines.get(ch)[5].textContent = fmt(kwh, 'kWh', 2);
    }
  }
  const day = next?.day ?? null, month = next?.month ?? null;
  $('#energy .tiles').replaceChildren(energy('Today', day, 2, next?.dayGap),
    energy('This month', month, Math.abs(month) >= 1000 ? 0 : 1, next?.monthGap));
  $('#energy p').textContent = [model.scope, note || 'Net, from the meter\'s logs', !note && price && `${price.text} per kWh`].filter(Boolean).join(' · ');
  if (ledger) ledger.textContent = fmt(day, 'kWh', 2);

  if (!next) return;
  const {begin, end, step, offset, total} = next;
  const {min, max, peak, last} = summary(total);
  const local = t => t + offset(t);
  $('#trend .scope').textContent = `${model.scope} · ${period(local(begin), local(end))} · ${every(step)} averages`;
  const now = tile('Now', watts(model.total));
  $('#trend .tiles').replaceChildren(now, tile('Lowest', watts(min)), tile('Highest', watts(max), peak ? timeOfDay(local(peak)) : ''));
  const box = $('#trend .plot'), message = $('#trend .none');
  message.hidden = last !== null;
  box.hidden = !message.hidden;
  message.textContent = note || (model.selected.length ? 'The meter has no history for this period yet.' : 'There is no current input to add up.');
  if (box.hidden) return;
  trend ||= chart(box);
  trend.draw({begin, end, step, offset, series: [{name: '', unit: 'W', color: 'var(--a)', points: total}],
    label: `Power trend, ${model.scope}, ${period(local(begin), local(end))}. Lowest ${watts(min)}, highest ${watts(max)}, now ${watts(model.total)}`});
}

// Power flows out of the chip to a load, and towards it from the grid or a
// solar input. A negative reading turns either around.
function flow(row, trace) {
  const size = Math.abs(row.value);
  trace.direction = row.vt || !(size >= 5) ? 0 : Math.sign(row.value) * (['grid', 'solar'].includes(row.role) ? -1 : 1);
  const thick = row.vt ? 1.5 : 1.25 + Math.min(5, Math.sqrt(size || 0) / 13);
  trace.group.dataset.tone = !row.vt && row.value < 0 ? 'export' : tone(row);
  trace.group.classList.toggle('vt', row.vt);
  trace.group.classList.toggle('still', !trace.direction);
  trace.path.style.strokeWidth = thick;
  trace.flow.style.strokeWidth = Math.max(1.2, thick / 2.2);
  trace.flow.classList.toggle('in', trace.direction < 0);
  // Three speeds. A new value on every reading would restart the motion.
  trace.flow.dataset.speed = size > 1500 ? 3 : size > 150 ? 2 : 1;
  point(trace);
}

// The meter shows these as positive, although they are negative.
export function showTurned(channels) {
  for (const [ch, {node}] of pads) {
    const on = channels.includes(ch);
    node.classList.toggle('turned', on);
    node.title = on ? 'Negative, but shown as positive. See Status.' : '';
  }
}

export function draw(next, reset, data, setting, card = true) {
  model = next;
  // Without its card the meter cannot read the configuration. Do not send
  // someone to set up inputs that are only out of reach.
  const empty = !next.inputs.length;
  $('#setup-inputs').hidden = !empty || !card;
  $('#no-card').hidden = !empty || card;
  if (reset) {
    build(card);
    price = tariff(setting);
  }
  const {ref, total, scope, va, amps, inputs} = model;
  const volts = fmt(ref?.value, 'V', 1), hz = fmt(ref ? ref.hz : data.hz, 'Hz', 2);
  const name = data.meta.name || 'Steadfast';
  $('#unit').textContent = name;
  $('#supply').textContent = [ref?.phaseName && 'VT ' + ref.phaseName, volts, hz].filter(part => part && part !== '—').join(' · ');
  ledger = el('span', fmt(logs?.day, 'kWh', 2));
  $('#chip').replaceChildren(el('b', name), el('small', 'U1 · ' + (inputs.length ? scope : card ? 'Awaiting setup' : 'SD card fault')),
    el('strong', watts(total)), el('span', (model.approx && va !== null ? '≈ ' : '') + [fmt(va, 'VA'), fmt(amps, 'A', 1)].filter(s => s !== '—').join(' · ')),
    el('dl', ...list([['Voltage', volts], ['Frequency', hz], ['VT reference', ref?.phaseName || '—'], ['Today', ledger]])));
  for (const row of inputs) {
    const {node, value, facts} = pads.get(row.ch), cells = lines.get(row.ch);
    const current = fmt(row.amps, 'A', 1), pf = fmt(row.pf, '', 2);
    value.textContent = cells[3].textContent = primary(row);
    if (row.fault) cells[3].textContent += ': ' + fault(row.fault);
    facts.textContent = row.fault ? fault(row.fault) : row.vt ? fmt(row.hz, 'Hz', 2)
      : `${current} · PF ${pf}`;
    facts.classList.toggle('grid', row.role === 'grid' && !row.fault);
    cells[4].textContent = current;
    cells[6].textContent = row.vt ? fmt(row.hz, 'Hz', 2) : pf;
    node.classList.toggle('export', !row.vt && row.value < 0);
    flow(row, pins.get(row.ch));
  }
  if (inspected != null) inspect(inspected);
  $('#outputs .toolbar span').textContent = `${outputs.length} shown${data.trunc ? ' · Device limit reached' : ''}`;
  model.outputs.forEach(({unit, value}, i) => {
    outputs[i].textContent = value === null ? 'Unavailable' : unit === 'Watts' ? watts(value) : reading(value, unit);
  });
  phases();
  if (reset) showLogs();
}
