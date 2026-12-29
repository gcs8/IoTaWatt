import {fmt, duration} from '../../_kit/format.js';
import {since, span} from '../../_kit/status.js';
import {bytes} from '../../_kit/tools-files-model.js';
import {$, el, link, list} from './board.js';

// Where to put something right.
const places = {
  recovery: () => ['Open Recovery', '/recovery'],
  inputs: ch => ch === undefined ? ['Open Inputs', '#/setup/inputs'] : ['Open the input', '#/setup/inputs/' + ch],
  uploads: kind => ['Open the upload', '#/setup/uploaders/' + kind],
  integrators: () => ['Open Integrators', '#/setup/integrators'],
  passwords: () => ['Set a password', '#/setup/passwords'],
  device: () => ['Open Device', '#/setup/device'],
  update: () => ['Open the built-in UI', '/?ui=classic'],
};

// Names only, so the dashboard stays calm. Drawn again only when they change,
// because a screen reader announces it.
let named = '';
export function showFlags(flags) {
  const sign = JSON.stringify(flags.map(f => [f.label, f.level]));
  if (sign === named) return;
  named = sign;
  $('#alerts').replaceChildren(...flags.map(({label, level}) => {
    const item = link(label, '#/status');
    item.dataset.level = level;
    return item;
  }));
}

const item = (level, label, detail, [place, at] = []) => {
  const row = el('li', el('b', label), el('p', detail));
  row.dataset.level = level;
  if (place === 'rotation') {
    // Show the instructions here. A direct GET can rotate the logs without a prompt.
    row.append(el('details', el('summary', 'How to start new logs'),
      'Back up the card and make room for new logs. The meter keeps Current, History and configured integration logs as .ahead files and restarts.',
      el('div', 'With an admin password, open this address on the meter and confirm:'), el('code', '/command?rotatelogs=yes')));
  } else if (place === 'files') {
    for (const folder of at) row.append(' ', link(folder, '#/tools/files' + folder));
  } else if (place) row.append(link(...places[place](at)));
  return row;
};
const group = (title, pairs, ...more) => el('section', el('h3', title), el('dl', ...list(pairs)), ...more);

// The page is built again only if a line comes or goes. Otherwise only the texts
// that differ change, so a selection and the focus survive.
let built, texts;
export function showStatus(page, data, saved) {
  const {flags, notes, meter, network, signal, admin, logs, sums, card, age, clock, offset} = data;
  const size = log => fmt(log.size / 1e6, 'MB', 1);
  const links = f => admin || f.to[0] === 'recovery' ? f.to : [];
  const wrong = [...flags.map(f => [f.level, f.label, f.detail, links(f)]), ...notes.map(note => ['info', ...note])];
  if (admin && saved?.count) {
    const {count, total, folders, listed} = saved;
    wrong.push(['warn', `${listed ? '' : 'At least '}${count} set-aside log${count === 1 ? '' : 's'} · ${bytes(total) || 'size unknown'}`,
      'The meter never removes these logs. They can fill the card. In Tools, Files, download any you need, then delete them. For large logs, use a card reader.', ['files', folders]]);
  } else if (admin && saved && !saved.listed) wrong.push(['info', 'Set-aside logs not checked', 'Check the SD card under Tools, Files.', ['files', ['/iotawatt']]]);
  const parts = [['Meter', meter],
    ['Network', [['Signal', signal], ...network ? [['Network', network.SSID ?? '—'], ['IP address', network.IP ?? '—'], ['MAC address', network.mac ?? '—'],
      ['Channel', fmt(network.channel)], ['Connected since', since(network.connecttime, offset)]] : []]],
    ['Card and logs', [['SD card', card], ['Last record', age === '—' ? age : age + ' ago'],
      ...(logs ?? []).map((l, at) => {
        const sum = at > 1 && sums?.find(i => i.name === l.id);
        return sum ? [`Integrator ${l.id}`, `${sum.state} · ${size(l)}`] : [l.id, `${span(l, clock, offset)} · ${size(l)} · ${duration(l.interval)} interval`];
      }),
      // One that can't open its log is not among the logs.
      ...(sums ?? []).filter(i => !logs?.some(l => l.id === i.name)).map(i => [`Integrator ${i.name}`, i.state])]]];
  const now = [...wrong.map(([, , detail]) => detail), ...parts.flatMap(([, pairs]) => pairs.map(([, value]) => value))];
  const shape = JSON.stringify([wrong.map(([level, label, , to]) => [level, label, to]), parts.map(([title, pairs]) => [title, pairs.map(([name]) => name)]), admin]);
  if (shape !== built || !page.contains(texts?.[0])) {
    built = shape;
    const kept = page.contains(document.activeElement) && document.activeElement.hash + document.activeElement.textContent;
    const groups = el('div', ...parts.map(([title, pairs]) => group(title, pairs, ...title === 'Network' && !admin ? [el('p', 'Only an admin sees the network name and addresses.')] : [])));
    groups.className = 'status';
    const items = el('ul', ...wrong.map(parts => item(...parts)));
    page.replaceChildren(el('h2', 'Device status'), wrong.length ? items : el('p', 'Nothing to report.'), groups);
    texts = [...items.querySelectorAll('p'), ...groups.querySelectorAll('dd')];
    if (kept) [...page.querySelectorAll('a')].find(a => a.hash + a.textContent === kept)?.focus({preventScroll: true});
  }
  now.forEach((value, i) => { if (texts[i].textContent !== String(value)) texts[i].textContent = value; });
}
