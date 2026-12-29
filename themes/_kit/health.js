// What is wrong with the meter, in words, and what to do about it. No page code.
// Both themes show the same list. A warning belongs here only if someone can act on it.
import {number, fmt, duration, fault} from './format.js';
import {troubles} from './integrators.js';

const channel = ch => 'CH' + String(ch).padStart(2, '0');
const clocked = new Intl.DateTimeFormat(undefined, {hour: 'numeric', minute: '2-digit', second: '2-digit'});

// Regular requests are refused below 6000 bytes (webGuard.h). Warn before that.
// Both values wander, so a warning ends only at a clearly better one.
const lowHeap = 10000, goodHeap = 12000;
const weakSignal = -75, goodSignal = -70;
export const trouble = ({heap, rssi}, was = {}) => ({
  heap: heap !== null && heap < (was.heap ? goodHeap : lowHeap),
  rssi: rssi !== null && (was.rssi ? rssi < goodSignal : rssi <= weakSignal)
});
// Records are written every 5 seconds.
const staleLog = 60;

// Newest source first. Live health changes with every poll, statistics are a
// snapshot, a few minutes old at most. Unread values stay null and never count as good.
export function vitals({frame, stats, statsAt, signal, device}) {
  const h = frame?.h || {};
  return {
    heap: number(h.heap ?? stats?.stack), rssi: number(h.rssi ?? signal),
    logAge: number(h.log_age ?? stats?.log_age_s),
    // It has kept running since the statistics were read.
    up: number(frame?.up ?? (stats?.runseconds == null ? null : Math.round(stats.runseconds + (statsAt ? (Date.now() - statsAt) / 1000 : 0)))),
    tier: number(h.tier ?? stats?.tier ?? device?.info.tier)
  };
}

// Network time takes a while after a start.
const settled = 600;

// These waits explain an old last write. A restart would lose the unsaved energy.
function logWait({stats, logDate}) {
  const hold = stats?.log_hold;
  if (!hold || stats.sd_ok === false || stats.log_failed) return;
  const date = logDate ?? (t => t > 0 && t < 2 ** 32 ? new Date(t * 1000).toUTCString() : 'unknown');
  const start = `No new records since ${date(hold.since)}. The meter still measures power. `;
  if (hold.reason === 'clock') {
    const rotate = stats.log_ahead && !stats.sd_readonly;
    return ['Clock behind log', start + `Current ends at ${date(hold.last)}. Check the meter’s date and network time. Logging needs the clock to catch up.` +
      (rotate ? ' If the log date is wrong, an admin can start new logs. This resets totals and loses unsaved energy.' : '')];
  }
  const card = ' Energy waits in memory. A restart loses it. If this persists, back up the card with a card reader and restore the matching logs or replace the card.';
  if (hold.reason === 'history') return ['History unreadable', start + 'Current needs the last totals from History.' + card];
  if (hold.reason === 'rename') return ['History rename failed', start + 'The meter could not set the damaged History file aside.' + card];
}

// Several clock fields go wrong together. Name the one with the worst effect.
function clockFault({frame, stats}, up) {
  if (stats?.time_valid === false) return ['bad', 'Clock not set', 'The meter does not know the time and records nothing until it does. Check that it reaches the internet, or a time server in your network.'];
  if (stats?.log_ahead) return ['bad', 'Log ahead of clock', 'A log ends after the meter’s current date and time. Check the date and network time. See "Clock ahead of logs" under Troubleshooting in the documentation.'];
  if (stats?.time_conflict) return ['warn', 'Clock conflict', 'The clock chip and network time disagree. Times in the log can be wrong. If this stays, restart the meter.'];
  if (stats?.rtc_ok === false) return ['warn', 'Clock chip fault', 'The clock chip is not running. After a power cut the meter cannot log until it gets network time. If this stays after a restart, replace the CR1220 battery.'];
  const synced = frame.h?.ntp ?? stats?.ntp_synced;
  if (synced != null && !synced && up > settled) return ['warn', 'Clock not synced', 'The meter has no network time, so times in its log can be wrong. Check that it reaches the internet, or a time server in your network.'];
  if (stats?.lowbat) return ['warn', 'Clock battery low', 'The meter can lose the time in a power cut. Replace the CR1220 battery in the meter.'];
}

// Outputs are computed even from a faulted input. Name the inputs at fault.
export const blamed = (output, inputs) => inputs.filter(row => row.fault && output.feeds?.includes(row.ch)).map(row => row.name);

