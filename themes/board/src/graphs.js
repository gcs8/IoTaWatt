import {fmt, number} from '../../_kit/format.js';
import {createHistory, column, every, STEPS, stepFor} from '../../_kit/history.js';
import {chart, moment, period, reading, summary, symbol} from '../../_kit/plot.js';
import {el, link} from './board.js';
import css from './graphs.css';

const HOUR = 3600, DAY = 86400;
const RANGES = [['1h', HOUR, '1 h'], ['6h', 6 * HOUR, '6 h'], ['12h', 12 * HOUR, '12 h'], ['1d', DAY, '1 day'],
  ['7d', 7 * DAY, '7 days'], ['30d', 30 * DAY, '30 days'], ['1y', 365 * DAY, '1 year']];
const MOST = 12, SHORTEST = 300, LONGEST = 366 * STEPS[STEPS.length - 1];
const EARLIEST = Date.UTC(2010, 0) / 1000; // no meter is older, and the firmware refuses very old dates
// Units that can be added up. Two voltages in a pile would mean nothing.
const piles = new Set(['Watts', 'VA', 'VAR', 'Wh', 'VARh']);
// What the meter can total over the whole period, and how to show it.
const sums = {Watts: ['Wh', 'kWh'], Wh: ['Wh', 'kWh'], VARh: ['VARh', 'kVARh']};
const energetic = unit => unit === 'Wh' || unit === 'VARh';
const headings = {Watts: 'Power', Volts: 'Voltage', Amps: 'Current', VA: 'Apparent power', VAR: 'Reactive power',
  Hz: 'Frequency', PF: 'Power factor', Wh: 'Energy', VARh: 'Reactive energy'};
// The first series on a phase gets the colour the phase has on the board. The
// rest get others, so that blue always means L2 and never just "the third".
const phases = {A: 'var(--a)', B: 'var(--b)', C: 'var(--c)', AB: 'var(--pair)', BC: 'var(--pair)', CA: 'var(--pair)'};
const others = Array.from({length: MOST}, (_, i) => ({color: `var(--s${i % 6})`, dash: i < 6 ? '' : '2 4'}));

function button(text, onclick, label) {
  const node = Object.assign(el('button', text), {type: 'button', onclick});
  if (label) node.setAttribute('aria-label', label);
  return node;
}
function choice(options, value, label, onchange) {
  const node = el('select', ...options.map(([v, text]) => new Option(text, v, v === value, v === value)));
  node.setAttribute('aria-label', label);
  node.onchange = () => onchange(node.value);
  return node;
}

// Everything that defines the picture is in the address, so that a copied
// link shows the same series and period: s=name~unit~axis, then r (a period
// that ends now) or b and e (UTC seconds), then stack=1.
export function write({series, range, begin, end, stack}) {
  const parts = [];
  if (series.length) parts.push('s=' + series.map(s => [encodeURIComponent(s.name).replace(/~/g, '%7E'), s.unit, s.side].join('~')).join(','));
  parts.push(range ? 'r=' + range : `b=${Math.round(begin)}&e=${Math.round(end)}`);
  if (stack) parts.push('stack=1');
  return '#/graphs?' + parts.join('&');
}
export function parse(hash, now = Infinity) {
  const [path, query = ''] = hash.split('?');
  const values = Object.fromEntries(query.split('&').map(part => part.split('=')));
  const series = (values.s || '').split(',').filter(Boolean).slice(0, MOST).map(part => {
    const [name, unit, side] = part.split('~');
    try { return {name: decodeURIComponent(name), unit, side: side === 'R' ? 'R' : 'L'}; } catch { return null; }
  }).filter((s, i, all) => s && all.findIndex(other => other?.name === s.name && other.unit === s.unit) === i);
  const begin = number(values.b), end = number(values.e);
  const fixed = begin >= EARLIEST && begin <= now - SHORTEST && end - begin >= SHORTEST && end - begin <= LONGEST;
  return {channel: path.split('/')[2], series, stack: values.stack === '1',
    wrong: !fixed && (begin !== null || end !== null), range: fixed ? '' : RANGES.some(([id]) => id === values.r) ? values.r : '1d', ...fixed && {begin, end}};
}

