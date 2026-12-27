// Don't turn null, missing data or blank strings into zero.
export function number(value) {
  if (typeof value === 'string' && value.trim()) value = Number(value);
  return Number.isFinite(value) ? value : null;
}

const formats = [0, 1, 2, 3].map(digits => new Intl.NumberFormat('en-US', {
  minimumFractionDigits: digits, maximumFractionDigits: digits
}));
export function fmt(value, unit = '', digits = 0, signed = false) {
  const n = number(value);
  if (n === null) return '—';
  const rounded = Number(n.toFixed(digits));
  const sign = rounded < 0 ? '−' : signed && rounded > 0 ? '+' : '';
  return sign + formats[digits].format(Math.abs(rounded)) + (unit ? ' ' + unit : '');
}
// SampleResult in Firmware/IotaWatt/IotaInputChannel.h
const faults = {1: 'sampling was interrupted', 2: 'no reference voltage', 3: 'the converter was busy',
  4: 'the input bias is out of range', 5: 'the converter reference is out of range', 6: 'no complete mains cycle'};
export const fault = code => faults[code] || `code ${code}`;
export const watts = n => fmt(n, 'W', 0, true);
export const factor = (w, va) => Math.abs(w) >= 60 && va > 0 ? w / va : null;
export function duration(seconds) {
  if (number(seconds) === null || seconds < 0) return '—';
  const mins = Math.floor(seconds / 60);
  return mins >= 1440 ? `${Math.floor(mins / 1440)}d ${Math.floor(mins / 60) % 24}h`
    : mins >= 60 ? `${Math.floor(mins / 60)}h ${mins % 60}m`
    : mins ? `${mins}m` : `${seconds}s`;
}
