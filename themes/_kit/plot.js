// Time charts with readable axes, drawn as SVG. No library: a chart here is a
// few paths, two scales and one readout.
import {fmt} from './format.js';

// The theme checks allow no literal URL, not even the SVG namespace.
let space;
export function svg(tag, attrs = {}, ...children) {
  space ||= Object.assign(document.createElement('div'), {innerHTML: '<svg></svg>'}).firstChild.namespaceURI;
  const node = document.createElementNS(space, tag);
  for (const [key, value] of Object.entries(attrs)) node.setAttribute(key, value);
  node.append(...children);
  return node;
}

// The smallest height of an axis. A 1 % wobble must look like one. Units
// without an entry in `floating` always include zero.
const spans = {W: 100, VA: 100, VAR: 100, A: 1, V: 10, Hz: 0.5, PF: 1};
const floating = new Set(['V', 'Hz']);
export const short = {Watts: 'W', Volts: 'V', Amps: 'A'};
export const symbol = unit => short[unit] || unit;
const digits = {W: 0, VA: 0, VAR: 0, A: 1, V: 1, Hz: 2, PF: 2};

export function reading(value, unit) {
  const name = symbol(unit);
  const fine = !digits[name] && value && Math.abs(value) < 10 ? 1 : 0;
  return fmt(value, name === 'PF' ? '' : name, fine || (digits[name] ?? 1));
}

export function ticks(low, high, count) {
  const raw = (high - low) / Math.max(1, count);
  const power = 10 ** Math.floor(Math.log10(raw));
  const step = [1, 2, 5, 10].map(n => n * power).find(n => n >= raw * 0.75);
  const from = Math.floor(low / step + 1e-9), to = Math.ceil(high / step - 1e-9);
  return Array.from({length: to - from + 1}, (_, i) => Number(((from + i) * step).toPrecision(12)));
}

// The same number of steps as the other axis, so that both share the grid.
function matched(low, high, steps) {
  for (let power = 10 ** Math.floor(Math.log10((high - low) / steps)); ; power *= 10) {
    for (const n of [1, 2, 2.5, 5]) {
      const size = n * power, from = Math.floor(low / size + 1e-9);
      if ((from + steps) * size >= high - size * 1e-9) return Array.from({length: steps + 1}, (_, i) => Number(((from + i) * size).toPrecision(12)));
    }
  }
}

// Round limits around the values. Voltage and frequency float around their
// nominal value, so callers must say where such an axis begins.
export function scale(values, unit, count = 4, steps = 0) {
  const name = symbol(unit);
  const known = values.filter(Number.isFinite);
  let low = known.length ? Math.min(...known) : 0, high = known.length ? Math.max(...known) : 0;
  const minimum = spans[name] ?? 1;
  if (floating.has(name) && known.length) {
    const extra = Math.max(0, minimum - (high - low)) / 2;
    low -= extra;
    high += extra;
  } else {
    low = Math.min(0, low);
    high = Math.max(0, high);
    if (high - low < minimum) {
      if (high > 0 || !low) high = low + minimum; else low = high - minimum;
    }
  }
  const marks = steps ? matched(low, high, steps) : ticks(low, high, count);
  const kilo = ['W', 'VA', 'VAR'].includes(name) && Math.max(Math.abs(marks[0]), marks[marks.length - 1]) >= 2000;
  const step = (marks[1] - marks[0]) / (kilo ? 1000 : 1);
  const places = Math.min(3, [0, 1, 2, 3].find(d => Math.abs(step * 10 ** d - Math.round(step * 10 ** d)) < 1e-6) ?? 3);
  const suffix = name === 'PF' ? '' : (kilo ? 'k' : '') + name;
  return {low: marks[0], high: marks[marks.length - 1], marks, zero: marks[0] <= 0 && marks[marks.length - 1] >= 0,
    label: value => fmt(kilo ? value / 1000 : value, suffix, places)};
}

