// One firmware install. It belongs to no page: it goes on while the reader looks
// at another one, and a second one can't start. What the meter does decides how
// it ends. A broken connection alone is neither success nor failure.
import {exclusive} from './api.js';
import {ask, head, explain, sleep, failure} from './tools-io.js';
import {busy as saving} from './setup-session.js';
import {restarting} from './tools-restart.js';
import {refusal, verdict} from './tools-firmware-model.js';
import {bootOf} from './tools-files-model.js';

const PLACE = 'sf.install', OPEN = 'sf.install.open', RUNNING = ['start', 'send', 'check', 'restart'];
let job, beat, expiry;
const listeners = new Set();
export const current = () => job;
export const installing = () => RUNNING.includes(job?.phase);
export const pending = () => job?.phase === 'unknown';
// Nothing else may change or restart the meter now: Tools and Setup both ask.
export const blocked = () => installing() || elsewhere() || pending();
export const watch = listener => { listeners.add(listener); return () => listeners.delete(listener); };
export const dismiss = () => { if (!installing()) tell(undefined); };
// The reader says that the meter works again, although nothing here can tell how
// the install ended. Without this a meter that never says so locks everything.
export const settle = () => { if (pending() && !elsewhere()) { end('unclear', ''); dismiss(); } };
function tell(next) {
  job = next && {...job, ...next};
  notice();
}

// Other tabs of this browser. Only a time is kept. A hidden tab may write it
// once a minute, and one that was closed must not block the others for long.
export function elsewhere() {
  if (installing()) return false; // it is this one
  let age;
  try { age = Date.now() - Number(localStorage.getItem(PLACE)); } catch { return false; }
  if (!(age >= 0 && age < 90000)) return false;
  // Whoever sees it hears when it runs out. A closed tab doesn't say so.
  clearTimeout(expiry);
  expiry = setTimeout(notice, 90100 - age);
  return true;
}
const claim = () => { try { localStorage.setItem(PLACE, Date.now()); } catch { /* then other tabs don't know */ } };
const hold = event => event.preventDefault(); // a reload would lose the outcome
// What was sent and not settled yet, for a page that is loaded again and for the
// other tabs. Build numbers and times, no secrets. undefined: can't be read here.
function unsettled() {
  try {
    const kept = JSON.parse(localStorage.getItem(OPEN));
    return kept && typeof kept.before === 'string' ? kept : null;
  } catch { return undefined; }
}
const keep = () => { const {name, before, was, mark, wanted, installed} = job; try { localStorage.setItem(OPEN, JSON.stringify({name, before, was, mark, wanted, installed})); } catch { /* then only this page knows */ } };
// Take over what another page left behind, and let go of what another one settled.
function adopt() {
  if (installing()) return;
  const kept = unsettled();
  if (kept && !pending() && !elsewhere()) job = {...kept, phase: 'unknown', text: 'It is not known how the last update ended. The page was closed or loaded again before the meter answered. Look again to find out. Nothing is sent.'};
  else if (kept === null && pending() && job.kept) job = undefined;
  if (kept && pending()) job.kept = true;
}
// Every page here reacts when another tab starts or ends, or was closed on the way.
function notice() {
  adopt();
  for (const listener of [...listeners]) listener(job);
}
adopt();
globalThis.addEventListener?.('storage', notice); // Setup's rule tests have no window
const free = () => { try { localStorage.removeItem(PLACE); } catch { /* as above */ } };
globalThis.addEventListener?.('pagehide', () => { if (installing()) free(); });
function begin() {
  clearInterval(beat);
  claim();
  beat = setInterval(claim, 5000);
  addEventListener('beforeunload', hold);
}
function end(phase, text, more) {
  clearInterval(beat);
  removeEventListener('beforeunload', hold);
  // Only an answer of the meter settles it.
  if (phase !== 'unknown') try { localStorage.removeItem(OPEN); } catch { /* as above */ }
  free();
  tell({phase, text, ...more});
}

// The meter puts a number into the ETag of a file on the card that is new after
// every start. This theme's own list is always there. The mark comes first: a
// restart in between then shows in the numbers that follow.
async function look(timeout) {
  let mark;
  try { mark = bootOf((await head(new URL('theme.json', document.baseURI))).headers); }
  catch (error) { if (error.kind === 'offline') throw error; }
  const {stats} = JSON.parse((await ask('/status?stats', {timeout})).text);
  return {build: stats.build, up: stats.runseconds, version: stats.version, mark};
}
// Something else can hold the queue. Don't wait for it longer than for the meter,
// and don't line up behind it more than once.
let asking;
const peek = timeout => {
  asking ??= look(timeout).finally(() => { asking = undefined; });
  return Promise.race([asking, sleep(2 * timeout).then(() => { throw failure('offline'); })]);
};
// The whole answer, or {lost: true}. fetch can't show the progress of a body.
const transfer = ({file, path, older}) => exclusive(() => new Promise(done => {
  const request = new XMLHttpRequest(), sent = () => tell({phase: 'check'});
  let body = new URLSearchParams({path: path ?? ''});
  if (file) {
    body = new FormData();
    body.append('firmware', file, 'firmware.bin');
    request.upload.onprogress = e => { if (e.lengthComputable && job.phase === 'send') tell({part: e.loaded / e.total}); };
  }
  request.upload.onload = sent;
  request.open('POST', `/update/${file ? 'upload' : 'sd'}${older ? '?older=yes' : ''}`);
  request.setRequestHeader('X-IotaWatt-Update', '1');
  request.setRequestHeader('X-IotaWatt-Request', '1');
  request.timeout = 630000; // the meter allows 600 s for the body
  request.onload = () => done({status: request.status, text: request.responseText.trim(), build: request.getResponseHeader('X-IotaWatt-Build') ?? undefined});
  request.onerror = request.ontimeout = request.onabort = () => done({lost: true});
  request.send(body);
}));