export function mount(root, ctx) {
  const note = el('p', 'Waiting for the input names…');
  let stop, closed = false, timer, turn = 0;
  // Older firmware can deliver readings before it can name them.
  async function start() {
    clearTimeout(timer);
    const mine = ++turn;
    let frame;
    try { frame = await ctx.reader(); } catch { /* The status line of the page says why. */ }
    if (closed || mine !== turn) return;
    stop?.();
    stop = undefined;
    root.replaceChildren(el('style', css), note);
    if (!frame || frame.cfg.startsWith?.('pending:')) {
      timer = setTimeout(start, 10000);
      return;
    }
    note.remove();
    stop = page(root, frame);
  }
  // Another name, formula or scale needs another list and other rows. The
  // address keeps the view.
  addEventListener('boardconfig', start);
  start();
  return () => {
    closed = true;
    removeEventListener('boardconfig', start);
    clearTimeout(timer);
    stop?.();
  };
}

function page(root, frame) {
  const skew = frame.t ? frame.t - Date.now() / 1000 : 0;
  const clock = () => Date.now() / 1000 + skew;
  const history = createHistory({clock, version: frame.version ?? frame.cfg});
  const catalog = [
    ...frame.meta.in.map(i => ({name: i.n, ch: i.ch, role: i.role, phase: phases[i.ph], units: i.t === 'V' ? ['Volts', 'Hz'] : ['Watts', 'Amps', 'VA', 'VAR', 'PF']})),
    ...frame.meta.out.map(o => ({name: o.n, output: true, units: [o.u]}))
  ].filter((item, i, all) => column(item.name, item.units[0]) && all.findIndex(other => other.name === item.name) === i);
  const known = name => catalog.find(item => item.name === name);

  let state, abort, timer, delay = 0, status = '', hint = '', left = 0;
  const energy = new Map(); // column -> {begin, end, wh}
  // A colour stays with its series while others come and go.
  const colors = new Map();
  function paint(series) {
    for (const name of colors.keys()) if (!series.some(s => s.name === name)) colors.delete(name);
    for (const {name} of series) {
      if (colors.has(name)) continue;
      const used = [...colors.values()], phase = known(name).phase;
      colors.set(name, phase && !used.some(style => style.color === phase) ? {color: phase, dash: ''} : others.find(style => !used.includes(style)));
    }
  }

  function read() {
    const next = parse(location.hash, clock());
    hint = next.wrong ? 'The period in this link is not one the meter can show, so this is the last day' : '';
    next.series = next.series.filter(s => known(s.name)?.units.includes(s.unit));
    if (!next.series.length) {
      const power = catalog.filter(item => item.units[0] === 'Watts' && !item.output);
      const mains = power.filter(item => item.role === 'grid');
      const one = catalog.find(item => item.ch !== undefined && String(item.ch) === next.channel);
      next.series = (one ? [one] : mains.length ? mains : power.slice(0, 1)).map(item => ({name: item.name, unit: item.units[0], side: 'L'}));
    }
    // An edited link can put two units on one axis. Keep what fits.
    const kept = [];
    for (const s of next.series) if (fits([...kept, s])) kept.push(s);
    state = {...next, series: kept};
    if (!state.range) state.end = Math.min(state.end, Math.floor(clock()));
    follow();
  }
  function follow() {
    if (!state.range) {
      state.step = stepFor(state.end - state.begin, state.begin, frame.currentFirst);
      return;
    }
    const span = RANGES.find(([id]) => id === state.range)[1];
    state.end = Math.floor(clock());
    const size = stepFor(span, state.end - span, frame.currentFirst);
    state.step = size;
    // Whole cells only. The one in progress counts, so a day is 288, not 289.
    state.begin = size < DAY ? (Math.floor(state.end / size) + 1) * size - span : state.end - span;
  }
  const fits = series => ['L', 'R'].every(side => new Set(series.filter(s => s.side === side).map(s => s.unit)).size < 2);
  const id = s => column(s.name, s.unit);
  const step = () => state.step;
  const points = s => history.view(id(s), step(), state.begin, state.end);

  // Layout, once.
  const message = el('p');
  message.className = 'note';
  message.setAttribute('role', 'status');
  const ranges = el('div', ...RANGES.map(([value, , text]) => Object.assign(button(text, () => change({range: value})), {value})),
    Object.assign(button('Custom', () => { form.hidden = !form.hidden; if (!form.hidden) from.focus(); }), {value: ''}));
  ranges.className = 'switch';
  ranges.setAttribute('role', 'group');
  ranges.setAttribute('aria-label', 'Period');
  const from = Object.assign(el('input'), {type: 'datetime-local', required: true});
  const to = Object.assign(el('input'), {type: 'datetime-local', required: true});
  const form = el('form', el('label', 'From ', from), el('label', 'To ', to), Object.assign(el('button', 'Show'), {type: 'submit'}),
    el('small', 'Times are on the meter\'s clock.'));
  form.hidden = true;
  form.onsubmit = event => {
    event.preventDefault();
    const [begin, end] = [from, to].map(input => { const wall = Date.parse(input.value + 'Z') / 1000; return wall - history.offset(wall - history.offset(wall)); });
    from.setCustomValidity(begin > clock() - SHORTEST ? 'Choose a start at least five minutes ago.'
      : begin >= EARLIEST ? '' : 'Choose a start after 2009.');
    to.setCustomValidity(!(end - begin >= SHORTEST) ? 'Choose an end at least five minutes after the start.'
      : end - begin > LONGEST ? 'Choose a period of at most seven years.' : '');
    if (form.reportValidity()) place(begin, end);
  };
  from.oninput = to.oninput = () => { from.setCustomValidity(''); to.setCustomValidity(''); };
  const stack = button('Stack', () => change({stack: !state.stack}));
  const moves = el('div', button('◀', () => pan(-0.5), 'Earlier'), button('−', () => zoom(2), 'Zoom out'),
    button('+', () => zoom(0.5), 'Zoom in'), button('▶', () => pan(0.5), 'Later'));
  moves.className = 'switch';
  moves.setAttribute('role', 'group');
  moves.setAttribute('aria-label', 'Move the period');
  const save = button('CSV', download, 'Download these readings as CSV');
  const box = el('div');
  const plot = chart(box);
  box.addEventListener('keydown', event => {
    const action = {'+': () => zoom(0.5), '=': () => zoom(0.5), '-': () => zoom(2),
      ...event.shiftKey && {ArrowLeft: () => pan(-0.5), ArrowRight: () => pan(0.5)}}[event.key];
    if (!action || event.ctrlKey || event.metaKey || event.altKey) return;
    event.preventDefault();
    action();
  });
  const body = el('tbody');
  const stats = el('table', el('caption', 'Series'), el('thead', el('tr', ...['Series', 'Unit', 'Axis', 'Lowest', 'Highest', 'Average', 'Net energy', '']
    .map(text => Object.assign(el('th', text), {scope: 'col'})))), body);
  const scroll = el('div');
  scroll.className = 'values';
  scroll.tabIndex = 0;
  const readings = el('details', el('summary', 'Readings as a table'), scroll);
  readings.ontoggle = table;
  const filter = Object.assign(el('input'), {type: 'search', placeholder: 'Filter', oninput: pick});
  filter.setAttribute('aria-label', 'Filter series');
  const choices = el('div');
  const circuits = catalog.filter(item => item.units[0] === 'Watts' && !item.output && (item.role || 'circuit') === 'circuit');
  const count = el('summary');
  const picker = el('details', count, el('div', filter,
    button('All circuits', everything)), choices);
  picker.className = 'panel picker';
  picker.open = !matchMedia('(max-width: 960px)').matches;
  const main = el('section', el('div', ranges, moves, stack, save), form, box, message, stats, readings);
  main.className = 'panel main';
  main.firstChild.className = 'toolbar';
  const title = el('h2', 'Graphs');
  const grid = el('div', picker, main);
  grid.className = 'graphs';
  root.append(title, grid);

  function change(next) {
    state = {...state, ...next};
    follow();
    window.history.replaceState(null, '', write(state));
    message.textContent = '';
    delay = 0;
    status = hint = '';
    draw();
    fetch(300);
  }
  // A fixed period: long enough, not too long, not in the future.
  function place(begin, end) {
    const span = Math.min(LONGEST, Math.max(SHORTEST, end - begin));
    const last = Math.min(clock(), Math.max(end, EARLIEST + span));
    change({range: '', begin: last - span, end: last});
  }
  function pan(part) {
    const span = state.end - state.begin;
    place(state.begin + part * span, state.end + part * span);
  }
  function zoom(factor) {
    const middle = (state.begin + state.end) / 2, half = (state.end - state.begin) * factor / 2;
    place(middle - half, middle + half);
  }
  function select(begin, end) {
    const extra = Math.max(0, SHORTEST - (end - begin)) / 2;
    place(begin - extra, end + extra);
  }
  function everything() {
    if (!circuits.length) {
      status = 'No input has the circuit role';
      return draw();
    }
    change({stack: true, series: circuits.slice(0, MOST).map(item => ({name: item.name, unit: 'Watts', side: 'L'}))});
    if (circuits.length > MOST) {
      hint = `These are the first ${MOST} of ${circuits.length} circuits`;
      draw();
    }
  }
  function edit(series, refusal) {
    if (fits(series)) return change({series});
    status = refusal;
    draw();
  }
  function add(item) {
    if (state.series.length >= MOST) {
      status = `At most ${MOST} series at once. Each one adds work for the meter.`;
      return draw();
    }
    const unit = item.units[0];
    const side = ['L', 'R'].find(s => fits([...state.series, {unit, side: s}]));
    if (!side) {
      status = `Both axes are in use (${[...new Set(state.series.map(s => symbol(s.unit)))].join(' and ')}). Remove the series of one unit first.`;
      return draw();
    }
    change({series: [...state.series, {name: item.name, unit, side}]});
  }

  const period5 = () => [Math.ceil(state.begin / 5) * 5, Math.floor(Math.min(state.end, clock()) / 5) * 5];
  // The energy of the period, if it was read less than `age` seconds ago.
  // While the period follows the clock, the previous answer stays up until
  // the next one arrives.
  const totalOf = s => sums[s.unit] && column(s.name, sums[s.unit][0]);
  function total(id, age, shift = 0) {
    const [begin, end] = period5(), known = energy.get(id);
    return known && Math.abs(known.begin - begin) <= shift && Math.abs(known.end - end) <= age ? known : null;
  }
  // The meter answers one short query at a time. Totals follow the rows.
  function fetch(wait = 0) {
    clearTimeout(timer);
    abort?.abort();
    const {signal} = abort = new AbortController();
    timer = setTimeout(async () => {
      try {
        const {begin, end, series} = state;
        if (series.length) {
          const ids = [...new Set(series.map(id))];
          const load = () => history.load({ids, step: step(), begin, end, signal, progress(count) {
            if (!count) return; // Decide whether to try minute rows before showing an empty graph.
            left = count;
            draw();
          }});
          await load();
          if (signal.aborted) return;
          // Without log dates, try History once before reporting an empty graph.
          if (!frame.currentFirst && step() < 60 && series.every(s => points(s).every(p => p.v === null))) {
            state.step = 60;
            await load();
            if (signal.aborted) return;
          }
          const wanted = [...new Set(series.map(totalOf).filter(Boolean))].filter(id => !total(id, state.range ? 60 : 0));
          if (wanted.length) {
            left = 1;
            draw();
            const span = period5();
            const {values} = await history.totals(wanted, ...span, signal);
            wanted.forEach((id, i) => energy.set(id, {begin: span[0], end: span[1], wh: values[i]}));
          }
        }
        if (signal.aborted) return;
        left = delay = 0;
        status = '';
        draw();
        if (state.range) timer = setTimeout(() => { follow(); fetch(); }, 1000 * Math.max(60, history.patience(step())));
      } catch (error) {
        if (signal.aborted) return;
        left = 0;
        if (['auth', 'forbidden'].includes(error.kind)) status = 'The meter asks for a login before it shows history. Reload the page to log in.';
        else if (error.kind === 'refused') status = 'The meter refused this query. Choose another period, or reload the page if names have changed.';
        else {
          delay = Math.min(900, Math.max(2 * delay, 15, error.retryAfter || 0));
          status = `${error.kind === 'busy' ? 'The meter is busy' : 'The meter did not answer'}. Trying again in ${delay} s.`;
          timer = setTimeout(fetch, 1000 * delay);
        }
        draw();
      }
    }, wait);
  }

  function draw() {
    const {begin, end, series, stack: piled} = state;
    paint(series);
    const size = step();
    const local = t => t + history.offset(t);
    const data = series.map(s => ({...s, ...colors.get(s.name), ...s.side === 'R' && {dash: '6 4'},
      pile: piled && s.side === 'L' && piles.has(s.unit), points: points(s)}));
    const kinds = [data.some(s => !energetic(s.unit)) && `${every(size)} averages`, data.some(s => energetic(s.unit)) && `energy per ${every(size)}`].filter(Boolean).join(', ');
    const text = period(local(begin), local(Math.min(end, clock())));
    const all = data.flatMap(s => s.points.map(p => p.v));
    const empty = series.length && !left && all.length && all.every(v => v === null);
    box.hidden = !series.length;
    plot.draw({begin, end, step: size, offset: history.offset, series: data, stack: piled, zoom: select,
      label: `${series.map(s => `${s.name} in ${symbol(s.unit)}`).join(', ')}, ${text}, ${kinds}`});
    for (const node of ranges.children) node.setAttribute('aria-pressed', String(node.value === state.range));
    stack.disabled = data.filter(s => s.side === 'L' && piles.has(s.unit)).length < 2;
    stack.setAttribute('aria-pressed', String(Boolean(piled) && !stack.disabled));
    // A blank in the file means no record, so wait until every row is here.
    save.disabled = left > 0 || all.includes(undefined) || !all.some(Number.isFinite);
    const wall = t => new Date(local(t) * 1000).toISOString().slice(0, 16);
    if (document.activeElement !== from && document.activeElement !== to) {
      from.value = wall(begin);
      to.value = wall(Math.min(end, clock()));
    }
    const axes = ['L', 'R'].map(side => data.find(s => s.side === side)).filter(s => s && !plot.zero(s.side));
    const gaps = all.filter(v => v === null).length;
    const heap = data.filter(s => s.pile).map(s => known(s.name));
    const lines = [`${text} · ${kinds}`,
      left && `Reading the logs, ${left} ${left === 1 ? 'request' : 'requests'} to go`,
      empty ? 'The meter has no history for this period' : gaps && 'Gaps are times the meter did not record',
      axes.length && `The ${axes.map(s => symbol(s.unit)).join(' and ')} axis does not start at zero`,
      heap.length > 1 && heap.some(item => item.role === 'grid' || item.output) && 'Mains and outputs can include the circuits stacked with them',
      hint, status].filter(Boolean);
    const said = series.length ? lines.map(line => line.replace(/\.$/, '')).join('. ') + '.' : 'Choose a series.';
    if (message.textContent !== said) message.textContent = said;
    rows(data);
    pick();
    if (readings.open) table();
  }

  function rows(data) {
    if (body.contains(document.activeElement) && document.activeElement.matches('select') && left) return;
    const place = [...body.querySelectorAll('select,button')].indexOf(document.activeElement);
    body.replaceChildren(...data.map((s, i) => {
      const item = known(s.name);
      const {min, max, mean} = summary(s.points, state.begin, Math.min(state.end, clock()));
      const swatch = el('i');
      swatch.style.background = s.color;
      const others = state.series.filter((_, j) => j !== i);
      const update = next => edit(state.series.map((old, j) => j === i ? {...old, ...next} : old), 'Each axis shows one unit. Remove the other series from that axis first.');
      const unit = item.units.length > 1 ? choice(item.units.map(u => [u, symbol(u)]), s.unit, `Unit for ${s.name}`, value => {
        const side = [s.side, 'L', 'R'].find(place => fits([...others, {unit: value, side: place}]));
        update({unit: value, side: side || s.side});
      }) : symbol(s.unit);
      const axis = choice([['L', 'Left'], ['R', 'Right']], s.side, `Axis for ${s.name}`, side => update({side}));
      const sum = totalOf(s) && total(totalOf(s), 1200, state.range ? step() : 0);
      const cells = [reading(min, s.unit), reading(max, s.unit), energetic(s.unit) ? '—' : reading(mean, s.unit),
        sum === null ? '…' : sum ? fmt(sum.wh === null ? null : sum.wh / 1000, sums[s.unit][1], 2) : '—'];
      const names = ['Lowest', 'Highest', 'Average', 'Net energy'];
      return el('tr', Object.assign(el('th', swatch, s.name), {scope: 'row'}), el('td', unit), el('td', axis),
        ...cells.map((text, j) => { const cell = el('td', text); cell.dataset.name = names[j]; return cell; }),
        el('td', button('×', () => change({series: others}), `Remove ${s.name}`)));
    }));
    if (place >= 0) [...body.querySelectorAll('select,button')][place]?.focus();
    stats.hidden = !data.length;
  }

  function pick() {
    count.textContent = `Series · ${state.series.length} of ${catalog.length}`;
    const text = filter.value.trim().toLowerCase();
    const groups = new Map();
    for (const item of catalog) {
      if (text && !item.name.toLowerCase().includes(text)) continue;
      const unit = item.units[0];
      if (!groups.has(unit)) groups.set(unit, []);
      groups.get(unit).push(item);
    }
    const active = choices.contains(document.activeElement) ? document.activeElement.value : null;
    const place = choices.scrollTop;
    choices.replaceChildren(...[...groups].map(([unit, items]) => {
      const legend = el('legend', `${headings[unit] || unit} · ${symbol(unit)}`);
      return el('fieldset', legend, ...items.map(item => {
        const index = state.series.findIndex(s => s.name === item.name);
        const box = Object.assign(el('input'), {type: 'checkbox', value: item.name, checked: index >= 0});
        box.onchange = () => index >= 0 ? change({series: state.series.filter((_, i) => i !== index)}) : add(item);
        const swatch = el('i');
        if (index >= 0) swatch.style.background = colors.get(item.name).color;
        return el('label', box, swatch, el('span', item.name), ...item.output ? [el('small', 'output')] : []);
      }));
    }), ...groups.size ? [] : [el('p', catalog.length ? 'No series with that name.' : 'No inputs or outputs to show. ', catalog.length ? '' : link('Return to Board', '#/'))]);
    choices.scrollTop = place;
    if (active !== null) [...choices.querySelectorAll('input')].find(input => input.value === active)?.focus();
  }

  const cells = () => {
    const lists = state.series.map(points);
    return (lists[0] || []).map((cell, i) => ({t: cell.t, values: lists.map(list => list[i]?.v)}));
  };
  function table() {
    if (!readings.open) return scroll.replaceChildren();
    const size = step();
    scroll.replaceChildren(el('table', el('thead', el('tr', el('th', 'Start'), ...state.series.map(s => el('th', `${s.name}, ${symbol(s.unit)}`)))),
      el('tbody', ...cells().map(({t, values}) => el('tr', Object.assign(el('th', moment(t + history.offset(t), size)), {scope: 'row'}),
        ...values.map((v, i) => el('td', Number.isFinite(v) ? reading(v, state.series[i].unit) : v === null ? 'No data' : 'Not read')))))));
  }
  // From the rows on screen, without another query. Empty means no reading.
  function download() {
    // Some spreadsheets run a cell as a formula even after leading blanks.
    const quote = text => /^\s*[-=+@]/.test(text) ? `"'${text.replace(/"/g, '""')}"`
      : /^[\w .()/:-]*$/.test(text) ? text : `"${text.replace(/"/g, '""')}"`;
    const wall = t => new Date((t + history.offset(t)) * 1000).toISOString().slice(0, 19);
    const text = [['Local time', 'Unix time', ...state.series.map(s => `${s.name} (${symbol(s.unit)})`)].map(quote).join(','),
      ...cells().map(({t, values}) => [wall(t), t, ...values.map(v => v ?? '')].join(','))].join('\r\n') + '\r\n';
    const url = URL.createObjectURL(new Blob([text], {type: 'text/csv'}));
    const file = link('', url);
    file.download = `${(frame.meta.name || 'meter').replace(/[^\w-]+/g, '-')}-${wall(state.begin).slice(0, 16).replace(':', '')}-${every(step()).replace(' ', '')}.csv`;
    file.click();
    setTimeout(() => URL.revokeObjectURL(url), 10000);
  }

  function moved() {
    if (!/^#\/graphs(?:[/?]|$)/.test(location.hash)) return;
    read();
    draw();
    fetch();
  }
  addEventListener('hashchange', moved);
  read();
  draw();
  fetch();
  return () => {
    removeEventListener('hashchange', moved);
    clearTimeout(timer);
    abort?.abort();
    plot.close();
    history.close();
  };
}
