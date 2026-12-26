// Wi-Fi without a page: what may be sent, and what an answer means afterwards.
const bytes = text => new TextEncoder().encode(text).length;

// The parts of /status?wifi. No name: the meter is between two networks.
export const network = wifi => ({name: wifi?.SSID, since: wifi?.connecttime || 0, signal: wifi?.RSSI, channel: wifi?.channel, ip: wifi?.IP, mac: wifi?.mac, setup: wifi?.setupIP});

// The meter's own limits (wifiSwitch.h), in words. known is the scan's entry.
export function wrong(name, word, known) {
  if (!name) return {name: 'Enter the network name.'};
  if (bytes(name) > 32) return {name: 'A network name has at most 32 characters. Accents and symbols count more than once.'};
  if (!word) return known && !known.open ? {word: 'This network needs a password.'} : {};
  const n = bytes(word);
  if (n < 8) return {word: 'A Wi-Fi password has at least 8 characters.'};
  if (n > 64 || n === 64 && !/^[\da-f]+$/i.test(word)) return {word: 'A Wi-Fi password has at most 63 characters, or is a key of 64 digits 0-9 and a-f.'};
  return {};
}

export const quality = signal => signal >= -60 ? 'strong' : signal >= -70 ? 'good' : signal >= -75 ? 'weak' : 'very weak';

// A trial lasts up to a minute, then the meter goes back by itself. Say what
// `now` proves: joined, back, unsure or waiting. from is the network before.
export function verdict({from, to, sent}, now, at, lost) {
  if (!now?.name) return 'waiting';
  if (now.name === to && from.name !== to) return 'joined';
  // Before the switch it still answers on the old network. A new connection has
  // a new time, but a meter without a clock always says 0.
  const again = now.since !== from.since || !now.since && lost;
  if (!again) return at - sent < 80000 ? 'waiting' : 'back';
  // Same name, for example with a new password. Only the time tells which worked.
  if (now.name === to) return at - sent < 60000 ? 'joined' : 'unsure';
  return 'back';
}

// The setup hotspot's password is the meter's name if that is long enough.
export const hotspot = name => name && bytes(name) >= 8 && bytes(name) <= 63 ? name : 'IotaWatt';