// name is for the screen. wanted is the build in the file, if this page knows it.
export async function install({name, file, path, older, wanted}) {
  if (installing() || elsewhere()) throw failure('conflict', 'Another install is running');
  if (pending()) throw failure('conflict', 'First find out how the last install ended');
  if (saving()) throw failure('conflict', 'Setup is saving. Wait until it has finished');
  if (restarting()) throw failure('conflict', 'The meter is restarting. Wait a minute');
  tell(undefined);
  tell({phase: 'start', name, wanted, part: 0});
  begin();
  try {
    let seen;
    try {
      seen = await peek(15000);
      // Only for admins, also where reading is open. An old login gets renewed
      // here, and not after a megabyte that the meter would throw away.
      await ask('/status?passwords');
      if (!seen.build || typeof seen.up !== 'number') throw failure('busy', '', 503, 30);
    } catch (error) { return end('refused', `Not installed. Nothing was sent. ${explain(error)}`); }
    tell({phase: file ? 'send' : 'check', before: seen.build, was: seen.up, mark: seen.mark, installed: false});
    keep();
    const reply = await transfer({file, path, older});
    if (reply.status && reply.status !== 200) return end('refused', refusal(reply));
    tell({installed: !reply.lost, wanted: wanted ?? reply.build});
    keep();
    await follow();
  } catch (error) { end('unknown', `It is not known whether the firmware was installed. ${error.message}`); }
}

async function follow() {
  tell({phase: 'restart'});
  const {installed, wanted, before} = job, limit = Date.now() + 180000;
  for (let same = 0; Date.now() < limit;) {
    await sleep(4000);
    let seen;
    try { seen = await peek(5000); }
    catch (error) {
      if (!['auth', 'forbidden'].includes(error.kind)) continue;
      return end('unknown', 'The meter answers, but wants the admin login before it says what it runs. Log in, then look again.');
    }
    const found = verdict(job, seen);
    if (found === 'unnamed') return end('unclear', `The meter restarted. Its firmware does not report its build${seen.version ? `, only the version ${seen.version}` : ''}. This page can’t tell whether that is what was sent.`);
    if (found === 'short') {
      // It answers, so it copies no image now. Then a restart is what it needs.
      if (++same < 6) continue;
      return end('unclear', 'It is not known whether the firmware was installed. The meter runs, but it is short of memory and does not say which build. Restart it under Tools. After that this page shows what runs.');
    }
    if (found === 'waiting' || found === 'blind') {
      // It answers one request at a time, so it isn't busy with an image now.
      if (++same < (installed ? 6 : 3)) continue;
      if (found === 'blind' && !installed) return end('unclear', `It is not known whether the firmware was installed. The connection broke, and the meter runs build ${seen.build}, as before. This page can’t tell whether it has restarted. Its messages say it.`);
      // It has done all it will do by itself.
      return installed ? end('unclear', 'The meter said that it installed the firmware, but nothing shows that it has restarted since. Read its messages, then restart it. After that this page shows which build runs.')
        : end('refused', `Not installed. The connection broke on the way. The meter has not restarted and goes on with its old firmware, build ${seen.build}.`);
    }
    const runs = {runs: seen.build};
    if (found === 'proved') return end('done', `Installed. The meter restarted and runs build ${seen.build}, the one that was sent.`, runs);
    if (found === 'same') return end('unclear', `The meter restarted and runs build ${seen.build}, the one that was sent. It ran that before too, and its answer got lost, so this page can’t tell whether it was installed again.`, runs);
    if (found === 'kept') return end('refused', installed ? `The meter accepted the firmware and restarted, but still runs its old build ${before}. Read the messages before you try again.`
      : `Not installed. The connection broke, and the meter restarted with its old firmware, build ${before}.`, runs);
    // The meter is back and asking again would not tell more, so this is over.
    if (found === 'unclear') return end('unclear', `It is not known whether the firmware was installed. The connection broke, and the meter restarted with build ${seen.build}, the one that ran before. The file may hold the same build. The messages of the meter say whether it was installed.`, runs);
    if (found === 'changed') return end('unclear', `The meter runs another build now: ${seen.build}, before it was ${before}. Its answer got lost, so this page can’t tell whether that is what was in the file.`, runs);
    return end('unclear', `The meter runs build ${seen.build}. That is neither its old firmware, ${before}, nor what was sent, ${wanted}.`, runs);
  }
  end('unknown', 'It is not known whether the firmware was installed. The meter has not answered for three minutes. Leave its power on, check the network, then look again. If it never comes back, it needs a USB cable and a computer.');
}
// After 'unknown': the same questions again. Nothing is sent twice.
export async function again() {
  if (!pending() || elsewhere()) return;
  begin();
  await follow();
}
