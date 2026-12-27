// What the meter reports besides its readings: statistics, logs, network and
// protection. It costs the meter some work, so ask every five minutes, again
// after a restart, and with a growing pause after a failure. No page code.
import {number} from './format.js';
import {trouble, vitals} from './health.js';

const MINUTE = 60000;
// A clamp may be reversed if every look for two minutes shows a clear negative
// reading. Looks further apart than GAP say nothing about the time between
// them. Below CLEAR watts the sign is noise, or standby power of an inverter.
const STEADY = 2 * MINUTE, LOOKS = 5, GAP = 45000, AGAIN = 20000, CLEAR = 60;

// -1: negative, but shown as positive. 1: as it should be. 0: says nothing.
const sign = i => i.sample_fault || !(Math.abs(number(i.Watts)) >= CLEAR) ? 0 : i.reversed ? -1 : 1;
const denied = error => ['auth', 'forbidden'].includes(error.kind);
const zone = t => -60 * new Date(t * 1000).getTimezoneOffset();

export function statusReader(get) {
  // Two requests, each with its own time and pause: either can fail alone. The
  // statistics need more memory, so the meter refuses them first.
  const first = {due: 0, delay: 0}, second = {due: 0, delay: 0};
  let uptime, before, looked = 0, place;
  const seen = new Map(); // channel: {since, last, looks} of an unbroken negative reading
  const blank = () => ({stats: null, statsAt: 0, signal: null, logs: null, network: null, unlocked: false, trust: null, trouble: {}});
  const steady = ({since, last, looks}) => last - since >= STEADY && looks >= LOOKS;
  const status = {...blank(), missed: 0,
    // Seconds the meter's clock is ahead of this computer's.
    skew: 0,
    turned: () => [...seen].filter(([, run]) => steady(run)).map(([ch]) => ch),
    // Seconds from UTC to the meter's wall clock, or null. As in history.js,
    // assume that this computer's zone changes its clock on the same days.
    offset: t => place ? place.offset + zone(t) - zone(place.t) : null,
    // After a save: a clamp, a password or the time zone may be right now.
    changed() {
      seen.clear();
      place = undefined;
      Object.assign(second, {due: 0, delay: 0});
    },
    forget() {
      Object.assign(status, blank(), {missed: 0});
      seen.clear();
      for (const job of [first, second]) Object.assign(job, {due: 0, delay: 0});
      uptime = before = place = undefined;
    },
    read
  };

  function look(rows, now) {
    looked = now;
    for (const row of rows) {
      const ch = row.channel, says = sign(row), old = seen.get(ch), run = old && now - old.last <= GAP ? old : null;
      if (says < 0) seen.set(ch, {since: (old && steady(old) ? old : run)?.since ?? now, last: now, looks: (old && steady(old) ? old.looks : run?.looks ?? 0) + 1});
      // Any other look breaks a run. A known one ends with a clear positive reading.
      else if (old && (says > 0 || !steady(old))) seen.delete(ch);
    }
    // Removed, or the card with the inputs is gone.
    for (const ch of seen.keys()) if (!rows.some(row => row.channel === ch)) seen.delete(ch);
  }
  // Nobody knows what happened in between.
  const undecided = () => [...seen].filter(([, run]) => !steady(run));

  function later(job, error) {
    job.delay = Math.min(5 * MINUTE, Math.max(2 * job.delay, MINUTE / 4, 1000 * (error.retryAfter || 0)));
    job.due = denied(error) ? Infinity : Date.now() + job.delay;
  }
  const done = job => Object.assign(job, {due: Date.now() + 5 * MINUTE, delay: 0});

  async function statistics(timed) {
    try {
      const reply = await get('/status?stats'), {stats} = reply;
      if (!stats) throw Object.assign(new Error('invalid'), {kind: 'invalid'});
      // The policy is part of this answer. Without a warning, signatures are required.
      Object.assign(status, {stats, statsAt: Date.now(), missed: 0, trust: !reply.update_warning ? null : reply.update_persistent_unsigned ? 'always' : 'once'});
      done(first);
      // Older firmware puts no time in its readings.
      if (!timed && stats.currenttime) status.skew = stats.currenttime - Date.now() / 1000;
    } catch (error) {
      status.missed++;
      later(first, error);
    }
  }
  async function others(device) {
    try {
      // The live route does not say which readings were turned. Only an admin can put that right.
      const more = await get('/status?wifi&datalogs' + (device.admin ? '&passwords' + (device.live ? '&inputs' : '') : ''));
      Object.assign(status, {signal: more.wifi?.RSSI, logs: more.datalogs, unlocked: Boolean(device.admin) && more.passwords?.admin === false,
        // Names and addresses are for an admin only.
        network: device.admin && more.wifi || null});
      if (device.admin && device.live && more.inputs) look(more.inputs, Date.now());
      done(second);
    } catch (error) {
      // Not on every firmware.
      if (error.status === 404) done(second); else later(second, error);
      return;
    }
    // Once an hour, because the clocks change. Without a log there is no answer.
    const t = Date.now() / 1000 + status.skew;
    if (!status.logs?.some(log => log.lastkey) || place && Math.abs(t - place.t) < 3600) return;
    try {
      const reply = await get('/query?select=[time.utc.unix,time.local.unix]&begin=s-5s&end=s&group=all'), [utc, local] = (reply.data ?? reply)[0];
      if (Number.isFinite(utc) && Number.isFinite(local)) place = {t, offset: local - utc};
    } catch { /* Dates are in UTC until then, and say so. */ }
  }

  // Call it with every reading. It asks only if something is due.
  async function read(data, device) {
    const now = Date.now();
    if (data.t) status.skew = data.t - now / 1000;
    const restarted = data.up < uptime;
    uptime = data.up;
    // What the meter said before a restart is no longer true.
    if (restarted) {
      Object.assign(status, blank());
      seen.clear();
      for (const job of [first, second]) Object.assign(job, {due: 0, delay: 0});
    }
    if (device.admin && data.turned) look(data.in.map(([channel, Watts, , sample_fault]) => ({channel, Watts, sample_fault, reversed: data.turned.includes(channel)})), now);
    if (data.stats) {
      // Some firmware adds them to a reading while the card is missing.
      Object.assign(status, {stats: {...status.stats, ...data.stats}, statsAt: now, missed: 0});
      done(first);
    } else if (!first.delay && (before?.stats || before && !before.in.length !== !data.in.length)) {
      // A card that came or went and took the inputs with it.
      first.due = second.due = 0;
    }
    before = data;
    if (Date.now() >= first.due) await statistics(data.t);
    if (Date.now() >= second.due) await others(device);
    // One look every five minutes can't tell. Look closer until it is clear.
    else if (device.admin && device.live && now - looked >= AGAIN && undecided().length) {
      try { look((await get('/status?inputs')).inputs, Date.now()); }
      // Give up until the next regular look.
      catch { for (const [ch] of undecided()) seen.delete(ch); }
    }
    status.trouble = trouble(vitals({frame: data, stats: status.stats, signal: status.signal, device}), status.trouble);
  }
  return status;
}

