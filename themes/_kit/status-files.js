import {raw, setAside} from './tools-files-model.js';

// /list walks the whole folder twice. Only ask for integrations if it exists.
async function list(get, dir, signal, files, folders) {
  const rows = await get('/list?dir=' + encodeURIComponent(dir), signal);
  if (signal.aborted) return;
  const before = files.length;
  for (const {name, type} of rows) {
    if (type !== 'file' || typeof name !== 'string' || name.includes('/')) continue;
    const path = dir + '/' + name;
    if (setAside(path)) files.push(path);
  }
  if (files.length > before) folders.push(dir);
  return rows.some(f => f.type === 'dir' && /^integrations$/i.test(f.name));
}

// Board calls this on route changes and live readings, never on a timer.
// One scan per visit, then hourly. A failed scan backs off even across visits,
// and the next visit hears its result again.
export function savedLogs(get, head) {
  const hour = 3600000;
  let job, due = 0, delay = 0, last;
  return async (open, report) => {
    if (!open) {
      job?.abort();
      job = undefined;
      if (delay) last = last && {...last, again: true};
      else due = 0, last = undefined;
      return;
    }
    if (job) return;
    if (Date.now() < due) {
      if (last?.again) {
        delete last.again; // before report(), which draws the page and comes back here
        report(last);
      }
      return;
    }
    job = new AbortController();
    const {signal} = job, folders = [], files = [];
    let total = 0, listed = false;
    try {
      if (await list(get, '/iotawatt', signal, files, folders)) await list(get, '/iotawatt/integrations', signal, files, folders);
      listed = true;
      // As in Files, cap automatic size requests and never report a partial sum.
      if (files.length > 60) total = null;
      else for (const path of files) {
        if (signal.aborted) return;
        const {headers, size} = await head(raw(path), signal);
        if (!headers.has('Content-Length') || !Number.isSafeInteger(size) || size < 0) throw new Error();
        total += size;
      }
      if (signal.aborted) return;
      delay = 0;
    } catch (error) {
      if (signal.aborted) return;
      total = null;
      delay = ['auth', 'forbidden'].includes(error.kind) ? Infinity : Math.min(8 * hour, Math.max(hour, 2 * delay));
    }
    job = undefined;
    due = Date.now() + (delay || hour);
    last = delay === Infinity ? undefined : {count: files.length, total, folders, listed};
    report(last);
  };
}
