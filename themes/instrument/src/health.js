import {number, fmt, duration} from '../../_kit/format.js';
import {channel, time} from './dom.js';

// SampleResult in Firmware/IotaWatt/IotaInputChannel.h
const faults = {1: 'sampling was interrupted', 2: 'no reference voltage', 3: 'the converter was busy',
  4: 'the input bias is out of range', 5: 'the converter reference is out of range', 6: 'no complete mains cycle'};
export const fault = code => faults[code] || `code ${code}`;

// Regular requests are refused below 6000 bytes (webGuard.h). Warn before that.
const lowHeap = 10000;
const weakSignal = -75;
// Records are written every 5 seconds.
const staleLog = 60;

// Newest source first. Live health changes with every poll, statistics are a
// snapshot, a few minutes old at most. Unread values stay null and never count as good.
export function vitals({frame, stats, signal, device}) {
  const h = frame?.h || {};
  return {
    heap: number(h.heap ?? stats?.stack), rssi: number(h.rssi ?? signal),
    logAge: number(h.log_age ?? stats?.log_age_s), up: number(frame?.up ?? stats?.runseconds),
    tier: number(h.tier ?? stats?.tier ?? device?.info.tier)
  };
}

// Network time takes a while after a start.
const settled = 600;

// Several clock fields go wrong together. Name the one with the worst effect.
function clockFault({frame, stats}, up) {
  if (stats?.time_valid === false) return ['bad', 'Clock not set', 'The meter does not know the time. It cannot write its log or read history until it does.'];
  if (stats?.log_ahead) return ['bad', 'Log ahead of clock', 'The newest record is later than the meter\'s clock. Logging waits until the time catches up.'];
  if (stats?.time_conflict) return ['warn', 'Clock conflict', 'The clock chip and network time disagree. Times in the log can be wrong.'];
  if (stats?.rtc_ok === false) return ['warn', 'Clock chip fault', 'The clock chip is not running. After a power cut the meter cannot log until it gets network time.'];
  const synced = frame.h?.ntp ?? stats?.ntp_synced;
  if (synced != null && !synced && up > settled) return ['warn', 'Clock not synced', 'The meter has no network time. Times in its log can be wrong.'];
  if (stats?.lowbat) return ['warn', 'Clock battery low', 'The meter can lose the time in a power cut.'];
}

// Outputs are computed even from a faulted input. Name the inputs at fault.
export const blamed = (output, inputs) => inputs.filter(row => row.fault && output.feeds?.includes(row.ch)).map(row => row.name);

// Everything that is wrong, worst first: {id, level, label, detail}.
export function conditions(feed) {
  const {frame, stats, model} = feed;
  if (!frame) return [];
  const {heap, rssi, logAge, up, tier} = vitals(feed);
  const list = [];
  const add = (id, level, label, detail) => list.push({id, level, label, detail});
  if (feed.stale?.()) add('feed', 'bad', `Stale since ${time(feed.last)}`, 'The meter has stopped answering. All readings are older.');
  if (stats?.sd_ok === false) add('sd', 'bad', 'SD card fault', 'The meter cannot use its SD card. It needs a working card for its configuration, log and history.');
  if (stats?.sd_readonly) add('sd', 'bad', 'SD read-only', 'The SD card refuses writes. Nothing is being recorded.');
  const clock = clockFault(feed, up);
  if (clock?.[0] === 'bad') add('clock', ...clock);
  if (stats?.log_failed || stats?.log_stalled) add('log', 'bad', 'Logging stopped', 'The meter cannot write its log. History has a gap.');
  // Without a usable clock the log has to wait. That is one problem, not two.
  else if (logAge > staleLog && clock?.[0] !== 'bad') add('log', 'bad', 'Logging stopped', `The last record was written ${duration(logAge)} ago. Records are due every 5 seconds.`);
  // Losing the reference voltage faults every channel. That is one flag, not 15.
  const failed = (model?.inputs || []).filter(row => row.fault);
  if (failed.length) {
    add('input', 'bad', failed.length === 1 ? `${channel(failed[0].ch)} fault` : `${failed.length} input faults`,
      failed.map(row => `${row.name}: ${fault(row.fault)}.`).join(' ') + ' These readings and any total that needs them are withheld.');
  }
  if (tier > 0 || stats?.safe_mode) add('tier', 'warn', 'Restricted boot', 'The meter restarted in a reduced mode after a fault. Outputs and history can be off. Recovery shows the cause.');
  if (heap !== null && heap < lowHeap) add('heap', 'warn', 'Low memory', `${fmt(heap / 1024, 'KiB', 1)} free. Below 6 KiB the meter starts refusing requests.`);
  if (stats?.pressure_degraded || frame.h?.pd) add('pressure', 'warn', 'Memory pressure', 'The meter restarted for lack of memory and is limiting its work.');
  if (rssi !== null && rssi <= weakSignal) add('rssi', 'warn', 'Wi-Fi weak', `${fmt(rssi, 'dBm')} at the meter. Readings can be slow or drop out.`);
  if (clock?.[0] === 'warn') add('clock', ...clock);
  if (frame.trunc) add('trunc', 'warn', 'Outputs cut short', 'The meter sent only part of its output list.');
  if (feed.missed > 1) add('stats', 'warn', 'Status not read', 'The meter does not answer. SD card, log and clock faults may be missing here.');
  return list;
}
