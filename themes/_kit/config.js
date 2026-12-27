// The only way Setup writes to a meter. Loading, the conflict check, the copy
// on the card, the upload and the read-back are the flash client's.
import {ready} from './config-quiet.js';
import {loadConfig, saveConfig, get, upload, remove, failure, sleep} from '../../recovery/steadfast-api.v1.js';
import {exclusive} from './api.js';
import {equal, parse} from './config-json.js';

window.sf.ready?.(); // stops the client's watchdog, see config-quiet.js
window.sf.ready = ready;

// Not a bare number: the minifier may name it `sn`, which the checks take for a serial number.
export const LIMIT = Math.pow(2, 14);
export const size = text => new Blob([text]).size;
const wrap = value => value !== null && typeof value === 'object' && !Array.isArray(value);

// Refuse what can't be edited without guessing. Recovery can still repair it.
export function check(tree) {
  const bad = message => failure('damaged', message);
  if (!wrap(tree)) return bad('config.txt is not a settings object');
  for (const [name, list] of [['device', false], ['inputs', true], ['outputs', true]]) {
    const value = tree[name];
    if (value !== undefined && !(list ? Array.isArray(value) : wrap(value))) return bad(`"${name}" has an unexpected form`);
  }
  const at = (tree.inputs ?? []).findIndex((x, i) => x !== null && (!wrap(x) || Number(x.channel) !== i));
  if (at >= 0) return bad(`Input ${at} is stored under another channel number`);
  if (tree.outputs?.some(o => !wrap(o))) return bad('An output has an unexpected form');
}

function open({text, json, sha}) {
  if (json === null) return null;
  if (json === undefined) throw failure('damaged', 'config.txt is not valid JSON');
  if (text.includes('\uFFFD')) throw failure('damaged', 'config.txt has characters that are not UTF-8. Saving would change them');
  if (!sha) throw failure('http', 'The meter did not send a checksum, so a save could not be checked');
  const doc = parse(text), error = check(doc.root);
  if (error) throw error;
  // tree is the draft. Edit it in place: objects keep their identity, which is
  // how a renamed or moved entry is still the same entry. base never changes.
  return {tree: doc.root, base: json, text, sha, print: doc.print, entries: [...doc.root.outputs ?? []], slots: [...doc.root.inputs ?? []], rule: doc.root.dstrule};
}

// Null means a blank card: there is nothing to edit yet.
export const openConfig = () => exclusive(async () => {
  try { return open(await loadConfig()); }
  catch (error) {
    if (error.status === 404) return null;
    throw error;
  }
});

// The first configuration of a blank card. Nothing is written before save().
export const startConfig = tree => exclusive(async () => {
  const {text, sha} = await loadConfig();
  if (text.trim()) throw failure('conflict', 'The meter has a configuration now');
  if (!sha) throw failure('http', 'The meter did not send a checksum, so a save could not be checked');
  const doc = parse(JSON.stringify(tree));
  return {tree: doc.root, base: {}, named: tree.device.name, text, sha, print: doc.print, entries: [], slots: [...doc.root.inputs]};
});

// What a lost answer left behind. The meter has one configuration and says
// which, so ask until it answers instead of guessing or sending it again.
async function settle(text, sha, tries = 4) {
  let kind;
  for (let i = 0; i < tries; i++) {
    try {
      if (i) await sleep(2000 * i);
      const stored = await loadConfig();
      if (stored.text === text) return {state: 'saved', doc: open(stored)};
      return {state: stored.sha === sha ? 'unchanged' : 'different'};
    } catch (error) {
      ({kind} = error);
      if (['auth', 'forbidden', 'cancelled'].includes(kind)) break;
    }
  }
  return {state: 'unknown', kind};
}

// The burden resistors are a file in the meter's flash. The meter reads it only
// while it loads a configuration, so it has to be in place before the save.
const BURDEN = '/esp_spiffs/config/device/burden.txt';
async function putBurden(values) {
  let lost;
  try { await upload(BURDEN, JSON.stringify(values), {unsafe: true}); }
  catch (error) { if (error.status) throw Object.assign(error, {untouched: true}); lost = error; }
  for (let i = 0; i < 4; i++) {
    let stored;
    try {
      if (i) await sleep(2000 * i);
      stored = await get(BURDEN);
    } catch (error) { lost = error; continue; }
    if (equal(stored, values)) return;
    throw failure('http', 'The meter has other burden values than the ones that were sent');
  }
  throw lost;
}

