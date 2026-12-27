// What outlives a visit to Setup. A save goes on when the reader opens another
// page, so its outcome is kept here and not in the page that started it.
// Everything is in memory only: the document holds uploader credentials.
import {owes, storedBurdens} from './setup-model.js';

let kept, news, screen;
export let running; // a restore has no kept document, but a new view can still await it

export const recall = () => kept;
export const remember = next => { kept = next; };
export const busy = () => Boolean(running);
// Drop the document, for example after the meter refused the login.
export const forget = () => { kept = news = undefined; };

const hold = event => event.preventDefault(); // a reload would lose the outcome
// work() resolves to an outcome of save() or again(), see config.js. changed()
// tells the rest of the page that names and wiring may be different now.
export function launch(work, changed) {
  if (running) return running;
  globalThis.addEventListener?.('beforeunload', hold);
  const {again} = kept?.settling ?? {};
  running = (async () => work())()
    // Neither should throw. If one does, nobody knows what the meter stored.
    .catch(error => ({state: 'unknown', reason: error.message, again}))
    .then(result => {
      running = undefined;
      globalThis.removeEventListener?.('beforeunload', hold);
      if (result.state !== 'unchanged' && !result.same) changed?.();
      if (!kept) return result;
      kept = {...kept, settling: result.state === 'unknown' ? result : undefined, owed: owes(kept, result)};
      if (result.state === 'saved') {
        const name = kept.doc.named ?? kept.doc.base.device?.name;
        result = {...result, before: kept.doc.base, renamed: name !== result.doc.base.device?.name && (name || true)};
        kept = {...kept, doc: result.doc, ...storedBurdens(kept), cfg: undefined};
      }
      if (screen) screen(result);
      else news = result;
      return result;
    });
  return running;
}
// The open page hears outcomes from now on, and at once what it missed.
export function attach(show) {
  screen = show;
  if (news) { const missed = news; news = undefined; show(missed); }
  return () => { if (screen === show) screen = undefined; };
}
