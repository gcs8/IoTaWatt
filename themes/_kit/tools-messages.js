// The message log without a page: reading it in pieces, and what a line says.
import {stream, join, failure} from './tools-io.js';

export const LOG = '/iotawatt/iotamsgs.txt';
export const BEFORE = '/iotawatt/iotamsgs.old'; // the file before it. A new one starts at 256 KiB
export const PIECE = 10000;
const decode = data => new TextDecoder().decode(data);

// Where head is in data, at most `limit` bytes in, or -1. The last place wins:
// lines without a time can repeat, and twice the same line is better than none.
export function place(data, head, limit) {
  for (let at = Math.min(limit, data.length - head.length); at >= 0; at--) {
    let i = 0;
    while (i < head.length && data[at + i] === head[i]) i++;
    if (i === head.length) return at;
  }
  return -1;
}

const DATED = /^(\d{1,2})\/(\d\d)\/(\d\d) (\d\d:\d\d:\d\d)(z?) (.*)$/;
// Oldest first, as in the file. No line is left out except empty ones.
export function lines(text) {
  return text.split(/\r?\n/).filter(raw => raw.trim()).map(raw => {
    const [, month, day, year, time, utc, rest] = DATED.exec(raw) ?? [];
    const date = month && new Date(Date.UTC(2000 + Number(year), month - 1, day));
    if (!date || date.getUTCMonth() !== month - 1) return {raw, text: raw.trim(), restart: /^\*\* Restart \*\*$/.test(raw.trim())};
    return {raw, text: rest, time, utc: Boolean(utc), date: date.toISOString().slice(0, 10)};
  });
}
export const dayName = date => new Date(date + 'T00:00:00Z').toLocaleDateString('en-US', {timeZone: 'UTC', weekday: 'long', year: 'numeric', month: 'long', day: 'numeric'});

// latest() reads the end of the log. Each older() reads the piece before what is
// loaded and returns false at the very beginning. A piece is a request for the
// end of the file that stops where the part begins that is already here.
export function journal(read = stream) {
  const log = {rows: [], file: LOG, first: false};
  let have = 0, head = new Uint8Array(0);
  const start = data => { head = join(data.slice(0, 1024), head).slice(0, 1024); };
  log.latest = async signal => {
    const {data, size, cut} = await read(`${LOG}?textpos=-${PIECE}`, {signal});
    if (cut) throw failure('offline');
    Object.assign(log, {rows: lines(decode(data)), file: LOG, first: false});
    have = size || data.length;
    head = new Uint8Array(0);
    start(data);
  };
  log.older = async signal => {
    if (log.first) return false;
    const enough = data => data.length >= PIECE + head.length;
    let piece;
    if (have) {
      const {data, size, cut} = await read(`${log.file}?textpos=-${have + PIECE}`, {signal, enough});
      const at = place(data, head, PIECE);
      if (at < 0) throw cut ? failure('offline') : failure('moved', 'The meter wrote many messages or started a new file meanwhile. Load the latest messages again');
      piece = data.slice(0, at);
      have = size || have + at; // also counts what was added at the end
    }
    if (!piece?.length) {
      if (log.file === BEFORE) { log.first = true; return false; }
      // This file is read to its start. The one before it may not exist.
      try {
        const {data, size, cut} = await read(`${BEFORE}?textpos=-${PIECE}`, {signal});
        if (cut) throw failure('offline');
        piece = data;
        have = size || data.length;
        head = new Uint8Array(0);
      } catch (error) {
        if (error.status !== 404) throw error;
        log.first = true;
        return false;
      }
      log.file = BEFORE;
      if (!piece.length) { log.first = true; return false; }
    }
    start(piece);
    log.rows = [...lines(decode(piece)), ...log.rows];
    return true;
  };
  return log;
}

// The whole file for a download. The meter stops after ten seconds, so go on
// from the last complete line for as long as that brings more.
export async function whole(file, {signal, progress, read = stream} = {}) {
  let data = new Uint8Array(0), size;
  for (;;) {
    const at = data.lastIndexOf(10), keep = at > 0 ? at + 1 : 0; // the meter goes on with the line after `at`
    const next = await read(`${file}?textpos=${keep && at}`, {signal});
    size ??= next.size;
    if (next.size < size - keep) throw failure('moved', 'The meter started a new log file meanwhile. Download it again');
    const before = data.length;
    data = join(data.subarray(0, keep), next.data);
    if (!next.cut) return data;
    if (data.length <= before || !data.includes(10)) throw failure('offline');
    progress?.(data.length / size);
  }
}
