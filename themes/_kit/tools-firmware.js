import {ask, head, explain} from './tools-io.js';
import {el, button, link, field, text, toggle, group, note, swap} from './setup-ui.js';
import {question, status, single, facts} from './tools-ui.js';
import {MAX, image, unwanted, key, policy, accepts, choices, applied} from './tools-firmware-model.js';
import {rules, bytes, raw} from './tools-files-model.js';
import {install, again, settle, current, installing, elsewhere, watch, dismiss} from './tools-install.js';

const day = date => date.toLocaleDateString([], {dateStyle: 'medium'});
const update = {method: 'POST', headers: {'X-IotaWatt-Update': '1'}};
let picked = ''; // a file that was chosen on the Files page
export const pick = path => { picked = path; };
export const forget = () => { picked = ''; };

export function firmwareView(s) {
  const {signal} = s, root = el('div', {class: 'su-access-body to-stack'}), run = single(root);
  let rule, file; // what the meter accepts, and what is in the chosen file

  // ---- What runs, and the install that is under way ----

  const running = el('div', {}), news = status(), bar = el('progress', {max: 1, 'aria-label': 'Upload'}), clock = el('span', {class: 'su-help'});
  const steps = {start: 'Asking the meter…', send: 'Sending the file', check: 'The meter checks the file and stores it. It does not measure or answer meanwhile', restart: 'Waiting for the meter to restart'};
  const lead = el('div', {class: 'su-actions'}), panel = el('div', {class: 'su-panel su-blank to-install', hidden: true}, el('h3', {}, 'Update'), news, bar, clock, lead);
  let shown, since;
  const tick = setInterval(() => { if (installing()) clock.textContent = `${Math.round((Date.now() - since) / 1000)} s in this step. Keep this page open and the power on.`; }, 1000);
  function progress(job) {
    cover();
    panel.hidden = !job;
    if (job?.phase === 'send' && job.part) bar.value = job.part; else bar.removeAttribute('value');
    if (job?.phase !== shown) {
      shown = job?.phase;
      since = Date.now();
      const on = installing();
      bar.hidden = !on;
      clock.textContent = '';
      if (job) news.say(on ? `${job.name}: ${steps[job.phase]}…`.replace('……', '…') : job.text, on ? 'info' : job.phase === 'done' ? 'ok' : 'warn');
      lead.replaceChildren(...!job || on ? [] : [job.phase === 'unknown' && button('Look again', () => run(again), {class: 'su-primary'}),
        job.phase === 'unknown' && button('The meter runs again, end this…', () => run(finish)),
        job.phase === 'done' && button('Load this page again', () => location.reload(), {class: 'su-primary'}),
        job.phase !== 'done' && link('Open the messages', '#/tools/messages'), ['refused', 'unclear'].includes(job.phase) && button('Close', dismiss)].filter(Boolean));
      if (!on) load();
      sync();
    }
  }

  async function finish() {
    if (await question(s.root, {title: 'End this update?', go: 'End it', danger: true, lines: [`It is not known whether ${current()?.name ?? 'the firmware'} was installed, or which firmware runs now. This page stops asking.`,
      'Do this only if the meter works again: it answers and measures. If it is still copying the firmware, a restart can stop it for good. Then it needs a USB cable and a computer.',
      'Nothing is sent to the meter now. Afterwards Setup and Tools can change and restart it again.']})) settle();
  }

  // ---- Install ----

  const chosen = status(), about = el('div', {}), older = {}, sure = status();
  const input = el('input', {type: 'file', accept: '.bin', 'data-k': 'image', 'aria-label': 'Firmware file', onchange: () => run(read)});
  const old = id => toggle('Allow an older build', false, on => { older[id] = on; }, 'Without this the meter refuses firmware that was built before the one it runs.');
  async function read() {
    const [one] = input.files;
    file = undefined;
    about.replaceChildren();
    chosen.say();
    if (!one) return;
    const data = one.size <= MAX && new Uint8Array(await one.arrayBuffer());
    const found = data ? image(data) : {problem: 'This file is too large for firmware of this meter.'};
    if (found.problem) return chosen.say(`${found.problem} Nothing was sent.`, 'warn');
    file = {...found, name: one.name, data: new Blob([data])}; // what was checked, whatever happens to the file on the disk
    about.replaceChildren(facts([['Build', found.build + (found.build === running.dataset.build ? ', the one that runs now' : '')], ['Made on', found.date ? day(found.date) : 'not in the file'], ['Signed', found.signed ? 'yes, the meter checks by whom' : 'no'], ['Size', bytes(one.size)]]));
    const no = unwanted(found, rule);
    if (no) chosen.say(no, 'warn');
  }
  const danger = () => ['The meter does not measure while it takes the file and restarts. The logs keep a gap of a minute or more.',
    'Leave the power on until this page says that it is done. If the power fails while the meter copies the new firmware, in the seconds after the restart, it does not start any more. Then it needs a USB cable and a computer.',
    rule?.mode === 'unsigned' && 'The meter accepts any firmware at the moment, so nobody checks who made this one.'];
  const go = job => install(job).catch(error => sure.say(`Not started. ${explain(error)}`, 'warn'));
  const fromHere = () => run(async () => {
    if (!file) { chosen.say('Choose a firmware file first.', 'warn'); return input.focus(); }
    const no = unwanted(file, rule), {data, name, build, date} = file;
    if (no) return chosen.say(`${no} Nothing was sent.`, 'warn');
    if (!await question(s.root, {title: `Install build ${build}${date ? ` of ${day(date)}` : ''}?`, go: 'Install', lines: danger()})) return;
    await go({name, file: data, wanted: build, older: older.here});
  });
  const place = field('File on the card', text(picked, () => sure.say(), {placeholder: '/firmware.bin'}), {help: 'The whole path. Copy the file to the card with a computer: over the network the meter takes only small files.'});
  const fromCard = () => run(async () => {
    const box = place.querySelector('input'), path = box.value.trim();
    const wrong = text => { sure.say(text, 'warn'); box.focus(); };
    if (!/^\/.+\.bin$/i.test(path) || !rules(path).read) return wrong('Enter the path of a .bin file on the card, for example /firmware.bin.');
    sure.say('Looking for the file…');
    let size;
    try { ({size} = await head(raw(path), signal)); }
    catch (error) { return error.kind === 'cancelled' ? undefined : wrong(error.status === 404 ? 'There is no such file on the card.' : `Not started. ${explain(error)}`); }
    if (size < 4128 || size > MAX) return wrong(`This file has ${bytes(size)}, which can’t be firmware for this meter.`);
    sure.say();
    if (!await question(s.root, {title: `Install ${path}?`, go: 'Install', lines: ['This page can’t look into a file on the card. The meter checks it and then says which build it is.', ...danger()]})) return;
    await go({name: path, path, older: older.card});
  });

  // ---- Which firmware the meter takes ----

  const now = el('div', {}), said = status(), rest = el('div', {class: 'to-form'});
  let want = 'signed', also = false;
  const pem = el('input', {type: 'file', accept: '.pem,.pub,.key,.txt', 'data-k': 'pem', 'aria-label': 'Public key'}), print = el('p', {class: 'su-help to-print'});
  let own; // {pem, print}
  pem.onchange = () => run(async () => {
    own = undefined;
    print.textContent = '';
    said.say();
    const [one] = pem.files;
    if (!one) return;
    const found = one.size > 65536 ? {problem: 'This isn’t a public key file.'} : key(await one.text());
    if (found.problem) { pem.value = ''; return said.say(found.problem, 'warn'); }
    own = found;
    print.textContent = `Fingerprint, SHA-256 ${found.print}`;
  });
  const pin = el('div', {class: 'to-form'}, el('p', {class: 'su-help'}, 'Choose the public key, a PEM file. The private key stays with you.'), pem, print,
    toggle('Also accept firmware signed by this project', false, on => { also = on; }, 'Without this you have to sign every update yourself, also the official ones.'));
  function rulesNow() {
    const [words, level] = accepts(rule);
    now.replaceChildren(el('p', {class: 'su-says', 'data-level': level}, words), ...rule.pin ? [el('p', {class: 'su-help to-print'}, `Your key has the fingerprint, SHA-256 ${rule.pin}`)] : [],
      ...rule.mode === 'locked' && rule.card ? [note('Switch the meter off and put the card into a computer. Copy trust.a and trust.b in /iotawatt back from a backup, or delete both to start again with “Only from this project”. Leave the other files alone.', 'warn')] : []);
    const all = Object.entries(choices).filter(([id]) => id !== 'once' || !rule.lasting);
    if (!all.some(([id]) => id === want)) want = 'signed';
    pin.hidden = want !== 'pinned';
    swap(rest, el('div', {class: 'su-cards', role: 'radiogroup', 'aria-label': 'Which firmware the meter installs'}, ...all.map(([id, [title, line]]) => el('label', {},
      el('input', {type: 'radio', name: 'to-rule', value: id, checked: id === want, 'data-k': 'rule' + id, onchange: () => { want = id; pin.hidden = id !== 'pinned'; said.say(); }}), el('span', {}, el('b', {}, title), el('small', {}, line))))),
    pin, el('div', {class: 'su-actions'}, button('Change the rule…', () => run(change))));
    rest.hidden = rule.mode === 'locked' || rule.mode === undefined;
    sync();
  }
  const send = fields => ask('/update/mode', {...update, body: new URLSearchParams(fields)});
  // One rule from the first question to the last check. What the reader clicks
  // meanwhile must not change what was confirmed.
  async function change() {
    if (want === 'pinned' && !own) { said.say('Choose your public key first.', 'warn'); return pem.focus(); }
    const chosen = {want, also, mine: own};
    rest.inert = true;
    try { await decide(chosen); } finally { rest.inert = false; }
  }
  async function decide({want, also, mine}) {
    const [title, line] = choices[want];
    if (!await question(s.root, {title: `${title}?`, go: 'Change the rule', danger: ['once', 'lasting'].includes(want), lines: [line, want === 'pinned' && `Its fingerprint is SHA-256 ${mine.print}. Compare it with your own.`, rule.pin && want !== 'once' && !(want === 'pinned' && mine.print === rule.pin) && 'The key that is stored now is forgotten.']})) return;
    if (want === 'lasting' && !await question(s.root, {title: 'Really for good?', go: 'Never check again', danger: true, lines: ['This stays so after a restart and a power cut, until someone changes it here. For a single install, 15 minutes are enough.']})) return;
    said.say('Changing the rule…');
    let problem, lost, had;
    try {
      if (want === 'signed') await send({mode: 'signed'});
      else if (want === 'pinned') await send([['mode', 'pinned'], ['pem', mine.pem], ...also ? [['also_release', 'yes']] : []]);
      else {
        // What this page knows can be old: the 15 minutes may be over, or someone
        // else changed the rule. The first request also starts the time again.
        const fresh = policy(JSON.parse((await ask('/status?update')).text));
        had = fresh.window;
        if (!fresh.lasting) await send({mode: 'unsigned'});
        if (want === 'lasting' && !fresh.lasting) await send({mode: 'unsigned', persistent: 'yes', confirm: 'unsigned'});
      }
    } catch (error) {
      lost = error.kind === 'offline';
      problem = error.status === 423 ? 'The meter needs an admin password for this.' : error.status === 503 ? 'The meter could not store it. Check the SD card.' : error.status === 400 ? 'The meter did not accept the key.' : explain(error);
    }
    // Whatever it answered: what counts is the rule it has now.
    if (!await load()) return said.say(`It is not known which rule is in force. ${lost ? '' : problem ?? ''} Load this page again to see it.`, 'warn');
    if (want === 'once' && problem && had && rule.window) return said.say(`It is not known whether the 15 minutes started again. ${problem} Try again before you install.`, 'warn');
    if (applied(rule, want, mine?.print, also)) {
      own = undefined;
      pem.value = print.textContent = '';
      return said.say(`Changed. ${accepts(rule)[0]}`, 'ok');
    }
    said.say(`Not changed as you wanted. ${problem ?? ''} The rule above is in force.`, 'warn');
  }

  // ---- The page ----

  const body = el('div', {class: 'su-columns'}, el('div', {class: 'su-panel'}, group('Firmware', running),
    group('Install a file from this computer', input, about, chosen, old('here'), el('div', {class: 'su-actions'}, button('Install…', fromHere, {class: 'su-primary', 'data-act': ''}))),
    group('Install a file from the SD card', place, old('card'), sure, el('div', {class: 'su-actions'}, button('Install from the card…', fromCard, {'data-act': ''}))),
    group('Before you start', el('p', {}, 'Save the configuration under ', link('Backup', '#/tools/backup'), '. Settings and logs on the card stay as they are during an update.'))),
  el('div', {class: 'su-panel'}, group('Which firmware the meter installs', now, said, rest)));
  const unlocked = el('div', {class: 'su-panel su-blank', hidden: true}), other = el('div', {class: 'su-panel su-blank', hidden: true}, el('h3', {}, 'Another tab installs firmware'),
    el('p', {}, 'Wait until it has finished and knows how it ended. If that tab is closed, this page is free again after a minute and a half.'));
  let open = false;
  function cover() {
    const taken = elsewhere(), back = !other.hidden && !taken;
    other.hidden = !taken;
    unlocked.hidden = taken || !open;
    body.hidden = taken || open;
    if (taken) for (const dialog of s.root.querySelectorAll('dialog')) dialog.close(); // its question is out of date
    if (back && !installing()) load(); // another build may run now
  }
  function sync() {
    const stop = current() && (installing() || current().phase === 'unknown');
    body.inert = Boolean(stop);
    for (const b of body.querySelectorAll('[data-act]')) b.disabled = Boolean(stop) || !rule || rule.mode === 'locked' || rule.mode === undefined;
  }
  async function load() {
    // Not the statistics: they cost the meter much more. Older firmware names its
    // build only there, and an install asks for them when it starts.
    const read = async path => JSON.parse((await ask(path, {signal})).text);
    let reply, about;
    try {
      reply = await read('/status?update&passwords');
      try { about = await read('/api/v1/info'); }
      catch (error) { if (error.status !== 404) throw error; about = {fw: 'Older firmware'}; }
    }
    catch (error) {
      if (error.kind !== 'cancelled' && !installing()) running.replaceChildren(note(`Not read. ${explain(error)}`, 'warn'), button('Try again', () => run(load)));
      return false;
    }
    const {passwords} = reply;
    running.dataset.build = about.build ?? '';
    running.replaceChildren(facts([['Runs now', [about.product, about.fw].filter(Boolean).join(' ')], ['Build', about.build]]));
    // Anyone could replace the firmware then, so the meter refuses all of this.
    open = passwords?.admin === false;
    if (open) unlocked.replaceChildren(el('h3', {}, 'Set an admin password first'), el('p', {}, 'The meter takes firmware only from someone who logs in. Without a password anyone in your network, or a web site that you have open, could replace it.'),
      facts([['Build', about.build]]), el('div', {class: 'su-actions'}, link('Set a password', '#/setup/passwords')));
    cover();
    rule = policy(reply);
    rulesNow();
    return true;
  }
  root.append(panel, unlocked, other, body);
  place.sync();
  const stop = watch(progress);
  signal.addEventListener('abort', () => { stop(); clearInterval(tick); });
  if (current()) { progress(current()); if (!installing()) return root; }
  sync();
  if (!installing()) load();
  return root;
}
