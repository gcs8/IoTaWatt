// What a firmware file is, which one the meter takes, and what its answers after
// an install prove. No page code. Follows updateImage.h and updateTrust.h.
import {sha256} from './sha256.js';

const LEAST = 0x1020, MOST = 1044464;
export const MAX = MOST + 516; // with the largest signature
const crcs = Int32Array.from({length: 256}, (_, n) => { let c = n << 24; for (let i = 0; i < 8; i++) c = c << 1 ^ (c < 0 ? 0x04c11db7 : 0); return c; });

// The same checks as the meter, before anything is sent. The meter still
// decides, and only it can check the signature. Returns {build, date, signed}
// or {problem}. build is what the meter will report as its own.
export function image(data) {
  const bad = problem => ({problem}), view = new DataView(data.buffer, data.byteOffset, data.byteLength), {length} = data;
  if (length < LEAST || length > MAX || data[0] !== 0xe9 || data[0x1000] !== 0xe9) return bad('This isn’t a firmware file for this meter.');
  const size = view.getUint32(0x1010, true), extra = length - size;
  if (size < LEAST || size > MOST || extra < 0) return bad('This file is incomplete, or it isn’t firmware for this meter.');
  if (extra && (extra < 260 || extra > 516 || view.getUint32(length - 4, true) !== extra - 4)) return bad('This file is incomplete: its signature is damaged.');
  let crc = -1, stamp = 0;
  for (let i = 0; i < size; i++) crc = crc << 8 ^ crcs[crc >>> 24 ^ (i < 0x1010 || i >= 0x1018 ? data[i] : 0)];
  if (crc >>> 0 !== view.getUint32(0x1014, true)) return bad('This file is damaged. Download it again.');
  for (let i = 0; i + 8 <= size; i += 4) {
    if (view.getUint32(i, true) !== 0x31545749 || view.getUint32(i + 4, true) !== 0x21444942) continue;
    if (stamp) return bad('This file is damaged: it names two builds.');
    stamp = i + 8;
  }
  const signed = extra > 0;
  // Made without this project's tools. The meter then goes by the checksum.
  if (!stamp) return {build: sha256(data.subarray(0, size)).slice(0, 8), signed, foreign: true};
  if (stamp + 16 > size) return bad('This file is damaged: its build number can’t be read.');
  const text = String.fromCharCode(...data.subarray(stamp + 4, stamp + 16)), build = text.split('\0')[0], date = view.getUint32(stamp, true);
  if (!date || !build || !text.endsWith('\0') || !/^[A-Za-z\d+-]+$/.test(build)) return bad('This file is damaged: its build number can’t be read.');
  return {build, date: new Date(1000 * date), signed};
}
// Would the meter refuse it by its policy? Sending takes minutes, so say it first.
export const unwanted = (file, policy) => policy?.mode === 'unsigned' ? undefined
  : file.foreign ? 'This firmware has no build number of this project. The meter takes it only while it accepts any firmware.'
    : !file.signed ? 'This firmware is not signed. The meter takes it only while it accepts any firmware.' : undefined;

// ---- The owner's own key ----

// Each has a sign that base64 lacks. A bare word can turn up in any good key.
const hidden = /PRIVATE KEY|PuTTY-User|BEGIN PGP/i;
const RSA = [0x06, 0x09, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01];
// The first and last line, put together so that no check takes this for a key.
const line = word => '-'.repeat(5) + word + ' PUBLIC KEY' + '-'.repeat(5), first = line('BEGIN'), last = line('END');
// {pem, print} or {problem}. Nothing that could be a private key passes, also
// not one that somebody put between the lines of a public one.
export function key(text) {
  const bad = problem => ({problem}), usual = bad('This isn’t a public RSA key in PEM form. Such a file starts with a line that says BEGIN PUBLIC KEY.');
  if (hidden.test(text)) return bad('This looks like a private key. It was not sent. Keep it secret, and choose the public key that belongs to it.');
  const pem = text.trim(), body = pem.startsWith(first) && pem.endsWith(last) ? pem.slice(first.length, -last.length) : '';
  if (!/^[A-Za-z\d+/=\r\n]+$/.test(body)) return usual;
  let der;
  try { der = Uint8Array.from(atob(body.replace(/\s/g, '')), c => c.charCodeAt(0)); } catch { return usual; }
  let at = 0;
  const open = tag => { // enter an element and return its length, or -1
    if (der[at++] !== tag) return -1;
    let n = der[at++];
    if (n > 127) { const more = n & 127; n = 0; for (let i = 0; i < more && i < 4; i++) n = 256 * n + der[at++]; }
    return at + n <= der.length ? n : -1;
  };
  if (open(0x30) < 0) return usual;
  if (der[at] === 2) return bad('This looks like a private key with a changed first line. It was not sent. Choose the public key.');
  const kind = open(0x30), after = at + kind;
  if (kind < 0 || !RSA.every((x, i) => der[at + i] === x)) return bad('The meter takes only RSA keys, and this is another kind.');
  at = after;
  if (open(3) < 0 || der[at++] !== 0 || open(0x30) < 0) return usual;
  let size = open(2);
  if (size > 0 && der[at] === 0) { at++; size--; }
  if (size < 256 || size > 512 || der[at] < 128) return bad('The key needs 2048 to 4096 bits.');
  at += size;
  if (open(2) !== 3 || der[at] !== 1 || der[at + 1] || der[at + 2] !== 1 || at + 3 !== der.length) return bad('The meter takes only keys with the usual exponent, 65537.');
  if (pem.length > 1023) return bad('The key file is longer than the 1,023 characters the meter can store. Leave out comments and extra lines.');
  return {pem, print: sha256(der)};
}

