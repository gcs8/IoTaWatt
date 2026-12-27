// What the meter sends elsewhere by itself, and how it is doing. No page code.
// `/status?uploaders` says "running" also while every attempt fails, keeps
// saying it while uploads are paused, and drops an uploader whose settings it
// refused. So compare it with the configuration, the clock and the last answer.
export const kinds = {
  influxdb: {id: 'influxDB', name: 'InfluxDB 1'},
  influxdb2: {id: 'influxDB2', name: 'InfluxDB 2'},
  emoncms: {id: 'Emoncms', name: 'Emoncms'},
  pvoutput: {id: 'PVoutput', name: 'PVOutput'},
};
const plain = x => x !== null && typeof x === 'object' && !Array.isArray(x);
export const flag = x => x === true || x === 1 || String(x).toLowerCase() === 'true';

const date = new Intl.DateTimeFormat('en-US', {dateStyle: 'medium', timeZone: 'UTC'});
// The few facts a dashboard needs. No address, name or credential among them.
export function plans(tree) {
  const found = {};
  for (const kind of Object.keys(kinds)) {
    const node = tree?.[kind];
    if (!plain(node)) continue;
    // PVOutput's own setting decides, at most 15 minutes, and a value is sent one interval later.
    const due = kind === 'pvoutput' ? 1200 : (Number(node.postInterval) || 10) * Math.min(10, Math.max(1, Number(node.bulksend) || 1));
    // A start date is midnight on the meter. PVOutput's is kept in local time, the others in UTC.
    const begin = Number(node.begdate) || 0, zone = 3600 * (Number(tree.timezone) || 0), local = kind === 'pvoutput' ? begin : begin + zone;
    found[kind] = {stop: flag(node.stop), due, reload: kind === 'pvoutput' && flag(node.reload), revision: node.revision,
      ...(begin > 0 && {start: local - zone, day: date.format(1000 * local)})};
  }
  return found;
}
// off, on (the rules for reading), open, or invalid.
export const metricsMode = value => value === undefined || value === null || value === false ? 'off' : value === true ? 'on' : value === 'open' ? 'open' : 'invalid';

// What others may fetch, and where messages go. Only that, no address.
export const reads = tree => [
  metricsMode(tree?.metrics) !== 'off' && {kind: 'prometheus', name: 'Prometheus', state: {on: 'On', open: 'Open for anyone', invalid: 'Not valid'}[metricsMode(tree.metrics)],
    level: metricsMode(tree.metrics) === 'on' ? 'ok' : 'warn', note: {on: 'It may read the metrics by the same rules as the readings.', open: 'Everyone may read the metrics without a login.', invalid: 'The setting is not valid, so nothing can be read.'}[metricsMode(tree.metrics)]},
  plain(tree?.syslog) && {kind: 'syslog', name: 'Syslog', state: 'On', level: 'ok', note: 'New log messages go to a collector.'},
].filter(Boolean);

const codes = {400: 'the server did not accept the data', 401: 'the server refused the login', 403: 'this login may not do that',
  404: 'the server does not know this address, database or bucket', 413: 'the server finds the request too large', 429: 'the server wants fewer requests'};
export function explain(message) {
  if (/HTTPS proxy/i.test(message)) return 'An HTTPS address needs the HTTPS proxy.';
  if (/URL too long/i.test(message)) return 'The address is too long.';
  const code = Number(/(?:failed|code:?|upload)[ ,]*(-?\d{1,3})\b/i.exec(message)?.[1] ?? NaN);
  const text = code < 0 ? 'the server does not answer' : codes[code] ?? (code >= 500 ? 'the server has a fault' : '');
  return text && text[0].toUpperCase() + text.slice(1) + '.';
}

const DAY = 86400;
// Before its first answer PVOutput reports 0 shifted by the time zone: 1970 or 2106.
// A later time than now is a start date: nothing has been sent.
const sent = (row, now) => row?.lastpost > 1262304000 && row.lastpost <= now + 60 ? row.lastpost : null;
const ahead = (row, now) => row?.lastpost > now + 60 && row.lastpost < 2 ** 32 - DAY ? row.lastpost : null;
// Nothing sent yet is normal for a new one, for this many seconds.
const patience = want => Math.max(900, 2 * (want?.due ?? 0));

