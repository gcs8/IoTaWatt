import {fmt, watts} from '../../_kit/format.js';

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
const channel = ch => 'CH' + String(ch).padStart(2, '0');
const tone = row => row.phase?.length === 2 ? 'pair' : row.phase || 'off';
const primary = row => row.fault ? `Fault ${row.fault}` : row.vt ? fmt(row.value, 'V', 1) : watts(row.value);
const pins = new Map(), pads = new Map(), outputs = [];
const samples = new Map();
let model, inspected;
let energyByChannel = new Map();
export function showEnergy(totals) {
  energyByChannel = totals;
  for (const [ch, pad] of pads) {
    const field = pad.querySelector('em');
    if (field) field.textContent = totals.has(ch) ? ' · ' + fmt(totals.get(ch), 'kWh', 2) : '';
  }
}

function svg(tag, attrs) {
  const node = document.createElementNS($('#traces').namespaceURI, tag);
  for (const [key, value] of Object.entries(attrs)) node.setAttribute(key, value);
  return node;
}
function spark(values, minimumSpan = 50) {
  const graph = svg('svg', {viewBox: '0 0 180 40', preserveAspectRatio: 'none', 'aria-hidden': true});
  const valid = values.filter(Number.isFinite);
  if (valid.length < 2) return graph;
  const min = Math.min(...valid), max = Math.max(...valid);
  const middle = (max + min) / 2, span = Math.max(minimumSpan, max - min);
  let d = '', start = true;
  values.forEach((value, i) => {
    if (!Number.isFinite(value)) { start = true; return; }
    const x = 172 * i / Math.max(values.length - 1, 1) + 4;
    const y = 20 - 34 * (value - middle) / span;
    d += `${start ? 'M' : 'L'}${x.toFixed(1)},${y.toFixed(1)}`;
    start = false;
    if (i === values.length - 1) graph.append(svg('circle', {cx: x, cy: y, r: 2.5}));
  });
  graph.append(svg('path', {d, fill: 'none', stroke: 'currentColor', 'vector-effect': 'non-scaling-stroke'}));
  return graph;
}
function record(id, value) {
  const points = samples.get(id) || [];
  points.push(value);
  if (points.length > 90) points.shift();
  samples.set(id, points);
  return points;
}

// Measure once after layout changes. The 15 physical pins are independent
// of the active pads, including holes in the middle of either bank.
function routeTraces() {
  const pcb = $('#pcb').getBoundingClientRect();
  if (!pcb.width || !$('#traces').getClientRects().length) return;
  const chip = $('#chip').getBoundingClientRect();
  for (const [ch, {pin, path}] of pins) {
    const odd = ch % 2;
    const y = chip.top - pcb.top + chip.height * (Math.floor(ch / 2) + 0.5) / 8;
    const x = (odd ? chip.right + 23 : chip.left - 23) - pcb.left;
    pin.setAttribute('transform', `translate(${x - (odd ? 23 : 0)},${y})`);
    const pad = pads.get(ch)?.getBoundingClientRect();
    if (!pad?.width) continue;
    const end = (odd ? pad.left : pad.right) - pcb.left;
    const top = pad.top - pcb.top + pad.height / 2;
    const bend = Math.min(Math.abs(top - y), Math.abs(end - x) * 0.7) * (odd ? 1 : -1);
    const middle = (x + end - bend) / 2;
    path.setAttribute('d', `M${x},${y} H${middle} L${middle + bend},${top} H${end}`);
  }
}
const observer = new ResizeObserver(routeTraces);