// Without a usable list before (was) there must be none again.
async function restoreBurden(was) {
  if (was) return putBurden(was);
  await remove(BURDEN, {unsafe: true}).catch(() => {}); // the read below decides
  try { await get(BURDEN); }
  catch (error) { if (error.status === 404) return; throw error; }
  throw failure('http', 'The meter still has the new burden values');
}

// board is {was, now} if the burden values change too. They are written first.
// If the configuration doesn't follow, undo only our own write. Otherwise the next
// restart would change what the meter measures. If even that fails, the state
// is unknown until again() has done it. burden: 'loaded' in the result means that
// the old ones are stored, but a configuration from elsewhere may have loaded the
// new ones, until the next restart.
//
// Never throws. state is one of
//   saved       stored and read back byte for byte. doc is the new document
//   conflict    someone else saved first. Nothing was written
//   unchanged   refused or never arrived. The old configuration is still active
//   different   another configuration, or our configuration with other burdens
//   unknown     the meter doesn't answer, or wants a login first (kind is auth
//               or forbidden). Call again() before anything else
// step says where it stopped, backup is the copy on the card if one was made.
export async function save(doc, board) {
  let text, placed = false;
  const done = (state, more) => ({state, ...more});
  try { text = doc.print(); }
  catch (error) { return done('unchanged', {step: 'check', reason: error.message}); }
  if (text === doc.text) {
    if (!board) return done('saved', {doc, same: true});
    text += '\n'; // the meter must load it again, and a lost answer must be told apart
  }
  const settled = async result => {
    if (!placed || result.state === 'unknown') return result;
    // Only the configuration has a checksum guard. Another page can write
    // flash even while we save. Check it again before claiming either file.
    if (result.state === 'saved') {
      const {backup} = result;
      try {
        const stored = await get(BURDEN);
        return equal(stored, board.now) ? result : done('different', {step: 'burden', stored, backup});
      } catch (error) {
        return done('unknown', {step: 'burden', written: true, backup, kind: error.kind,
          again: () => exclusive(() => later({step: 'save', saved: true, backup}, 1))});
      }
    }
    if (result.written) return result; // a later check found yet another save
    // A configuration from elsewhere made the meter load what was in place then.
    const foreign = result.state !== 'unchanged';
    try {
      if (!equal(await get(BURDEN), board.now)) return result;
      // The other page saved the same values. They are its own now.
      if (foreign && equal((await loadConfig()).json?.device?.burden, board.now)) return result;
      await restoreBurden(board.was);
      return foreign ? {...result, burden: 'loaded'} : result;
    } catch (error) {
      // Nothing else may be saved or restored before the old list is back: the
      // meter would load the new one with it.
      return done('unknown', {step: 'rollback', kind: error.kind, backup: result.backup, again: () => exclusive(() => settled(result))});
    }
  };
  if (size(text) > LIMIT) return done('unchanged', {step: 'check', reason: 'The configuration would exceed 16 KiB'});
  const later = async (error, tries) => {
    const more = {step: error.step, backup: error.backup, written: error.saved, reason: error.message, again: () => exclusive(() => later(error, 1))};
    const result = await settle(text, doc.sha, tries);
    if (error.saved && result.state === 'unchanged') result.state = 'unknown';
    return settled({...more, ...result});
  };
  return exclusive(async () => {
    let stored;
    if (board) {
      try {
        if ((await loadConfig()).sha !== doc.sha) return done('conflict');
        placed = true;
        await putBurden(board.now);
      } catch (error) {
        const result = done('unchanged', {step: placed ? 'burden' : 'read', kind: error.kind, reason: error.message});
        return error.untouched ? result : settled(result);
      }
    }
    try {
      stored = await saveConfig(text, {prevSha: doc.sha});
      return settled(done('saved', {backup: stored.backup, doc: open(stored)}));
    } catch (error) {
      // The upload succeeded, but the read-back could not be opened for editing.
      if (stored) Object.assign(error, {step: 'save', saved: true, backup: stored.backup});
      const {step, saved, backup, status, kind, message: reason} = error;
      if (step === 'save' && !saved) {
        // A definite refusal comes with one of these. After anything else,
        // the configuration may have been stored although the answer got lost.
        if (status === 409 && /not current/i.test(reason)) return settled(done('conflict', {step, backup}));
        if ([400, 401, 403, 409, 413, 423, 428].includes(status)) return settled(done('unchanged', {step, backup, kind, reason}));
      }
      if (step === 'save') return later(error);
      if (kind === 'conflict' && !status) return settled(done('conflict'));
      return settled(done('unchanged', {step: step ?? 'read', kind, reason}));
    }
  });
}
