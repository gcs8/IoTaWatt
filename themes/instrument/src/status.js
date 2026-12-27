import {fmt, duration} from '../../_kit/format.js';
import {el, panel, pairs, sync, text, time} from './dom.js';
import {conditions, vitals} from './health.js';

export function mount(root, {feed}) {
  const problems = el('ul', {className: 'problems'}), calm = el('p', {className: 'pad'}), unread = el('p', {className: 'pad quiet'});
  const meter = el('dl'), logs = el('dl'), uploads = el('dl'), none = el('p', {className: 'pad quiet'});
  root.replaceChildren(el('h1', null, 'Health'), el('div', {className: 'health'},
    panel('Warnings', 'wide', problems, calm, unread), panel('Meter', '', meter), panel('Logs', '', logs), panel('Uploads', '', uploads, none)));

  function refresh() {
    const {frame, stats, device, logs: files} = feed;
    if (!frame) return;
    const list = conditions(feed);
    const {heap, rssi, logAge, up, tier} = vitals(feed);
    const card = stats?.sd_ok === false ? 'Unavailable' : stats?.sd_readonly ? 'Read-only' : stats?.sd_ok ? 'Working' : null;
    const silent = [[card, 'the SD card'], [logAge, 'the log age']]
      .filter(([value]) => value === null).map(([, name]) => name);
    sync(problems, list.map(({id, ...rest}) => [id, rest]), () => el('li', null, el('b'), el('p')), (node, [, {level, label, detail}]) => {
      node.className = level;
      text(node.firstChild, label);
      text(node.lastChild, detail);
    });
    text(calm, list.length ? '' : stats ? 'Nothing to report.' : 'No problem in the live readings.');
    text(unread, !stats ? 'The meter\'s statistics have not been read yet, so SD card, log and clock faults are unknown.'
      : silent.length ? `This firmware does not report ${silent.join(', ')}.` : '');
    pairs(meter, [['Firmware', frame.meta.fw || stats?.version || device.info.fw || '—'], ['Up for', duration(up)],
      ['Free memory', heap === null ? '—' : fmt(heap / 1024, 'KiB', 1)], ['Wi-Fi', fmt(rssi, 'dBm')],
      ['Channels per second', fmt(stats?.chanrate, '', 1)], ['Boot tier', tier === 0 ? 'Normal' : fmt(tier)],
      ['Statistics read', feed.statsAt ? time(feed.statsAt) : 'Not yet']]);
    pairs(logs, [['SD card', card || 'Not reported'], ['Last record', logAge === null ? 'Not reported' : duration(logAge) + ' ago'],
      ...(files || []).map(file => [file.id, `${fmt(file.size / 1e6, 'MB', 0)}, every ${duration(file.interval)}`])]);
    const sends = feed.uploads();
    pairs(uploads, [...sends ?? [], ...feed.reads].map(u => [u.name, u.state + (u.lag == null ? '' : `, last sent ${duration(u.lag)} ago`)]));
    text(none, sends?.length || feed.reads.length ? '' : sends ? 'The meter uploads nothing.' : 'Not reported yet.');
  }
  refresh();
  return feed.watch(refresh);
}
