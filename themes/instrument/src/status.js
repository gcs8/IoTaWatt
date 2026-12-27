import {fmt, duration} from '../../_kit/format.js';
import {el, panel, pairs, sync, text, time} from './dom.js';
import {conditions, vitals} from '../../_kit/health.js';
import {docs, since, span} from '../../_kit/status.js';

export function mount(root, {feed}) {
  const problems = el('ul', {className: 'problems'}), calm = el('p', {className: 'pad'}), unread = el('p', {className: 'pad quiet'});
  const meter = el('dl'), network = el('dl'), hidden = el('p', {className: 'pad quiet'}), logs = el('dl'), uploads = el('dl'), none = el('p', {className: 'pad quiet'});
  root.replaceChildren(el('h1', null, 'Health'), el('div', {className: 'health'},
    panel('Warnings', 'wide', problems, calm, unread), panel('Meter', '', meter), panel('Network', '', network, hidden), panel('Logs', '', logs), panel('Uploads', '', uploads, none)));

  function refresh() {
    const {frame, stats, device, logs: files, network: wifi} = feed;
    if (!frame) return;
    const list = conditions(feed);
    const {heap, rssi, logAge, up, tier} = vitals(feed);
    const card = stats?.sd_ok === false ? 'Unavailable' : stats?.sd_readonly ? 'Read-only' : stats?.sd_ok ? 'Working' : null;
    const silent = [[card, 'the SD card'], [logAge, 'the log age']]
      .filter(([value]) => value === null).map(([, name]) => name);
    sync(problems, list.map(({id, ...rest}) => [id, rest]), () => el('li', null, el('b'), el('p'), el('a')), (node, [, {level, label, detail, to: [place]}]) => {
      node.className = level;
      const [name, why, go] = node.children;
      text(name, label);
      text(why, detail);
      // This theme only reads.
      go.hidden = !place || !device.admin && place !== 'recovery';
      go.href = place === 'recovery' ? '/recovery' : '/?ui=classic';
      text(go, place === 'recovery' ? 'Open Recovery' : 'Open the built-in UI');
    });
    text(calm, list.length ? '' : stats ? 'Nothing to report.' : 'No problem in the live readings.');
    text(unread, !stats ? 'The meter\'s statistics have not been read yet, so SD card, log and clock faults are unknown.'
      : silent.length ? `This firmware does not report ${silent.join(', ')}.` : '');
    pairs(meter, [['Firmware', frame.meta.fw || stats?.version || device.info.fw || '—'], ['Up for', duration(up)],
      ['Free memory', heap === null ? '—' : fmt(heap / 1024, 'KiB', 1)],
      ['AC cycles sampled per second', fmt(stats?.chanrate, '', 1)], ['Samples per AC cycle', fmt(stats?.cyclerate)], ['Boot tier', tier === 0 ? 'Normal' : fmt(tier)],
      ['Statistics read', feed.statsAt ? time(feed.statsAt) : 'Not yet'], ['Documentation', docs(frame.meta.fw || stats?.version || device.info.fw)]]);
    pairs(network, [['Signal', fmt(rssi, 'dBm')], ...wifi ? [['Network', wifi.SSID ?? '—'], ['IP address', wifi.IP ?? '—'], ['MAC address', wifi.mac ?? '—'], ['Channel', fmt(wifi.channel)], ['Connected since', since(wifi.connecttime, feed.offset)]] : []]);
    text(hidden, device.admin ? '' : 'Only an admin sees the network name and addresses.');
    pairs(logs, [['SD card', card || 'Not reported'], ['Last record', logAge === null ? 'Not reported' : duration(logAge) + ' ago'],
      ...(files || []).map(file => [file.id, `${span(file, feed.clock(), feed.offset)}. ${fmt(file.size / 1e6, 'MB', 0)}, every ${duration(file.interval)}`])]);
    const sends = feed.uploads();
    pairs(uploads, [...sends ?? [], ...feed.reads].map(u => [u.name, u.state + (u.lag == null ? '' : `, last sent ${duration(u.lag)} ago`)]));
    text(none, sends?.length || feed.reads.length ? '' : sends ? 'The meter uploads nothing.' : 'Not reported yet.');
  }
  refresh();
  return feed.watch(refresh);
}
