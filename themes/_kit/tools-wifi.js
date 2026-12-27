import {ask, explain, sleep} from './tools-io.js';
import {el, button, link, field, text, group, swap} from './setup-ui.js';
import {question, status, single, facts} from './tools-ui.js';
import {network, wrong, quality, verdict, hotspot} from './tools-wifi-model.js';

// Direct connections to the meter are HTTP, even behind an HTTPS proxy.
function web(host) {
  const url = new URL(`//${host}/`, location.href);
  url.protocol = 'http';
  return url.href;
}

// A change goes on while the reader looks at another page. Only names, never
// the password.
let trial;
export const forget = () => { trial = undefined; };

export function wifiView(s) {
  const {signal} = s, now = el('div', {}), later = el('div', {class: 'su-actions'}), news = status(), list = el('ul', {class: 'to-networks'}), found = status();
  const run = single(later), leave = status();
  let current = {}, networks = [], shown = {}, meter;
  const read = async timeout => network(JSON.parse((await ask('/status?wifi', {signal, timeout})).text).wifi);

  async function load() {
    try {
      current = await read();
      swap(now, facts(current.name ? [['Network', current.name], ['Signal', `${current.signal} dBm, ${quality(current.signal)}`], ['Channel', String(current.channel)],
        ['IP address', current.ip], ['MAC address', current.mac], ['Connected since', current.since ? new Date(current.since * 1000).toLocaleString() : 'not known, the clock is not set']]
        : [['Network', 'Not reported. The SD card may be missing.']]));
    } catch (error) { if (error.kind !== 'cancelled') swap(now, el('p', {class: 'su-help'}, explain(error)), button('Try again', load)); }
    await instructions();
  }

  // ---- Change ----

  const pick = () => networks.find(n => n.name === name.value);
  const name = text('', () => { shown = {}; sync(); }, {maxLength: 32, autocapitalize: 'none'});
  // Without a way to show it. The field is emptied as soon as it is sent.
  const word = text('', () => { shown = {}; sync(); }, {type: 'password', maxLength: 64, autocomplete: 'new-password'});
  const boxes = [field('Network name', name, {error: () => shown.name, help: 'The meter only sees 2.4 GHz networks. Type the name of a hidden one.'}),
    field('Password', word, {error: () => shown.word, help: () => pick()?.open ? 'This network is open. Leave the password empty.' : 'Leave it empty only for an open network.'})];
  function sync() {
    for (const box of boxes) box.sync();
    for (const b of list.querySelectorAll('button')) b.setAttribute('aria-pressed', String(b.dataset.k === 'net ' + name.value));
  }
  function draw() {
    swap(list, ...networks.map(n => el('li', {}, el('button', {type: 'button', 'data-k': 'net ' + n.name, onclick: () => { name.value = n.name; shown = {}; sync(); word.focus(); }},
      el('b', {}, n.name), el('span', {}, [quality(n.signal), n.open && 'open'].filter(Boolean).join(', ')), el('output', {}, `${n.signal} dBm`)))));
    sync();
  }
  const scan = () => run(async () => {
    found.say('Looking for networks…');
    try {
      for (let tries = 0; tries < 12; tries++) {
        const reply = await ask('/wifi/scan', {signal});
        if (reply.status !== 202) {
          networks = JSON.parse(reply.text).map(n => ({name: n.ssid, signal: n.rssi, open: n.open})).sort((a, b) => b.signal - a.signal);
          draw();
          return found.say(networks.length ? `${networks.length} network${networks.length === 1 ? '' : 's'} found. Choose one or type a name.` : 'No networks found. You can type a name.');
        }
        await sleep(1500, signal);
      }
      found.say('The scan did not finish. Scan again or type the name.', 'warn');
    } catch (error) { if (error.kind !== 'cancelled') found.say(`No scan. ${explain(error)}`, 'warn'); }
  });
  const form = el('form', {class: 'to-form', hidden: true, onsubmit: event => { event.preventDefault(); run(connect); }}, el('div', {class: 'su-actions'}, button('Scan again', scan), found), list, ...boxes,
    el('div', {class: 'su-actions'}, el('button', {type: 'submit', class: 'su-primary', 'data-k': 'Connect'}, 'Connect…')));
  const opener = button('Change network…', () => { opener.hidden = true; form.hidden = false; name.focus(); scan(); });

  async function connect() {
    const to = name.value;
    shown = wrong(to, word.value, pick());
    sync();
    if (shown.name || shown.word) return (shown.name ? name : word).focus();
    if (!await question(s.root, {title: `Connect to “${to}”?`, go: 'Connect', lines: [
      `The meter leaves ${current.name ? `“${current.name}”` : 'its network'} and tries the new one for a minute. If that fails, for example with a wrong password, it goes back by itself.`,
      'It keeps measuring. On the new network its address may change, and this page can’t follow it there.',
      !word.value && 'You entered no password, so this only works if the network is open.']})) return;
    const body = new URLSearchParams([['ssid', to], ['psk', word.value]]);
    word.value = '';
    news.say('Sending…');
    // Leaving can cancel the answer after the meter has accepted the change.
    trial = {from: current, to, meter, sent: Date.now()};
    try { await ask('/wifi', {method: 'POST', body, signal}); }
    catch (error) {
      if (error.kind === 'cancelled') return;
      // Without an answer it may have arrived. Look, but never send it again.
      if (error.kind !== 'offline') {
        trial = undefined;
        return news.say(`Not changed. ${explain(error)} Enter the password again.`, 'warn');
      }
    }
    form.hidden = true;
    watch();
  }

  // Ask at the old address until the meter says where it is.
  async function watch() {
    let lost = false;
    const active = trial, {from, to, sent, meter} = active, limit = Date.now() + 150000;
    const end = (words, level, ...actions) => { trial = undefined; news.say(words, level); swap(later, ...actions); opener.hidden = false; return load(); };
    swap(later);
    opener.hidden = true;
    news.say(`Trying “${to}”. This takes up to a minute and a half. The meter does not answer meanwhile.`);
    try {
      while (Date.now() < limit) {
        await sleep(4000, signal);
        if (trial !== active) return;
        let seen;
        try { seen = await read(5000); }
        catch (error) {
          if (error.kind === 'cancelled' || trial !== active) return;
          if (['auth', 'forbidden'].includes(error.kind)) return news.say(`The meter answers, but wants the admin login before it says more. ${explain(error)}`, 'warn');
          lost = true;
          continue;
        }
        if (trial !== active) return;
        const state = verdict(active, seen, Date.now(), lost);
        if (state === 'joined') return await end(`Connected to “${to}”.`, 'ok');
        if (state === 'back') return await end(`Not connected to “${to}”. The meter went back to “${seen.name}”. Check the name and the password, and that the network is in range.`, 'warn');
        if (state === 'unsure') return await end(`The meter is on “${to}”. ${Date.now() - sent >= 60000 ? 'It took over a minute. ' : ''}It may have gone back to the old password. The messages say “network confirmed” or “trial failed”.`, 'warn', link('Open the messages', '#/tools/messages'));
      }
    } catch { return; } // the reader left. The next visit goes on watching
    if (trial !== active) return;
    const host = meter && /^[a-z\d-]+$/i.test(meter) && web(meter + '.local');
    news.say(`No answer at this address. The meter may have a new address on “${to}”. Join that network and open ${host || 'the address your router shows for it'}. If it isn’t there, check this address again: after a failed try the meter goes back to ${from.name ? `“${from.name}”` : 'the old network'}.`, 'warn');
    swap(later, button('Look here again', watch), host && link(`Open ${meter}.local`, host));
  }

  // ---- Forget ----

  const steps = el('div', {});
  async function instructions() {
    // Board may have stayed open through a rename and restart.
    try { meter = JSON.parse((await ask('/status?device', {signal})).text).device?.name; }
    catch { meter = undefined; }
    steps.replaceChildren(way());
  }
  const way = () => el('ol', {class: 'to-steps'}, el('li', {}, 'With a phone or laptop near the meter, join the Wi-Fi network called ', el('b', {}, 'iota'), ' and a number.'),
    meter ? el('li', {}, 'Its password is ', el('b', {}, hotspot(meter)), hotspot(meter) === meter ? ', the name of this meter. Capitals matter.' : '. Capitals matter.')
      : el('li', {}, 'The name could not be read. The password is the meter’s name if it is 8 to 63 bytes long, otherwise IotaWatt. Capitals matter.'),
    el('li', {}, 'The setup page opens by itself. If not, open ', current.setup ? el('b', {}, web(current.setup)) : 'the gateway address of the hotspot', '.'),
    el('li', {}, 'Enter the admin password if the meter has one, then choose the new network.'));
  const forgetting = el('div', {class: 'su-actions'}, button('Forget Wi-Fi…', () => run(async () => {
    await instructions();
    if (signal.aborted) return;
    if (!await question(s.root, {title: 'Forget the Wi-Fi network?', go: 'Forget Wi-Fi', danger: true, lines: [
      `The meter leaves ${current.name ? `“${current.name}”` : 'the network'} at once and deletes its password. This page, Home Assistant and uploads lose it until someone sets up a network next to the meter:`, way(),
      'It keeps measuring and logging. Copy these steps first if you are not near the meter.']})) return;
    trial = undefined; // forgetting also ends a change under way
    swap(later);
    news.say();
    opener.hidden = false;
    leave.say('Sending…');
    try { await ask('/command?disconnect', {signal}); }
    catch (error) {
      if (error.kind === 'cancelled') return;
      if (error.kind !== 'offline') return leave.say(`Nothing changed. ${explain(error)}`, 'warn');
      leave.say('No answer. The meter has most likely left the network already. Follow the steps above.', 'warn');
      return forgetting.remove();
    }
    leave.say('The meter has left the network. Follow the steps above to connect it again.', 'ok');
    forgetting.remove();
  }), {class: 'su-danger'}));

  const pending = trial;
  opener.hidden = Boolean(pending);
  load().then(() => { if (pending && trial === pending && !signal.aborted) watch(); });
  sync();
  return el('div', {class: 'su-columns'}, el('div', {class: 'su-panel'}, group('Connected to', now), group('Change network', news, later, opener, form)),
    el('div', {class: 'su-panel'}, group('Forget Wi-Fi', el('p', {}, 'For a meter that moves to another place, or before a new router. The meter forgets its network and opens its setup hotspot. To connect it again:'), steps, forgetting, leave)));
}