function inspect(ch) {
  inspected = ch;
  highlight([ch]);
  const row = model?.inputs.find(i => i.ch === ch);
  const probe = $('#probe');
  if (!row) {
    probe.textContent = 'Hover or focus an input to inspect it. Select a pad to open Graphs.';
    return;
  }
  const details = [channel(ch), row.name, row.model, row.phaseName, row.source];
  if (!row.vt) {
    details.push(row.role, fmt(row.va, 'VA', 1), fmt(row.reactive, 'VAR magnitude', 1));
    if (row.vc != null) details.push(`VT ${channel(row.vc)}`);
    if (row.shift != null) details.push(fmt(row.shift, '° shift', 0, true));
  }
  probe.textContent = details.filter(Boolean).join(' · ');
}
function highlight(channels) {
  for (const [ch, pad] of pads) {
    pad.classList.toggle('lit', channels.includes(ch));
    pins.get(ch).path.classList.toggle('lit', channels.includes(ch));
  }
}
function build() {
  observer.disconnect();
  samples.clear();
  energyByChannel.clear();
  pads.clear();
  pins.clear();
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
    const pin = svg('g', {}), path = svg('path', {fill: 'none'});
    const text = svg('text', {x: 11.5, y: 3, 'text-anchor': 'middle'});
    text.textContent = String(ch).padStart(2, '0');
    pin.append(svg('rect', {width: 23, height: 14, y: -7, rx: 1}), text);
    pin.classList.toggle('empty', !inputs.some(i => i.ch === ch));
    traces.append(pin, path);
    pins.set(ch, {pin, path});
  }
  const rows = [0, 0];
  for (const row of inputs) {
    const pad = link('', '#/graphs/' + row.ch);
    const side = row.ch % 2;
    pad.style.setProperty('--side', side ? 3 : 1);
    pad.style.setProperty('--row', ++rows[side]);
    pad.dataset.tone = tone(row);
    pad.className = row.vt ? 'pad vt' : 'pad';
    pad.onmouseenter = pad.onfocus = () => inspect(row.ch);
    pad.onmouseleave = pad.onblur = () => inspect();
    pads.set(row.ch, pad);
    board.append(pad);
    observer.observe(pad);
  }
  $('#pcb').style.setProperty('--rows', Math.max(...rows, 1));
  $('#setup-inputs').hidden = inputs.length > 0;
  $('#view').hidden = !inputs.length;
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
      const feeders = output.feeds.map(ch => inputs.find(i => i.ch === ch)?.name || channel(ch));
      card.append(el('small', 'From ' + feeders.join(' + ')));
      card.tabIndex = 0;
      card.onmouseenter = card.onfocus = () => highlight(output.feeds);
      card.onmouseleave = card.onblur = () => highlight([]);
    }
    bank.append(card);
    outputs.push(value);
  }
  if (!outputs.length) bank.append(el('p', 'No virtual outputs configured. ', link('About outputs', '#/setup')));
}

function phases() {
  const box = $('#phases');
  const balance = model.balance;
  box.hidden = !balance;
  if (!balance) return;
  const {rows, missing, imbalance, neutral} = balance;
  const service = {single: 'Single phase', split: 'Split phase', three: 'Three phase · Wye', three_delta: 'Three phase · Delta'};
  box.replaceChildren(el('h2', service[model.svc]), el('small', model.scope));
  const maximum = Math.max(1, ...rows.map(row => Math.abs(row.watts)));
  for (const row of rows) {
    const item = el('div', el('b', row.name), el('strong', (row.approx ? '≈ ' : '') + watts(row.watts)),
      el('span', row.volts == null ? 'Not measured' : fmt(row.volts, 'V', 1) + (row.measured ? ' measured' : ' assumed')));
    item.dataset.tone = row.tag;
    item.style.setProperty('--load', 100 * Math.abs(row.watts) / maximum + '%');
    box.append(item);
  }
  if (missing) box.append(el('small', `Unassigned or missing: ${missing}`));
  if (imbalance != null) box.append(el('small', `Imbalance ${fmt(imbalance, '%', 1)}`));
  if (neutral != null) box.append(el('small', `Neutral estimate ${fmt(neutral, 'A', 1)}`));
}

