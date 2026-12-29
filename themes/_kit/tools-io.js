// Requests of the Tools pages. They go through the kit's queue, so that the
// meter gets one at a time, and use the flash client, which keeps the meter's
// own words in the error. config.js has to come first, see config-quiet.js.
import {exclusive} from './api.js';
import './config.js';
import {send, failure, sleep} from '../../recovery/steadfast-api.v1.js';

const kinds = {401: 'auth', 403: 'forbidden', 423: 'forbidden', 428: 'forbidden', 429: 'busy', 503: 'busy'};
export const ask = (path, init) => exclusive(() => send(path, init));
export {failure, sleep};

// What went wrong, in words that say what to do.
export function explain(error) {
  if (['auth', 'forbidden'].includes(error.kind)) return 'The meter did not accept the login. Log in as admin and try again.';
  if (error.status === 404) return 'The meter doesn’t have this. The file is missing, or its firmware is too old.';
  if (error.kind === 'offline') return 'The meter does not answer.';
  if (/recovery/i.test(error.message)) return 'The meter can’t do this now. Most often its SD card is missing or not ready. Check the card, then try again.';
  if (error.kind === 'busy') return `The meter is busy. Try again in ${error.retryAfter || 2} s.`;
  return `${error.message.replace(/\.$/, '')}.`;
}

export function join(a, b) {
  const all = new Uint8Array(a.length + b.length);
  all.set(a);
  all.set(b, a.length);
  return all;
}

// Read a text file as it arrives. The meter can only send from a position to
// the end, so enough(bytes) closes the connection early, and the meter stops.
// size is what the meter was going to send. cut is true if it broke off.
export const stream = (path, {enough, signal, file = false, limit, timeout = 20000} = {}) => exclusive(async () => {
  const stop = new AbortController(), abort = () => stop.abort();
  if (signal?.aborted) throw failure('cancelled');
  signal?.addEventListener('abort', abort);
  const timer = setTimeout(abort, timeout);
  let data = new Uint8Array(0), cut = false;
  try {
    const reply = await fetch(new URL(path, location.origin), {mode: 'same-origin', credentials: 'same-origin', cache: 'no-store',
      redirect: 'error', signal: stop.signal, headers: {'X-IotaWatt-Request': '1'}});
    const {status} = reply;
    if (!reply.ok) {
      const text = (await reply.text()).trim().slice(0, 200) || `HTTP ${status}`;
      throw failure(kinds[status] || 'http', text, status,
        Number(reply.headers.get('Retry-After')) || 0);
    }
    // Listing sizes may be missing or stale. Check before buffering the reply.
    const size = reply.headers.get('Content-Length');
    if (limit && (!/^\d+$/.test(size) || Number(size) > limit)) {
      stop.abort();
      throw failure('size', 'Cannot download this file. Please use a card reader');
    }
    // Full downloads can take two minutes. Don't recopy the whole file for every packet.
    if (file) {
      try {
        const data = new Uint8Array(await reply.arrayBuffer());
        if (data.length === Number(size)) return {data};
      } catch (error) {
        if (signal?.aborted) throw error;
      }
      throw failure('cut', 'Incomplete download. Try again or use a card reader');
    }
    const body = reply.body.getReader();
    try {
      for (let part; !(part = await body.read()).done;) {
        data = join(data, part.value);
        if (!enough?.(data)) continue;
        await body.cancel();
        await sleep(250, signal); // the meter needs a moment to notice
        break;
      }
    } catch (error) {
      if (!data.length || signal?.aborted) throw error;
      cut = true;
    }
    return {data, cut, size: Number(size), headers: reply.headers};
  } catch (error) {
    throw error.kind ? error : failure(signal?.aborted ? 'cancelled' : 'offline');
  } finally {
    clearTimeout(timer);
    signal?.removeEventListener('abort', abort);
  }
});

// Only the start of an answer, for its headers. Not HEAD: firmware up to 26.12
// refuses every login for that, and the browser would ask for it again and again.
export const head = (path, signal) => stream(path, {signal, enough: () => true});

export function download(name, data, type = 'text/plain') {
  const href = URL.createObjectURL(new Blob([data], {type}));
  Object.assign(document.createElement('a'), {href, download: name}).click();
  setTimeout(() => URL.revokeObjectURL(href), 1000);
}
// A name for a saved file: what it is, which meter and the day, like the built-in UI.
export function fileName(what, meter, end, day = new Date()) {
  const months = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];
  return `iotawatt-${what}-${String(meter || 'IotaWatt').replace(/[^\w-]/g, '_')}-${String(day.getDate()).padStart(2, '0')}${months[day.getMonth()]}${day.getFullYear()}.${end}`;
}