// ---- The policy ----

export const policy = s => ({mode: s.update_mode, window: s.update_window === true, lasting: s.update_persistent_unsigned === true, pin: s.update_pin, also: s.update_also_release === true, release: s.update_release_key !== false, card: s.stats?.sd_ok !== false}); // it adds stats by itself without a card
// [what it accepts, level]
export function accepts(p) {
  if (p.mode === 'signed') return p.release ? ['Only firmware signed by this project.', 'ok'] : ['Nothing: only signed firmware, but no key of the project is built in.', 'warn'];
  if (p.mode === 'pinned') return [p.also ? 'Only firmware signed with your key or by this project.' : 'Only firmware signed with your key.', 'ok'];
  if (p.mode === 'unsigned') return [p.lasting ? 'Any firmware, also after a restart. Whoever has the admin login can install anything.' : 'Any firmware, for at most 15 minutes or until a restart. Then the old rule is back.', 'warn'];
  if (p.mode === 'locked' && p.card === false) return ['Nothing: the SD card is missing or not ready. Check the card, then load this page again.', 'warn'];
  if (p.mode === 'locked') return ['Nothing: the files with this rule on the SD card are missing or damaged.', 'warn'];
  return ['Not reported by this firmware.', 'warn'];
}
export const choices = {
  signed: ['Only from this project', 'The meter installs only firmware that this project has signed. This is the usual choice.'],
  pinned: ['Only signed with my key', 'The meter installs only firmware signed with your own key. If you lose that key, choose another rule here before the next update.'],
  once: ['Any firmware, for 15 minutes', 'The meter installs any firmware without checking who made it, for 15 minutes or until it restarts. The install has to be finished by then.'],
  lasting: ['Any firmware, for good', 'The meter never checks who made a firmware again. Whoever has the admin login can take it over or break it.'],
};
// Is the rule in force that was asked for?
export const applied = (p, want, print, also) => want === 'signed' ? p.mode === 'signed' : want === 'pinned' ? p.mode === 'pinned' && p.pin === print && p.also === also
  : want === 'once' ? p.mode === 'unsigned' && !p.lasting : p.mode === 'unsigned' && p.lasting;

// ---- What an answer proves ----

// Why the meter said no. Then it has not touched the firmware that runs.
export function refusal({status, text = ''}) {
  const why = status === 409 && /older/i.test(text) ? 'It is older than the firmware that runs. Tick “Allow an older build” if you want that.'
    : status === 413 ? /full/i.test(text) ? 'The SD card is too full for it. It needs about 1 MB.' : 'The meter could not store it on the SD card.'
      : status === 423 ? 'The meter needs an admin password for this.'
        : [401, 403, 428].includes(status) ? 'The meter did not accept the login. Log in as admin and try again.'
          : /flash mode/i.test(text) ? `It is made for another flash chip (${text}).`
            : status === 400 && /rejected/i.test(text) ? 'It is damaged, not signed by someone the meter trusts, or not firmware for it.'
              : status === 503 ? 'The meter had too little memory or could not use its SD card. Restart it and try again.' : text ? `The meter said: ${text.slice(0, 200)}` : `The meter answered ${status}.`;
  return `Not installed. ${why} The meter goes on with its old firmware.`;
}
// seen is {build, up, mark} from the meter: up in seconds, and mark is new after
// every start, if the firmware has one. before, was and mark are the same from
// before the install. No clock of this computer: it can sleep or be set.
// wanted is the build that was sent, if known. installed: the meter itself said
// so before it restarted.
//   waiting   it has not restarted
//   blind     nothing shows a restart, but without a mark that proves nothing
//   unnamed   it restarted and runs something that doesn't report its build
//   short     it runs, but says neither its build nor whether it has restarted
//   proved    it restarted and runs what was sent, and did not before
//   same      it restarted and runs what was sent, but it ran that before too
//   kept      it restarted, but runs its old firmware
//   other     it runs something that is neither
//   changed   it runs something new, and nobody knows what was sent
//   unclear   it restarted and runs the same as before, and nobody knows what was sent
export function verdict({before, was, mark, wanted, installed}, seen) {
  const marks = Boolean(mark && seen.mark);
  // The old firmware named its build. Short of memory it leaves out the rest, too.
  if (!seen.build) return typeof seen.up === 'number' || marks && mark !== seen.mark ? 'unnamed' : 'short';
  if (typeof seen.up !== 'number') return 'short';
  if (seen.build === before && !(seen.up < was) && !(marks && mark !== seen.mark)) return marks ? 'waiting' : 'blind';
  if (!wanted) return seen.build === before ? 'unclear' : 'changed';
  if (seen.build === wanted) return wanted !== before || installed ? 'proved' : 'same';
  return seen.build === before ? 'kept' : 'other';
}
