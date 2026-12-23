// Cost from the shared `ui.tariff` setting: {rate, export, currency}. `rate`
// and `export` are per kWh, `currency` is a code such as USD. Anything else, such as time-of-use periods, is
// left to a theme that supports it: no usable flat rate means no cost.
export function tariff(setting) {
  const {rate, currency} = setting || {};
  if (typeof rate !== 'number' || !(rate >= 0)) return null;
  const credit = typeof setting.export === 'number' ? setting.export : null;
  let money, exact;
  try {
    money = new Intl.NumberFormat(undefined, {style: 'currency', currency});
    exact = new Intl.NumberFormat(undefined, {style: 'currency', currency, maximumFractionDigits: 5});
  } catch {
    return null; // Without a currency the number would have no meaning.
  }
  return {rate, credit, money: value => money.format(value), text: exact.format(rate)};
}

// The logs hold net energy. A net import costs the rate. A net export earns
// the export rate, or has no known value.
export function cost(kwh, price) {
  if (!price || !Number.isFinite(kwh)) return null;
  if (kwh >= 0) return kwh * price.rate;
  return price.credit === null ? null : kwh * price.credit;
}