// Wall-clock text. `wall` is UTC seconds plus the meter's offset.
const format = options => {
  const f = new Intl.DateTimeFormat(undefined, {timeZone: 'UTC', ...options});
  return wall => f.format(wall * 1000).replace(/[\u202f\u00a0]/g, ' ');
};
const hour = format({hour: 'numeric'}), minute = format({hour: 'numeric', minute: '2-digit'}),
  second = format({hour: 'numeric', minute: '2-digit', second: '2-digit'}),
  day = format({month: 'short', day: 'numeric'}), month = format({month: 'short'}), year = format({year: 'numeric'}),
  weekday = format({weekday: 'short', month: 'short', day: 'numeric'}), full = format({year: 'numeric', month: 'short', day: 'numeric'});
const DAY = 86400;
export function moment(wall, step = 60) {
  if (step >= DAY) return `${weekday(wall)}, ${year(wall)}`;
  return `${weekday(wall)}, ${(step < 60 ? second : minute)(wall)}`;
}
export const timeOfDay = wall => minute(wall);
export function period(begin, end) {
  if (Math.floor(begin / DAY) === Math.floor(end / DAY)) return `${weekday(begin)}, ${minute(begin)} to ${minute(end)}`;
  if (end - begin > 60 * DAY) return `${full(begin)} to ${full(end)}`;
  return `${weekday(begin)}, ${minute(begin)} to ${weekday(end)}, ${minute(end)}`;
}

const units = [10, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800, 14400, 21600, 43200, DAY, 2 * DAY, 7 * DAY, 14 * DAY];
// Ticks on round times of the meter's clock: {t, text, strong}.
export function clockTicks(begin, end, offset, count) {
  const result = [];
  const raw = (end - begin) / Math.max(1, count);
  const add = (wall, text, strong) => {
    const guess = wall - offset(wall);
    const t = wall - offset(guess);
    if (t >= begin && t <= end) result.push({t, text, strong});
  };
  const from = begin + offset(begin), to = end + offset(end);
  const unit = units.find(u => u >= raw);
  if (unit) {
    const shift = unit === 7 * DAY || unit === 14 * DAY ? 4 * DAY : 0; // weeks start on Sunday
    for (let wall = Math.ceil((from + shift) / unit) * unit - shift; wall <= to; wall += unit) {
      const midnight = wall % DAY === 0;
      add(wall, midnight ? day(wall) : (unit < 60 ? second : wall % 3600 ? minute : hour)(wall), midnight && unit < DAY);
    }
    return result;
  }
  const months = [1, 2, 3, 6, 12, 24].find(n => n * 30 * DAY >= raw) || 60;
  const first = new Date(from * 1000);
  for (let index = Math.floor((first.getUTCFullYear() * 12 + first.getUTCMonth()) / months) * months; ; index += months) {
    const wall = Date.UTC(Math.floor(index / 12), index % 12) / 1000;
    if (wall > to) return result;
    add(wall, index % 12 && months < 12 ? month(wall) : year(wall), !(index % 12));
  }
}

// Pieces of line and area. A gap ends the piece: nothing is drawn across
// time the meter did not record. A lone reading becomes a dot.
export function pieces(points) {
  const runs = [];
  let run;
  for (const point of points) {
    if (!Number.isFinite(point.v)) { run = undefined; continue; }
    if (!run) runs.push(run = []);
    run.push(point);
  }
  return runs;
}
const at = n => n.toFixed(1);
export function paths(points, x, y, floor) {
  let line = '', area = '';
  for (const run of pieces(points)) {
    const base = p => at(p.base === undefined ? floor : y(p.base));
    const top = run.map(p => `${at(x(p))},${at(y(p.v))}`);
    line += 'M' + top.join('L') + (run.length === 1 ? 'h0' : '');
    if (run.length > 1) {
      area += 'M' + top.join('L') + 'L' + run.slice().reverse().map(p => `${at(x(p))},${base(p)}`).join('L') + 'Z';
    }
  }
  return {line, area};
}