// Everything that is wrong, worst first: {id, level, label, detail, to}. `to`
// names the place to put it right: ['recovery'], ['inputs', 3], ['uploads', kind]
// or ['passwords']. The theme knows the address.
export function conditions(feed) {
  const {frame, stats, model} = feed;
  if (!frame) return [];
  const now = vitals(feed), {heap, rssi, logAge, up, tier} = now, low = feed.trouble ?? trouble(now);
  const list = [];
  const add = (id, level, label, detail, ...to) => list.push({id, level, label, detail, to});
  if (feed.stale?.()) add('feed', 'bad', `Stale since ${clocked.format(feed.last)}`, 'The meter has stopped answering, so all readings are older. Check its power and Wi-Fi.');
  const wait = logWait(feed);
  if (wait) add('hold', 'warn', ...wait);
  if (stats?.sd_ok === false) add('sd', 'bad', 'SD card fault', 'The meter cannot use its SD card. It needs a working one for its configuration, log and history. Check the card, then restart the meter.', 'recovery');
  else if (stats?.sd_readonly) add('sd', 'bad', 'SD read-only', wait
    ? 'The card also refuses writes. A restart loses unsaved energy. If the card stays read-only, back it up and replace it.'
    : 'The SD card refuses writes, so nothing is being recorded. Restart the meter. If it happens again, replace the card.', 'recovery');
  const clock = !wait && clockFault(feed, up);
  if (clock?.[0] === 'bad') add('clock', ...clock);
  if (!wait && (stats?.log_failed || stats?.log_stalled)) add('log', 'bad', 'Logging stopped', 'The meter cannot write its log, so history gets a gap. Check the card, then restart the meter.', 'recovery');
  // Without a usable clock the log has to wait. That is one problem, not two.
  else if (!wait && logAge > staleLog && clock?.[0] !== 'bad') add('log', 'bad', 'Logging stopped', `The last record was written ${duration(logAge)} ago. Records are due every 5 seconds. Check the card, then restart the meter.`, 'recovery');
  // Losing the reference voltage faults every channel. That is one flag, not 15.
  const failed = (model?.inputs || []).filter(row => row.fault);
  if (failed.length) {
    add('input', 'bad', failed.length === 1 ? `${channel(failed[0].ch)} fault` : `${failed.length} input faults`,
      failed.map(row => `${row.name}: ${fault(row.fault)}.`).join(' ') + ' These readings and any total that needs them are withheld. Check the voltage transformer and the sensor plugs.');
  }
  if (tier > 0 || stats?.safe_mode) add('tier', 'warn', 'Restricted boot', 'The meter restarted in a reduced mode after a fault. Outputs and history can be off. Recovery shows the cause.', 'recovery');
  if (low.heap) add('heap', 'warn', 'Low memory', `${fmt(heap / 1024, 'KiB', 1)} free. Below 6 KiB the meter starts refusing requests. Close other pages and programs that read it.`);
  if (stats?.pressure_degraded || frame.h?.pd) add('pressure', 'warn', 'Memory pressure', 'The meter restarted for lack of memory and is limiting its work. Close other pages and programs that read it.');
  if (low.rssi) add('rssi', 'warn', 'Wi-Fi weak', `${fmt(rssi, 'dBm')} at the meter. Readings can be slow or drop out. Move an access point closer.`);
  if (clock?.[0] === 'warn') add('clock', ...clock);
  for (const u of feed.uploads?.() ?? []) {
    if (['warn', 'bad'].includes(u.level)) add('upload ' + u.kind, u.level, `${u.name}: ${u.state.toLowerCase()}`, [u.note, u.message && `The meter says: ${u.message}`].filter(Boolean).join(' '), 'uploads', u.kind);
  }
  for (const i of troubles(feed.sums?.())) add('integrator ' + i.name, i.level, `Integrator ${i.name}: ${i.state.toLowerCase()}`, i.note, 'integrators');
  // Only an admin can put these right, so nobody else is told.
  if (feed.device?.admin) {
    const turned = (model?.inputs || []).filter(row => feed.turned?.().includes(row.ch));
    if (turned.length) {
      add('turned', 'warn', turned.length === 1 ? `${channel(turned[0].ch)} may be reversed` : `${turned.length} CTs may be reversed`,
        `${turned.map(row => row.name).join(', ')}: the reading is negative, and the meter shows it as positive. If power only flows one way here, turn the clamp around or choose Reverse. If it can flow back, as with solar, choose Allow negative readings.`,
        'inputs', ...turned.length === 1 ? [turned[0].ch] : []);
    }
    if (feed.trust === 'always') add('trust', 'warn', 'Unsigned updates allowed', 'The meter installs any firmware, signed or not, and keeps doing so after a restart. Set the update policy back to signed in Recovery.', 'recovery');
    if (feed.trust === 'once') add('trust', 'warn', 'Unsigned updates allowed for now', 'The meter installs any firmware for up to 15 minutes. That ends by itself. Recovery can end it now.', 'recovery');
    if (feed.unlocked) add('unlocked', 'warn', 'No admin password', 'Anyone in your network can change this meter, its settings and its firmware. Set a password.', 'passwords');
  }
  if (feed.device?.info.theme?.reason === 'missing') add('theme', 'warn', 'Chosen theme not found', 'The meter shows another one instead. Install it again or choose another in Recovery.', 'recovery');
  if (frame.trunc) add('trunc', 'warn', 'Outputs cut short', 'The meter sent only part of its output list. Fewer outputs would fit.');
  if (feed.missed > 1) add('stats', 'warn', 'Status not read', 'The meter does not answer. SD card, log and clock faults may be missing here. If this stays, reload the page.');
  return list;
}
