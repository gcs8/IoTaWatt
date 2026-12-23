// The time zones of the built-in UI: the meter knows an offset and one of four
// daylight rules, not zone names. Both UIs store the same values. The names are
// shorter here, so that a phone can show them.
export const rules = {
  Americas: rule(false, [3, 1, 2, 120], [11, 1, 1, 120]),
  Europe: rule(true, [3, 1, -1, 60], [10, 1, -1, 60]),
  Australia: rule(false, [10, 1, 1, 120], [4, 1, 1, 180]),
  NewZealand: rule(false, [9, 1, -1, 120], [4, 1, 1, 180]),
};
function rule(utc, ...periods) {
  const [begin, end] = periods.map(([month, weekday, instance, time]) => ({month, weekday, instance, time}));
  return {adj: 60, utc, begin, end};
}
// Stored id, name, hours from UTC in standard time, daylight rule.
export const zones = [
  ['UTC', 'UTC', 0],
  ['Pacific/Honolulu', 'Hawaii', -10],
  ['America/Anchorage', 'Alaska', -9, 'Americas'],
  ['America/Los_Angeles', 'US Pacific (Los Angeles)', -8, 'Americas'],
  ['America/Phoenix', 'Arizona (Phoenix)', -7],
  ['America/Denver', 'US Mountain (Denver)', -7, 'Americas'],
  ['America/Chicago', 'US Central (Chicago)', -6, 'Americas'],
  ['America/Regina', 'Saskatchewan (Regina)', -6],
  ['America/Mexico_City', 'Mexico City', -6],
  ['America/New_York', 'US Eastern (New York)', -5, 'Americas'],
  ['America/Halifax', 'Atlantic (Halifax)', -4, 'Americas'],
  ['America/Puerto_Rico', 'Puerto Rico', -4],
  ['America/St_Johns', 'Newfoundland', -3.5, 'Americas'],
  ['America/Sao_Paulo', 'Brazil, Argentina', -3],
  ['Atlantic/Reykjavik', 'Iceland', 0],
  ['Europe/London', 'UK, Ireland, Portugal', 0, 'Europe'],
  ['Europe/Paris', 'Central Europe (Paris)', 1, 'Europe'],
  ['Europe/Athens', 'Eastern Europe (Athens)', 2, 'Europe'],
  ['Africa/Johannesburg', 'South Africa, Egypt', 2],
  ['Europe/Moscow', 'Moscow, Istanbul', 3],
  ['Asia/Dubai', 'Gulf (Dubai)', 4],
  ['Asia/Kolkata', 'India', 5.5],
  ['Asia/Shanghai', 'China, Singapore, Philippines', 8],
  ['Australia/Perth', 'Perth', 8],
  ['Asia/Tokyo', 'Japan, Korea', 9],
  ['Australia/Darwin', 'Darwin', 9.5],
  ['Australia/Adelaide', 'Adelaide', 9.5, 'Australia'],
  ['Australia/Brisbane', 'Brisbane', 10],
  ['Australia/Sydney', 'Sydney, Melbourne', 10, 'Australia'],
  ['Pacific/Auckland', 'New Zealand', 12, 'NewZealand'],
];
const same = (a, b) => JSON.stringify(a ?? null) === JSON.stringify(b ?? null);
const offsets = zone => [0, 6].map(month => new Intl.DateTimeFormat('en-US', {timeZone: zone, dateStyle: 'short', timeStyle: 'short'}).format(Date.UTC(2026, month, 15)));
// The entry with this browser's clock, if there is one.
export function browserZone() {
  try {
    const own = offsets(undefined), id = Intl.DateTimeFormat().resolvedOptions().timeZone;
    return zones.find(z => z[0] === id) ?? zones.find(z => same(offsets(z[0]), own));
  } catch { return undefined; }
}
// The entry these settings stand for. Undefined means an offset of its own.
export function zoneOf({device, timezone, dstrule}) {
  const fits = z => z && z[2] === Number(timezone ?? 0) && same(z[3] && rules[z[3]], dstrule);
  return [zones.find(z => z[0] === device?.tz), browserZone(), ...zones].find(fits);
}
export function useZone(tree, id) {
  const zone = zones.find(z => z[0] === id);
  if (!zone) return;
  (tree.device ??= {}).tz = id;
  tree.timezone = zone[2];
  if (zone[3]) tree.dstrule = structuredClone(rules[zone[3]]);
  else delete tree.dstrule;
}
export function useOffset(tree, hours) {
  delete tree.device?.tz;
  tree.timezone = hours;
}
// A rule by name, or 'own' for the stored one (doc.rule), exactly as it was.
export function useRule(tree, name, own) {
  delete tree.device?.tz;
  if (name === 'own') tree.dstrule = own;
  else if (rules[name]) tree.dstrule = structuredClone(rules[name]);
  else delete tree.dstrule;
}
export const ruleOf = ({dstrule}) => dstrule === undefined ? '' : Object.keys(rules).find(name => same(rules[name], dstrule)) ?? 'own';
export const zoneName = id => zones.find(z => z[0] === id)?.[1] ?? id;