// Sum the series of a stack from the zero line, up and down separately. If
// one part is missing the sum is unknown, so the whole stack has a gap.
export function stacked(list) {
  const up = [], down = [];
  const whole = list[0]?.points.map((_, i) => list.every(s => Number.isFinite(s.points[i]?.v))) || [];
  return list.map(series => ({...series, points: series.points.map((p, i) => {
    if (!whole[i]) return {...p, raw: p.v, v: p.v === undefined ? undefined : null};
    const pile = p.v < 0 ? down : up;
    const base = pile[i] || 0;
    pile[i] = base + p.v;
    return {...p, raw: p.v, base, v: pile[i]};
  })}));
}

// The first and last cell can reach outside the period. For the mean, each
// counts with the part inside.
export function summary(points, begin = -Infinity, end = Infinity) {
  let min = Infinity, max = -Infinity, sum = 0, time = 0, last = null, peak;
  for (const {t, next, v} of points) {
    if (!Number.isFinite(v)) continue;
    if (v > max) { max = v; peak = t; }
    min = Math.min(min, v);
    const part = Math.max(0, Math.min(next, end) - Math.max(t, begin));
    sum += v * part;
    time += part;
    last = v;
  }
  return last !== null ? {min, max, mean: time ? sum / time : last, last, peak} : {min: null, max: null, mean: null, last: null};
}

