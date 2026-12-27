import {el, text, reading, sync, channel, badge, mark, link} from './dom.js';
import {fmt, fault} from '../../_kit/format.js';

const collator = new Intl.Collator(undefined, {numeric: true, sensitivity: 'base'});
const phaseOrder = ['A', 'B', 'C', 'AB', 'BC', 'CA'];
const columns = [
  ['ch', 'CH', 'Channel', row => row.ch],
  ['name', 'Name', '', row => row.name],
  ['phase', 'Phase', '', row => phaseOrder.indexOf(row.phase) + 1 || null],
  ['watts', 'Power', '', row => row.vt ? null : row.value],
  ['bar', 'Share', 'Share of the largest reading'],
  ['amps', 'Amps', '', row => row.vt ? null : row.amps],
  ['pf', 'PF', 'Power factor, from 60 W', row => row.vt ? null : row.pf],
  ['va', 'VA', 'Apparent power', row => row.vt ? null : row.va],
  ['var wide', 'var', 'Reactive power, without direction', row => row.vt ? null : row.reactive],
  ['trend', 'Last 12 hours', 'Five-minute averages, each row on its own scale, with the highest and lowest value']
];
const words = ['ch', 'name', 'phase'];
const accessor = Object.fromEntries(columns.map(([id, , , value]) => [id.split(' ')[0], value]));

// Missing readings go last in both directions. Ties keep channel order.
export function order(rows, {by, down}) {
  const value = accessor[by];
  return [...rows].sort((a, b) => {
    const x = value(a), y = value(b);
    if (x == null || y == null) return (x == null) - (y == null) || a.ch - b.ch;
    return (typeof x === 'string' ? collator.compare(x, y) : x - y) * (down ? -1 : 1) || a.ch - b.ch;
  });
}

const slot = 'sf.instrument.sort';
function stored() {
  try {
    const sort = JSON.parse(localStorage.getItem(slot));
    if (accessor[sort?.by]) return {by: sort.by, down: Boolean(sort.down)};
  } catch { /* Storage is optional. */ }
  return {by: 'ch', down: false};
}

const roles = {grid: 'Mains', solar: 'Solar', subfeed: 'Subfeed'};