// rows are the meter's, plan comes from plans() or is missing for a viewer.
// loading: the configuration has just changed. tier: the recovery stage. The meter
// uploads in stages 0 and 3 (bootLedger.h). The page may know an old stage, so
// values that have just been sent count for more.
// before is {rows, now} of an earlier look: it tells catching up from being stuck.
// now is the time of this look. passed: seconds since then, only for display.
// silent: since when each one has been seen without ever sending.
// Returns {kind, name, state, level, note, message, last, lag}. level is ok, off
// (on purpose), info, warn or bad.
export function judge(rows, plan, {now, loading, tier, before, silent, passed = 0} = {}) {
  if (!Array.isArray(rows)) return null;
  const known = Object.keys(kinds), list = [];
  const keys = [...new Set([...known.filter(kind => plan?.[kind] || rows.some(r => String(r.id).toLowerCase() === kind)), ...rows.map(r => String(r.id).toLowerCase())])];
  for (const kind of keys) {
    const row = rows.find(r => String(r.id).toLowerCase() === kind), want = plan?.[kind];
    const last = sent(row, now), lag = last === null ? null : Math.max(0, Math.round(now - last));
    const message = String(row?.message ?? ''), why = explain(message);
    const add = (state, level, note = '') => list.push({kind, name: kinds[kind]?.name ?? String(row.id), state, level, note, message, last, lag: lag === null ? null : lag + Math.max(0, Math.round(passed))});
    const begins = want?.start > now ? want.day : !want && ahead(row, now) ? date.format(1000 * row.lastpost) : null;
    const late = lag > 2 * (want?.due ?? DAY / 2) + 120;
    const old = before && sent(before.rows.find(r => r.id === row?.id), now);
    if (!row) {
      if (loading) add('Loading', 'info');
      else add('Refused', 'bad', 'The meter does not accept these settings, so it sends nothing. The message log names the reason.');
    } else if (row.status === 'stopped') {
      if (want?.stop) add(loading && message ? 'Stopping' : 'Stopped', 'off', 'Stopped in Setup. What was not sent waits in the log.');
      else if (!want) add('Stopped', message ? 'bad' : 'off', why);
      else if (loading) add('Starting', 'info');
      else add('Stopped by the meter', 'bad', why || (kind === 'influxdb' ? 'Usually the server refused the user name or password.' : 'The message log names the reason.'));
    } else if (want?.stop) add('Stopping', 'info');
    else if ([1, 2].includes(tier) && (late || last === null)) add('Paused', 'warn', 'The meter runs in safe mode and sends nothing until that ends.');
    else if (message) add(late || last === null ? 'Not sending' : 'Retrying', late || last === null ? 'bad' : 'warn', why);
    else if (begins) add(`Starts on ${begins}`, 'info', 'It sends nothing before its start date.');
    // Some failures leave no message, for example a wrong Emoncms key.
    else if (last === null && now - silent?.[kind] >= patience(want)) add('Never sent', 'bad', 'It has been trying for a while and has never sent anything. Check the address and the password or key. The message log names the reason.');
    else if (last === null) add('Nothing sent yet', 'info');
    else if (late) {
      const faster = old && last - old > 1.5 * (now - before.now);
      if (faster) add('Catching up', 'info', 'It sends what is missing from the log.');
      // One look can't tell. A server that is really stuck shows in the next one.
      else if (!old) add('Behind', 'info', 'Checking whether it catches up.');
      else add('Behind', 'warn', 'It should have sent newer data by now.');
    } else if (!want && lag > 900) add('Running', 'info', 'How often it should send is only known to an admin.');
    else add('Sending', 'ok');
    const entry = list[list.length - 1];
    if (want?.reload && entry.level !== 'bad') entry.note = 'Reload is on: it sends the history again after every restart. Turn it off in Setup.';
  }
  return list;
}

// One reader for a page. read() asks at most every 30 seconds, and later after a refusal.
export function watch(get) {
  let silent = {}, rows, at = 0, before, due = 0, plan, hold = 0, missing = false, stage, low = false, checked = '', again = 0;
  // Someone else may have changed the settings, or a recovery may have moved on.
  // Neither is announced, so look again when the answer doesn't fit.
  async function recheck() {
    if (low) stage = (await get('/api/v1/info')).tier;
    if (!plan || Date.now() < hold) return;
    const odd = Object.keys(kinds).filter(kind => { const row = rows.find(r => String(r.id).toLowerCase() === kind); return Boolean(row) !== Boolean(plan[kind]) || row && (row.status === 'stopped') !== plan[kind].stop; }).join();
    if (odd && (odd !== checked || Date.now() > again)) {
      plan = plans(await get('/config.txt'));
      again = Date.now() + 600000;
    }
    checked = odd;
  }
  // The meter doesn't say since when an uploader has been trying, and the time
  // since its start would accuse one that was set up a minute ago. So remember
  // when this browser first saw it silent with these settings.
  function listen() {
    const slot = 'sf.uploads.silent', old = {};
    try { Object.assign(old, JSON.parse(localStorage.getItem(slot))); } catch { /* This page still knows. */ }
    const next = {};
    for (const row of rows) {
      const kind = String(row.id).toLowerCase(), want = plan?.[kind], known = old[kind] ?? silent[kind];
      if (row.status !== 'running' || sent(row, at) !== null || want?.start > at || [1, 2].includes(stage)) continue;
      const same = known && (!want || known.revision === undefined || known.revision === want.revision) && known.since <= at;
      next[kind] = {since: same ? known.since : at, revision: want ? want.revision : known?.revision};
    }
    silent = next;
    try { localStorage.setItem(slot, JSON.stringify(next)); } catch { /* No storage. */ }
  }
  return {
    plan(tree) { plan = tree && plans(tree); },
    // Call after a save: the meter needs a moment to load the file.
    changed() { hold = Date.now() + 10000; due = 0; before = undefined; checked = ''; },
    forget() { rows = before = plan = stage = undefined; at = due = 0; checked = ''; },
    async read(now) {
      if (Date.now() < due) return false;
      due = Date.now() + (Date.now() < hold ? 5000 : 30000);
      try {
        const reply = await get('/status?uploaders');
        missing = !Array.isArray(reply?.uploaders);
        if (missing) return true;
        // Two looks half a minute apart show where it is heading.
        if (rows && now - at > 20) before = {rows, now: at};
        ({uploaders: rows} = reply);
        at = now;
        await recheck().catch(() => { /* The next look tries again. */ });
        listen();
        return true;
      } catch (error) {
        due = Date.now() + Math.max(60000, 1000 * (error.retryAfter || 0));
        return false;
      }
    },
    get known() { return Boolean(plan); },
    get missing() { return missing; },
    list: (now, known) => {
      const tier = stage ?? known;
      low = Boolean(known);
      return judge(rows, plan, {now: at, passed: Math.min(now - at, 90), loading: Date.now() < hold, tier, before,
        silent: Object.fromEntries(Object.entries(silent).map(([kind, {since}]) => [kind, since]))});
    },
  };
}