let charts = 0;
// Draws into `host`, which sets the size in CSS. Call the returned draw()
// with {begin, end, step, offset, series, label, stack, zoom}. Each series is
// {name, unit, color, side, dash, points: [{t, next, v}]}. zoom(begin, end)
// makes dragging select a range.
export function chart(host) {
  const id = 'plot' + ++charts;
  const picture = svg('svg', {'aria-hidden': true});
  const tip = document.createElement('div');
  tip.className = 'tip';
  tip.setAttribute('role', 'status');
  host.classList.add('plot');
  host.tabIndex = 0;
  host.setAttribute('role', 'group');
  host.setAttribute('aria-roledescription', 'chart');
  host.replaceChildren(picture, tip);
  let data, frame, cursor = null, shown = '', drag = null;

  function render() {
    const width = host.clientWidth, height = host.clientHeight;
    if (!data || !width) return;
    const size = parseFloat(getComputedStyle(host).fontSize);
    const {begin, end, offset, step} = data;
    let series = data.series;
    if (data.stack) {
      const pile = stacked(series.filter(s => s.pile));
      series = series.map(s => s.pile ? pile.shift() : s);
    }
    const bottom = height - size * 1.9, top = size * 0.8;
    const axes = {};
    for (const side of ['L', 'R']) {
      const own = series.filter(s => (s.side || 'L') === side);
      if (own.length) axes[side] = {...scale(own.flatMap(s => s.points.map(p => p.v)), own[0].unit, Math.max(2, Math.min(8, (bottom - top) / (size * 3.6))), (axes.L?.marks.length || 1) - 1), own};
    }
    const room = axis => axis ? Math.max(...axis.marks.map(m => axis.label(m).length)) * size * 0.62 + size : size * 0.6;
    const left = room(axes.L), right = width - room(axes.R);
    const xt = t => left + (right - left) * (t - begin) / (end - begin);
    const x = p => Math.min(right, Math.max(left, xt((p.t + p.next) / 2)));
    const defs = svg('defs'), grid = svg('g', {class: 'grid'}), text = svg('g', {class: 'text'}), marks = svg('g');
    defs.append(svg('clipPath', {id: id + 'c'}, svg('rect', {x: left - 1, y: 0, width: right - left + 2, height: bottom + 1})));
    for (const [side, axis] of Object.entries(axes)) {
      axis.y = v => bottom - (bottom - top) * (v - axis.low) / (axis.high - axis.low);
      const main = side === 'L' || !axes.L;
      for (const mark of axis.marks) {
        const y = axis.y(mark);
        if (main) grid.append(svg('line', {x1: left, x2: right, y1: y, y2: y, class: mark === 0 ? 'zero' : ''}));
        text.append(svg('text', {x: side === 'L' ? left - size * 0.5 : right + size * 0.5, y: y + size * 0.35,
          'text-anchor': side === 'L' ? 'end' : 'start'}, axis.label(mark)));
      }
    }
    const shown = clockTicks(begin, end, offset, (right - left) / (size * 7.5));
    for (const {t, text: label, strong} of shown) {
      const spot = xt(t);
      grid.append(svg('line', {x1: spot, x2: spot, y1: top, y2: bottom, class: strong ? 'day' : ''}));
      const half = label.length * size * 0.31;
      if (spot + half > width || spot - half < 0) continue;
      text.append(svg('text', {x: spot, y: height - size * 0.5, 'text-anchor': 'middle', class: strong ? 'day' : ''}, label));
    }
    series.forEach((s, i) => {
      const axis = axes[s.side || 'L'];
      const floor = axis.y(Math.min(axis.high, Math.max(axis.low, 0)));
      const {line, area} = paths(s.points, x, axis.y, floor);
      // A fill down to an axis that does not start at zero would exaggerate.
      if (area && (s.pile && data.stack || axis.zero && series.length < 4)) {
        const fill = s.pile && data.stack ? 'flat' : 'fade';
        if (fill === 'fade') {
          defs.append(svg('linearGradient', {id: id + i, x1: 0, x2: 0, y1: top, y2: bottom, gradientUnits: 'userSpaceOnUse'},
            svg('stop', {offset: 0, 'stop-color': s.color, 'stop-opacity': 0.3}), svg('stop', {offset: 1, 'stop-color': s.color, 'stop-opacity': 0.03})));
        }
        marks.append(svg('path', {d: area, class: fill, fill: fill === 'fade' ? `url(#${id + i})` : s.color}));
      }
      marks.append(svg('path', {d: line, class: 'line', stroke: s.color, ...(s.dash && {'stroke-dasharray': s.dash})}));
    });
    marks.setAttribute('clip-path', `url(#${id}c)`);
    const hover = svg('g', {class: 'hover'});
    picture.setAttribute('viewBox', `0 0 ${width} ${height}`);
    picture.replaceChildren(defs, grid, marks, text, hover);
    frame = {left, right, top, bottom, width, x, xt, axes, series, hover, size,
      time: spot => begin + (end - begin) * Math.min(1, Math.max(0, (spot - left) / (right - left)))};
    // Stay on the moment being read while the period moves on.
    if (cursor !== null) {
      const index = series[0]?.points.findIndex(p => p.t === cursor) ?? -1;
      if (index < 0) hide(); else show(index, false);
    }
  }

  // The readout is the same for the pointer, touch and the keyboard.
  function show(index, move = true) {
    const points = frame?.series[0]?.points;
    if (!points?.length) return hide();
    const place = Math.max(0, Math.min(points.length - 1, index));
    const {t} = points[place];
    if (move && t === cursor) return;
    cursor = t;
    const spot = frame.x(points[place]);
    frame.hover.replaceChildren(svg('line', {x1: spot, x2: spot, y1: frame.top, y2: frame.bottom}));
    const title = document.createElement('b');
    title.textContent = moment(t + data.offset(t), data.step);
    const rows = frame.series.map(s => {
      const p = s.points[place];
      const raw = p.raw === undefined ? p.v : p.raw;
      if (Number.isFinite(p.v)) frame.hover.append(svg('circle', {cx: spot, cy: frame.axes[s.side || 'L'].y(p.v), r: frame.size * 0.3, fill: s.color}));
      const row = document.createElement('span');
      const swatch = document.createElement('i');
      swatch.style.background = s.color;
      const value = document.createElement('strong');
      value.textContent = Number.isFinite(raw) ? reading(raw, s.unit) : raw === null ? 'no data' : 'not read';
      row.append(swatch, frame.series.length > 1 || s.name ? s.name + ' ' : '', value);
      return row;
    });
    const pile = data.stack ? frame.series.filter(s => s.pile).map(s => s.points[place]) : [];
    if (pile.length > 1 && pile.every(p => Number.isFinite(p.v))) {
      const sum = document.createElement('span'), value = document.createElement('strong');
      value.textContent = reading(pile.reduce((total, p) => total + p.raw, 0), frame.series.find(s => s.pile).unit);
      sum.append('Total ', value);
      rows.push(sum);
    }
    const said = [title, ...rows].map(node => node.textContent).join('\n');
    if (said !== shown) {
      // Announce what the reader asked for. A live value also changes, but
      // hearing it every few seconds would drown out everything else.
      tip.setAttribute('aria-live', move ? 'polite' : 'off');
      tip.replaceChildren(title, ...rows);
      shown = said;
    }
    tip.classList.add('on');
    const wide = tip.offsetWidth;
    const beside = spot + 14 + wide > frame.width ? spot - 14 - wide : spot + 14;
    tip.style.transform = `translate(${Math.max(0, Math.min(frame.width - wide, beside))}px,${frame.top}px)`;
  }
  function hide() {
    cursor = null;
    shown = '';
    frame?.hover.replaceChildren();
    tip.classList.remove('on');
  }
  function near(event) {
    const spot = event.clientX - host.getBoundingClientRect().left;
    const t = frame.time(spot);
    const points = frame.series[0]?.points || [];
    const index = points.findIndex(p => p.next > t);
    return {t, spot, index: index < 0 ? points.length - 1 : index};
  }
  host.onpointerdown = event => {
    if (!frame || event.button) return;
    if (data.zoom && event.pointerType === 'mouse') {
      drag = near(event);
      host.setPointerCapture(event.pointerId);
    }
    show(near(event).index);
  };
  host.onpointermove = event => {
    if (!frame) return;
    const spot = near(event);
    show(spot.index);
    frame.hover.querySelector('.range')?.remove();
    if (drag && Math.abs(spot.spot - drag.spot) > 6) {
      const [a, b] = [drag.t, spot.t].sort((p, q) => p - q).map(frame.xt);
      frame.hover.append(svg('rect', {x: a, y: frame.top, width: b - a, height: frame.bottom - frame.top, class: 'range'}));
    }
  };
  host.onpointerup = event => {
    const start = drag;
    drag = null;
    if (!start || !frame) return;
    const stop = near(event);
    if (Math.abs(stop.spot - start.spot) > 6) {
      hide();
      data.zoom(Math.min(start.t, stop.t), Math.max(start.t, stop.t));
    }
  };
  host.onpointercancel = () => { drag = null; };
  host.onpointerleave = event => { if (!drag && event.pointerType === 'mouse' && host !== document.activeElement) hide(); };
  host.onblur = hide;
  host.addEventListener('keydown', event => {
    if (!frame || event.altKey || event.ctrlKey || event.metaKey || event.shiftKey) return;
    const count = frame.series[0]?.points.length || 0;
    const here = frame.series[0]?.points.findIndex(p => p.t === cursor) ?? -1;
    const now = cursor === null || here < 0 ? count : here;
    const next = {ArrowLeft: now - 1, ArrowRight: now + 1, PageUp: now - 12, PageDown: now + 12, Home: 0, End: count - 1}[event.key];
    if (next === undefined && event.key !== 'Escape') return;
    event.preventDefault();
    if (next === undefined) hide(); else show(next);
  });
  const observer = new ResizeObserver(render);
  observer.observe(host);

  return {
    draw(next) {
      data = next;
      host.setAttribute('aria-label', `${data.label}. Use the left and right arrow keys to read values.`);
      render();
    },
    // Whether the axis on that side ('L' or 'R') includes zero. True without one.
    zero: side => frame?.axes[side]?.zero ?? true,
    close() { observer.disconnect(); }
  };
}
