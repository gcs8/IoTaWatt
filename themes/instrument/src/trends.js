import {every} from '../../_kit/history.js';
import {chart, paths, period, summary, svg, timeOfDay} from '../../_kit/plot.js';
import {fmt} from '../../_kit/format.js';
import plotStyle from '../../_kit/plot.css';
import style from './trends.css';
import {el, text} from './dom.js';
import {follow, HOURS} from './logs.js';

// Loaded after the first readings are on screen.
document.head.append(el('style', null, plotStyle + style));

// History of the current configuration, or the reason why there is none.
export function open(feed) {
  const {frame, model, stats, device} = feed;
  if (frame.legacy && frame.cfg.startsWith('pending:')) return 'Waiting for the channel names';
  if (device.info.tier || frame.h?.tier || stats?.tier || stats?.safe_mode) return 'No history during a restricted boot';
  if (stats?.sd_ok === false) return 'No history without the SD card';
  return follow({clock: feed.clock, version: feed.version(), inputs: model.inputs, selected: model.selected});
}

const watts = value => Math.abs(value) >= 1000 ? fmt(value / 1000, 'kW', 2) : fmt(value, 'W', value && Math.abs(value) < 10 ? 1 : 0);
const small = (value, row) => row.vt ? fmt(value, 'V', 1) : watts(value);
export const hour = (at, offset) => timeOfDay(at + offset(at));

// The numbers behind a row's trend.
export function range(row, cells, offset, end) {
  const {min, max, peak} = summary(cells);
  if (min === null) return 'No history yet';
  const local = t => t + offset(t);
  return `${small(min, row)} to ${small(max, row)}, highest at ${hour(peak, offset)}. ${period(local(cells[0].t), local(end))}, ${every(cells[0].next - cells[0].t)} averages`;
}

// A row's trend on its own scale. The scale covers at least a tenth of the
// reading and 10 W, or 2 V, so noise stays small.
export function spark(box, row, cells) {
  const {min, max} = summary(cells);
  const known = cells.filter(cell => Number.isFinite(cell.v)).length;
  let [graph, high, low] = box.children;
  if (!graph) {
    graph = svg('svg', {viewBox: '0 0 100 40', preserveAspectRatio: 'none', 'aria-hidden': true}, svg('path', {class: 'area'}), svg('path', {class: 'line'}));
    box.append(graph, high = el('small'), low = el('small'));
  }
  const top = Math.max(Math.abs(min), Math.abs(max));
  const idle = known > 1 && !row.vt && top < 10 && max - min < 5;
  box.classList.toggle('flat', idle || known < 2);
  text(high, known > 1 ? small(max, row) : 'No history');
  text(low, known > 1 ? small(min, row) : 'yet');
  const span = Math.max(max - min, row.vt ? 2 : 10, row.vt ? 0 : top / 10), middle = (min + max) / 2;
  const from = cells[0]?.t, to = cells[cells.length - 1]?.next;
  const {line, area} = known > 1 ? paths(cells, cell => 100 * ((cell.t + cell.next) / 2 - from) / (to - from),
    idle ? () => 37 : v => 20 - 34 * (v - middle) / span, 40) : {line: '', area: ''};
  graph.firstChild.setAttribute('d', idle ? '' : area);
  graph.lastChild.setAttribute('d', line);
}

export function totals(host, caption) {
  const plot = chart(host);
  return {
    close: plot.close,
    draw({begin, end, step, offset, total}, scope) {
      const {min, max, peak} = summary(total);
      const local = t => t + offset(t);
      const span = period(local(begin), local(end));
      const facts = min === null ? 'no readings yet' : `lowest ${watts(min)}, highest ${watts(max)} at ${hour(peak, offset)}`;
      text(caption, `${span}, ${every(step)} averages, ${facts}`);
      plot.draw({begin, end, step, offset, label: `Total power, ${scope}, ${span}, ${facts}`,
        series: [{name: '', unit: 'W', color: 'var(--accent)', points: total}]});
    }
  };
}