export function historyTrace(name, points) {
  const history = $('#history');
  history.hidden = !points.some(Number.isFinite);
  const values = points.filter(Number.isFinite);
  history.replaceChildren(el('small', `${name} · 10 min snapshot`), spark(points),
    el('span', `${watts(Math.min(...values))} min · ${watts(Math.max(...values))} max`));
}

export function draw(next, reset, data, today) {
  model = next;
  if (reset) build();
  const {ref, total, scope, va, amps, inputs} = model;
  const volts = fmt(ref?.value, 'V', 1), hz = fmt(ref ? ref.hz : data.hz, 'Hz', 2);
  const name = data.meta.name || 'Steadfast';
  $('#unit').textContent = name;
  $('#supply').textContent = [ref?.phaseName && 'VT ' + ref.phaseName, volts, hz].filter(part => part && part !== '—').join(' · ');
  $('#chip').replaceChildren(el('b', name), el('small', 'U1 · ' + (inputs.length ? scope : 'Awaiting setup')),
    el('strong', watts(total)), el('span', [fmt(va, 'VA'), fmt(amps, 'A', 1)].filter(s => s !== '—').join(' · ')),
    el('dl', ...list([['Voltage', volts], ['Frequency', hz], ['VT reference', ref?.phaseName || '—'],
      ['Today', el('span', fmt(today, 'kWh', 2))]])));
  const body = $('tbody');
  body.replaceChildren();
  for (const row of inputs) {
    const pad = pads.get(row.ch), path = pins.get(row.ch).path;
    const tag = el('small', row.phaseName || (row.vt ? 'VT' : 'CT'));
    const current = fmt(row.amps, 'A', 1), pf = fmt(row.pf, '', 2);
    const details = row.vt ? `${fmt(row.hz, 'Hz', 2)} · ${row.model || 'Voltage reference'}`
      : `${current} · PF ${pf}${row.role === 'grid' ? ' · Grid' : ''}`;
    pad.replaceChildren(el('span', channel(row.ch)), el('b', row.name), tag, el('strong', primary(row)),
      el('span', details), spark(record(row.ch, row.value), row.vt ? 2 : 50));
    if (!row.vt) pad.querySelector('span:last-of-type').append(el('em', energyByChannel.has(row.ch)
      ? ' · ' + fmt(energyByChannel.get(row.ch), 'kWh', 2) : ''));
    const exportPower = !row.vt && row.value < 0;
    pad.classList.toggle('export', exportPower);
    path.dataset.tone = exportPower ? 'export' : tone(row);
    path.style.strokeWidth = row.vt ? 1.5 : 1 + Math.min(4, Math.abs(row.value) / 800);
    path.style.strokeDasharray = row.vt ? '5 4' : '';
    const cells = [channel(row.ch), row.name, tag.textContent, primary(row), current, row.vt ? fmt(row.hz, 'Hz', 2) : pf];
    const line = el('tr', ...cells.map((text, i) => el(i === 1 ? 'th' : 'td', text)));
    if (row.vt) line.lastChild.className = 'hz';
    body.append(line);
  }
  if (inspected != null) inspect(inspected);
  $('#outputs .toolbar span').textContent = `${outputs.length} shown${data.trunc ? ' · Device limit reached' : ''}`;
  model.outputs.forEach(({unit, value}, i) => {
    outputs[i].textContent = value === null ? 'Unavailable' : unit === 'Watts' ? watts(value) : fmt(value, unit, 2);
  });
  phases();
  const values = record('total', total);
  const known = values.filter(Number.isFinite);
  const trend = $('#trend div');
  trend.replaceChildren(el('small', scope + ' · Live'));
  if (known.length < 2) trend.append(Object.assign(el('span', 'Collecting…'), {className: 'collecting'}));
  else trend.append(spark(values), el('span', `${watts(Math.min(...known))} min · ${watts(Math.max(...known))} max`));
}
