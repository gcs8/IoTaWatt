import {duration} from '../../_kit/format.js';
import {$, el, link} from './board.js';

// One line per upload: what it does now, how far it is, and what is wrong.
// The note and the message are text from this page and from the remote server.
let drawn;
export function showUploads(rows, {all, admin, extra = [], missing} = {}) {
  const panel = $('#uploads'), lines = [...rows ?? [], ...extra], active = rows !== undefined && (all || lines.length > 0);
  panel.hidden = !active;
  if (!active) return;
  const age = u => u.last == null ? '' : `Last sent: ${duration(u.lag)} ago`;
  const sign = JSON.stringify([lines.map(u => [u, age(u)]), all, admin, missing]);
  if (sign === drawn) return;
  drawn = sign;
  const kept = panel.contains(document.activeElement) && document.activeElement.hash;
  $('#uploads ul').replaceChildren(...lines.map(u => {
    const row = el('li', el('b', u.name), el('strong', u.state), el('span', age(u)));
    row.dataset.level = u.level;
    if (u.note || u.message) row.append(el('p', [u.note, u.message && `The meter says: ${u.message}`].filter(Boolean).join(' ')));
    if (admin) row.append(Object.assign(link('Change', '#/setup/uploaders/' + u.kind), {ariaLabel: `Change ${u.name}`}));
    return row;
  }));
  $('#uploads>p').textContent = lines.length ? '' : rows ? admin ? 'Nothing is set up.' : 'The meter uploads nothing.' : missing ? 'This firmware does not report its uploads.' : 'Not read yet.';
  $('#uploads .toolbar a').hidden = !admin;
  if (kept) [...panel.querySelectorAll('a')].find(a => a.hash === kept)?.focus({preventScroll: true});
}