// On a phone each row takes two lines. The roles keep it a table there.
export function channelTable(feed) {
  let sort = stored(), rows = new Map(), hovered = null, pinned = null, past = null;
  const headers = columns.map(([id, title, hint, value]) => {
    const by = id.split(' ')[0];
    const th = el('th', {scope: 'col', role: 'columnheader', className: id, title: hint, 'aria-label': title});
    if (value) th.append(el('button', {type: 'button', onclick: () => choose(by, sort.by === by ? !sort.down : !words.includes(by))}, title));
    else th.append(title);
    return [by, th];
  });
  // Stands in for the header buttons on a phone.
  const pick = el('select', {'aria-label': 'Sort by', onchange: () => choose(pick.value, !words.includes(pick.value))});
  const flip = el('button', {type: 'button', onclick: () => choose(sort.by, !sort.down)});
  const body = el('tbody', {role: 'rowgroup'});
  const again = el('button', {type: 'button', className: 'again', onclick: () => {
    arrange();
    const header = headers.find(([by]) => by === sort.by)[1].firstChild;
    [header, pick, headers[0][1].firstChild].find(node => node.getClientRects().length && getComputedStyle(node).visibility === 'visible').focus();
  }}, 'Sort again');
  // The detail line changes in place, so its text can be selected and its link focused.
  const hint = el('span'), title = el('b'), facts = el('span', {className: 'facts'}), graph = link('Graph', '');
  const detail = el('div', {className: 'detail'}, hint, title, facts, graph);
  const table = el('table', {role: 'table'}, el('caption', {className: 'unseen'}, 'Input channels'),
    el('thead', {role: 'rowgroup'}, el('tr', {role: 'row'}, ...headers.map(([, th]) => th))), body);
  const node = el('section', {className: 'panel inputs'},
    el('div', {className: 'head'}, el('h2', null, 'Input channels'), again, el('div', {className: 'pick'}, pick, flip)), table, detail);

  function choose(by, down) {
    sort = {by, down};
    try { localStorage.setItem(slot, JSON.stringify(sort)); } catch { /* Keep it for this page. */ }
    arrange();
  }
  // Rows move only when asked. Live values never reorder the table by themselves.
  function arrange() {
    for (const [by, th] of headers) {
      if (by === sort.by) th.setAttribute('aria-sort', sort.down ? 'descending' : 'ascending');
      else th.removeAttribute('aria-sort');
    }
    // Offer what a phone shows, and the column in use if it came from elsewhere.
    pick.replaceChildren(...headers.filter(([by]) => accessor[by] && (!['va', 'var'].includes(by) || by === sort.by))
      .map(([by, th]) => new Option(th.textContent, by, false, by === sort.by)));
    text(flip, sort.down ? '↓' : '↑');
    flip.setAttribute('aria-label', sort.down ? 'Descending' : 'Ascending');
    body.append(...order(feed.model.inputs, sort).map(row => rows.get(row.ch).line));
    drift();
  }
  function drift() {
    const now = order(feed.model.inputs, sort);
    again.hidden = now.every((row, i) => rows.get(row.ch).line === body.children[i]);
  }

  function build() {
    rows = new Map();
    hovered = null;
    for (const row of feed.model.inputs) {
      const {ch} = row;
      const cells = Object.fromEntries(columns.map(([id]) => [id.split(' ')[0], el(id === 'name' ? 'th' : 'td', {className: id, role: id === 'name' ? 'rowheader' : 'cell'})]));
      const button = el('button', {type: 'button', onclick: () => pin(ch), onfocus: () => hover(ch), onblur: () => hover(null)}, row.name);
      const tag = row.vt ? 'Voltage' : roles[row.role];
      const why = el('small', {className: 'why'});
      const bar = el('i'), trend = el('div', {className: 'spark'});
      text(cells.ch, String(ch));
      cells.name.scope = 'row';
      cells.name.append(button, tag ? el('small', {className: 'tag'}, tag) : '', why);
      cells.phase.append(mark(badge(row.phase, row.phaseName), row.phase));
      if (!row.vt) cells.bar.append(bar);
      cells.trend.append(trend);
      const line = el('tr', {role: 'row', onmouseenter: () => hover(ch), onmouseleave: () => hover(null), onclick: event => {
        if (event.target !== button) pin(ch);
      }}, ...Object.values(cells));
      rows.set(ch, {line, cells, button, why, bar, trend});
    }
    if (!rows.has(pinned)) pinned = null;
    body.replaceChildren();
    arrange();
    show();
  }

  function update() {
    const {inputs} = feed.model;
    const largest = Math.max(1, ...inputs.filter(row => !row.vt).map(row => Math.abs(row.value)));
    for (const row of inputs) {
      const {line, cells, why, bar} = rows.get(row.ch);
      const digits = row.vt ? 1 : 0, unit = row.vt ? 'V' : 'W';
      line.classList.toggle('fault', Boolean(row.fault));
      line.classList.toggle('idle', !row.vt && Math.abs(row.value) < 2);
      line.classList.toggle('export', !row.vt && row.value < 0);
      reading(cells.watts, row.fault ? 'Fault' : fmt(row.value, unit, digits));
      text(why, row.fault ? fault(row.fault) : feed.turned().includes(row.ch) ? 'negative, shown as positive' : '');
      if (row.vt) reading(cells.amps, fmt(row.hz, 'Hz', 2));
      else {
        text(cells.amps, fmt(row.amps, '', row.amps < 100 ? 2 : 1));
        cells.amps.classList.toggle('known', row.amps !== null);
        text(cells.pf, fmt(row.pf, '', 2));
        text(cells.va, fmt(row.va));
        text(cells.var, fmt(row.reactive));
        bar.style.width = 100 * Math.abs(row.value) / largest + '%';
      }
    }
    drift();
    show();
  }

  function hover(ch) { hovered = ch; show(); }
  function pin(ch) {
    pinned = pinned === ch ? null : ch;
    show();
    // The open detail line covers the bottom of the window.
    rows.get(ch).line.scrollIntoView({block: 'nearest'});
  }
  function show() {
    const ch = hovered ?? pinned;
    for (const [id, {line, button}] of rows) {
      line.classList.toggle('chosen', id === ch);
      button.setAttribute('aria-pressed', String(id === pinned));
    }
    detail.classList.toggle('open', pinned !== null);
    const row = feed.model.inputs.find(input => input.ch === ch);
    hint.hidden = Boolean(row);
    title.hidden = facts.hidden = !row;
    graph.hidden = !row || row.vt;
    if (!row) {
      const unused = [...Array(15).keys()].filter(id => !rows.has(id));
      text(hint, `Point at or select a channel for its wiring and range.${unused.length ? ` Not in use: ${unused.join(', ')}.` : ''}`);
      return;
    }
    const users = feed.model.outputs.filter(output => output.feeds?.includes(ch)).map(output => output.name);
    const source = {explicit: 'set by hand', inferred: 'from its wiring'}[row.source];
    text(title, `${channel(ch)} ${row.name}`);
    graph.hash = '#/graphs/' + ch;
    sync(facts, [['Range', past ? past.range(row, past.trends.get(ch) || [], past.offset, past.end) : 'No history yet'],
      ['Phase', row.phaseName && [row.phaseName, source].filter(Boolean).join(', ')],
      ['Sensor', row.model],
      ['Voltage from', !row.vt && row.vc != null && channel(row.vc) + (row.shift ? `, ${fmt(row.shift, '', 0, true)}° shift` : '')],
      ['Reactive', !row.vt && row.reactive != null && fmt(row.reactive, 'var')],
      ['Used by', users.length > 4 ? `${users.slice(0, 3).join(', ')} and ${users.length - 3} more` : users.join(', ')]].filter(([, value]) => value),
    ([name]) => el('span', null, el('small', null, name + ' '), el('span')), (span, [, value]) => text(span.lastChild, value));
  }
  return {node, build, update, history(next) {
    past = next;
    for (const row of feed.model.inputs) next.spark(rows.get(row.ch).trend, row, next.trends.get(row.ch) || []);
    show();
  }};
}