const day = new Intl.DateTimeFormat('en-US', {dateStyle: 'medium', timeZone: 'UTC'}), minute = new Intl.DateTimeFormat('en-US', {dateStyle: 'medium', timeStyle: 'short', timeZone: 'UTC'});
// By the meter's wall clock. offset() is that of the reader.
function wall(format, t, offset) {
  const shift = offset?.(t) ?? null;
  return format.format(1000 * (t + (shift ?? 0))) + (shift === null ? ' UTC' : '');
}
// Before 2010 the meter's clock was not set.
export const since = (t, offset) => t > 1262304000 && t < 2 ** 32 ? wall(minute, t, offset) : '—';
// The first and the last day of a log, and the time if it is not up to date.
export function span(log, now, offset) {
  const first = log.firstkey, last = log.lastkey;
  if (!first || !last) return 'No records yet';
  const end = last > now + 60 ? `${wall(minute, last, offset)}, ahead of the clock` : now - last < 300 + 2 * log.interval ? 'now' : wall(minute, last, offset);
  return `${wall(day, first, offset)} to ${end}`;
}
// The documentation of the running firmware. Themes may not link to other
// addresses, so this is text to copy.
export const docs = version => `gcs8.github.io/IoTaWatt/${/^\d\d_\d\d_\d\d$/.test(version) ? version : 'latest'}/`;
