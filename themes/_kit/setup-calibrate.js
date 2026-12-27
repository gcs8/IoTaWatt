// Setup / Inputs: find the calibration of a voltage input with a voltmeter. The
// meter measures the input on request (/vcal), also before it is saved. The
// result goes into the draft, and only a save changes the meter.
import {get} from './api.js';
import {fmt} from './format.js';
import {calibration, model, vts} from './setup-model.js';
import {effects, effectTable} from './setup-effect.js';
import {el, button, field, number, swap} from './setup-ui.js';

const num = value => value === undefined || value === null || value === '' ? NaN : Number(value);
const VOLTS = {least: 50, most: 600}, FACTOR = {least: 5, most: 300}, ODD = 0.15; // the factor as in the built-in UI
const STALE = 10000, FEW = 8, MANY = 12, STEADY = 0.01, PAUSE = 700, SPAN = 10 * 60000;
const round = n => Number(n.toPrecision(4));
const list = (tables, x) => num(model(tables, x)?.cal);

// ---- Rules ----

// Readings per unit of the factor. The meter answers 0 without a signal and -1
// if it could not measure. One look is one AC cycle, so several are averaged.
// Without a new one for a while, whatever the reason, the old ones say nothing
// about the voltage that someone reads now.
export function gauge(now = Date.now) {
  let kept = [], failed = 0, silent = false, last = 0;
  const fresh = () => now() - last <= STALE ? kept : kept = [];
  return {
    add(volts, factor) {
      if (!Number.isFinite(volts) || volts < 0) { if (++failed > 4) kept = []; return; }
      failed = 0;
      silent = volts === 0;
      kept = silent ? [] : [...fresh(), volts / factor].slice(-MANY);
      last = now();
    },
    get count() { return fresh().length; },
    get mean() { return fresh().length ? kept.reduce((a, b) => a + b) / kept.length : NaN; },
    get steady() { return fresh().length >= FEW && Math.max(...kept) - Math.min(...kept) <= STEADY * this.mean; },
    get state() { return silent ? 'silent' : failed > 4 ? 'failed' : this.steady ? 'steady' : 'waiting'; },
  };
}
// The factor that makes the meter show what the voltmeter shows. reason: it
// can't be used. odd: it can, after a second look.
export function solve(measured, mean, {listed, stored} = {}) {
  if (measured === undefined) return {};
  if (!(measured >= VOLTS.least && measured <= VOLTS.most)) return {reason: `Enter the voltage between ${VOLTS.least} and ${VOLTS.most} V.${Number.isNaN(measured) ? ' Write decimals with a point.' : ''}`};
  if (!(mean > 0)) return {};
  const factor = round(measured / mean);
  if (!(factor >= FACTOR.least && factor <= FACTOR.most)) return {reason: `That would need a factor of ${factor}. Voltage transformers for this meter have ${FACTOR.least} to ${FACTOR.most}. Check the voltage you typed and the transformer.`};
  const [from, what] = listed > 0 ? [listed, 'usual for this model'] : [stored, 'before'], off = factor / from - 1;
  return {factor, ...Math.abs(off) > ODD && {odd: `This is ${fmt(Math.abs(off) * 100, '%')} ${off > 0 ? 'more' : 'less'} than ${what}. ${Math.abs(off - 1) < 0.2 || Math.abs(off + 0.5) < 0.1 ? 'About double or half often means that one of the two is on 240 V and the other on 120 V. ' : ''}Check the model, the outlet and the number you typed.`}};
}
// Allowed, but probably a slip. Models from the list are known to be right.
export function turnsWarning(x, burden) {
  if (x?.type !== 'CT' || x.model !== 'generic' || !(burden > 0) || !(num(x.turns) >= 1)) return '';
  const cal = calibration(x, burden), usual = [5, 900]; // amps per volt, as in the built-in UI
  return cal >= usual[0] && cal <= usual[1] ? '' : `That is ${fmt(cal, 'A', cal < 10 ? 1 : 0)} per volt. With ${burden} Ω the usual range is ${fmt(Math.ceil(usual[0] * burden))} to ${fmt(Math.floor(usual[1] * burden))} turns. Check for a wrong digit.`;
}
export function calibrationWarnings(s) {
  const {tree, base} = s.doc;
  return (tree.inputs ?? []).flatMap((x, i) => {
    const old = base.inputs?.[i], cal = num(x?.cal);
    if (x?.type === 'CT' && !s.same(x, old)) {
      const text = turnsWarning(x, s.burdens[i]);
      return text ? [{name: x.name, text}] : [];
    }
    if (x?.type !== 'VT' || !(cal > 0) || cal === num(old?.cal)) return [];
    const listed = list(s.tables, x), stored = old?.type === 'VT' && old.model === x.model ? num(old.cal) : NaN, from = listed > 0 ? listed : stored;
    if (cal < FACTOR.least || cal > FACTOR.most) return [{name: x.name, text: `The calibration ${cal} is outside the usual ${FACTOR.least} to ${FACTOR.most}.`}];
    return Math.abs(cal / from - 1) > ODD ? [{name: x.name, text: `The calibration ${cal} is far from ${from}, ${listed > 0 ? 'the usual one for this model' : 'the one before'}. Every CT that uses this voltage will be off if it is wrong.`}] : [];
  });
}
// Voltage inputs whose stored factor a save replaced: [{channel, name, cal, now}].
export const replaced = (old, now) => (old?.inputs ?? []).flatMap((x, i) => {
  const next = now.inputs?.[i];
  return x?.type === 'VT' && next?.type === 'VT' && num(x.cal) > 0 && num(x.cal) !== num(next.cal) ? [{channel: i, name: next.name, cal: x.cal, now: next.cal}] : [];
});
// Every save copies the old configuration to the card, so the factors of the
// last five saves are there. Newest first, without repeats.
export async function earlier(channel) {
  const files = (await get('/list?dir=/backup')).map(f => /^config-(\d{4})(\d\d)(\d\d)(\d\d)(\d\d)(\d\d)-[\da-f]{8}\.txt$/.exec(f.name)).filter(Boolean).sort((a, b) => a[0] < b[0] ? 1 : -1).slice(0, 5);
  const found = [];
  for (const [name, y, mo, d, h, mi, se] of files) {
    const x = (await get('/backup/' + name).catch(error => { if (error.kind !== 'invalid' && error.kind !== 'http') throw error; }))?.inputs?.[channel];
    if (x?.type === 'VT' && num(x.cal) > 0 && !found.some(f => f.cal === num(x.cal))) found.push({cal: num(x.cal), until: new Date(Date.UTC(y, mo - 1, d, h, mi, se))});
  }
  return found;
}

// ---- The panel ----

// use(factor) puts it into the draft. What was typed survives a redraw of the
// editor in s.calibrate.
export function calibrator(s, channel, x, old, use) {
  const box = el('section', {class: 'su-group su-calibrate'}), own = () => s.calibrate?.channel === channel ? s.calibrate : undefined;
  const stored = old?.type === 'VT' ? num(old.cal) : NaN;
  let parts = [];
  const close = () => { s.calibrate = undefined; draw(); box.querySelector('button').focus(); };

  const active = state => own() === state && state.loop === box && box.isConnected && Date.now() < state.until;
  async function measure(state) {
    if (state.loop === box || !box.isConnected || own() !== state) return;
    state.loop = box; // a panel that was drawn again takes over
    state.until ??= Date.now() + SPAN;
    state.error = '';
    const base = stored > 0 ? stored : 10;
    let expiry;
    while (active(state)) {
      let wait = PAUSE;
      if (!document.hidden) {
        try {
          const {vrms} = await get(`/vcal?channel=${channel}&cal=${base}`);
          if (!active(state)) break;
          state.gauge.add(vrms, base);
          state.error = '';
          // A slow request or a long Retry-After must not leave Use enabled.
          if (vrms > 0) {
            clearTimeout(expiry);
            expiry = setTimeout(() => { if (state.loop === box && box.isConnected) sync(); }, Math.min(STALE + 1, state.until - Date.now()));
          }
        } catch (error) {
          if (!active(state)) break;
          if (['auth', 'forbidden'].includes(error.kind)) { state.error = 'The meter wants the admin login first. Load this page again.'; break; }
          state.error = error.kind === 'busy' ? 'The meter is busy. Trying again.' : 'The meter does not answer. Trying again.';
          wait = Math.max(3000, 1000 * (error.retryAfter || 0));
        }
        sync();
      }
      await new Promise(done => setTimeout(done, Math.min(wait, state.until - Date.now())));
    }
    clearTimeout(expiry);
    if (state.loop !== box) return;
    state.loop = undefined;
    state.gauge = gauge();
    if (own() === state && box.isConnected) sync();
  }

  // Keep the reading taken when the voltage was typed, but only through
  // one uninterrupted run of steady measurements.
  function result(state) {
    if (!active(state) || state.gauge.state !== 'steady') {
      state.basis = undefined;
      state.sure = false;
    } else if (state.measured !== undefined) state.basis ??= state.gauge.mean;
    return solve(state.measured, state.basis, {listed: list(s.tables, x), stored});
  }
  const sync = () => parts.forEach(p => p.sync());

  function draw() {
    const state = own();
    parts = [];
    if (!state) {
      swap(box, el('h3', {}, 'Calibration with a voltmeter'), el('p', {class: 'su-help'}, 'For a transformer from the list this is optional. For a generic one it is needed.'),
        el('div', {class: 'su-actions'}, button('Calibrate', () => { s.calibrate = {channel}; draw(); box.querySelector('input').focus(); })));
      return;
    }
    state.gauge = gauge();
    const big = el('strong'), how = el('span'), lost = el('p', {class: 'su-note', 'data-level': 'warn', role: 'status'});
    const several = vts(s.doc.tree).length > 1 || ['split', 'three', 'three_delta'].includes(s.doc.tree.device?.service);
    const typed = field('The voltmeter shows, volts', number(state.measured, value => { Object.assign(state, {measured: value, basis: undefined, sure: false}); sync(); }), {
      error: () => result(state).reason, help: 'Read both at the same time. The mains voltage moves by a volt or two all day.'});
    const table = el('div'), more = el('div'), odd = el('div'), act = el('div', {class: 'su-actions'});
    const back = el('div', {class: 'su-actions'});
    let shown, saw;
    parts = [typed, {sync: () => {
      const {gauge: g, error} = state, at = g.state, now = stored > 0 ? stored : num(x.cal);
      big.textContent = at === 'silent' ? '0 V' : g.count && now > 0 ? fmt(g.mean * now, 'V', 1) : '—';
      how.textContent = at === 'steady' ? 'steady' : at === 'waiting' && g.count ? g.count < FEW ? `measuring, ${g.count} of ${FEW}` : 'moving, wait a moment' : '';
      const text = at === 'silent' ? 'The meter sees no voltage here. Check that the transformer is plugged in at both ends. Without a reading there is nothing to calibrate.'
        : error || (at === 'failed' ? 'The meter could not measure this input. Trying again.' : !state.loop && state.until ? 'Measuring stopped after 10 minutes.' : '');
      if (lost.textContent !== text) lost.textContent = text;
      lost.hidden = !text;
      const {factor, odd: strange} = result(state), usable = Boolean(factor);
      const going = JSON.stringify([factor, usable, now, x.cal, state.sure, strange, Boolean(state.loop)]);
      if (going !== shown) {
        shown = going;
        const rest = usable ? effects(s, {...s.doc.tree, inputs: s.doc.tree.inputs.map((i, n) => n === channel ? {...i, cal: factor} : i)}).filter(r => r.name !== x.name) : [];
        more.replaceChildren(...rest.length ? [el('details', {class: 'su-more', open: true}, el('summary', {}, 'What changes with it'), effectTable(rest))] : []);
        swap(odd, ...usable && strange ? [el('div', {class: 'su-note', 'data-level': 'warn'}, el('p', {}, strange), el('label', {class: 'su-toggle'},
          el('input', {type: 'checkbox', checked: Boolean(state.sure), 'data-k': 'sure', onchange: e => { state.sure = e.target.checked; sync(); }}), el('span', {}, 'I checked them, use it anyway')))] : []);
        const same = factor === num(x.cal);
        swap(act, button(same ? `Factor ${factor} is in your changes` : usable ? `Use factor ${factor}` : 'Use the new factor', () => { if (factor && result(state).factor === factor) use(factor); sync(); }, {class: 'su-primary', 'data-k': 'use', disabled: !usable || same || Boolean(strange && !state.sure)}),
          button('Close', close), ...!state.loop && state.until ? [button('Measure again', () => { state.until = undefined; measure(state); })] : []);
      }
      const row = (what, a, b) => el('tr', {}, el('th', {scope: 'row'}, what), el('td', {}, a), el('td', {}, b));
      const cells = [['Factor', now > 0 ? String(now) : '—', usable ? String(factor) : '—'], ['Reading', big.textContent, usable && g.count ? fmt(g.mean * factor, 'V', 1) : '—']];
      if (usable && now > 0) cells.push(['Change', '', `${factor >= now ? '+' : '−'}${fmt(Math.abs(factor / now - 1) * 100, '%', 1)}`]);
      const sign = JSON.stringify(cells);
      if (sign !== saw) {
        saw = sign;
        table.replaceChildren(el('table', {class: 'su-effect'}, el('thead', {}, el('tr', {}, ...['', stored > 0 ? 'Now' : 'As entered', 'New'].map(t => el('th', {scope: 'col'}, t)))), el('tbody', {}, ...cells.map(c => row(...c)))));
      }
    }}];
    const offer = (cal, text) => button(`Use ${cal}`, () => { use(cal); sync(); }, {title: text, 'data-k': 'use' + cal});
    const listed = list(s.tables, x);
    const look = button('Look for earlier factors', async event => {
      event.target.disabled = true;
      try {
        const found = (await earlier(channel)).filter(f => f.cal !== num(x.cal));
        back.replaceChildren(...found.flatMap(f => [offer(f.cal), el('span', {class: 'su-help'}, `was in use until ${f.until.toLocaleString([], {dateStyle: 'medium', timeStyle: 'short'})}`)]),
          ...found.length ? [] : [el('span', {class: 'su-help'}, 'The copies on the SD card have no other factor for this input.')]);
      } catch { event.target.disabled = false; back.replaceChildren(look, el('span', {class: 'su-help'}, 'The copies on the SD card can’t be read now.')); }
    });
    back.append(...listed > 0 ? [offer(listed), el('span', {class: 'su-help'}, 'is the value from the model list.')] : [], look);
    swap(box, el('h3', {}, 'Calibration with a voltmeter'),
      el('p', {class: 'su-note', 'data-level': 'warn'}, 'Mains voltage can kill. Use a plug-in power meter, or a voltmeter made for mains outlets if you know how to use one. Never open a panel or touch bare wires for this.'),
      el('ol', {class: 'su-steps'}, el('li', {}, `Plug the power meter in next to the voltage transformer${several ? '. It must be the same outlet or power strip, because another outlet can be on another line' : ''}.`),
        el('li', {}, 'Wait until the reading below is steady, then type what the power meter shows.'),
        el('li', {}, 'Compare the new reading with it for a moment. 0.2 V apart is as good as it gets. Then use the factor and save.')),
      el('div', {class: 'su-meter'}, el('small', {}, stored > 0 ? 'The meter measures' : 'The meter measures, with the factor above'), big, how), lost, typed, table, odd, more,
      el('p', {class: 'su-help'}, 'It counts from the save on. Energy that is already stored stays as it was.'), act,
      el('details', {class: 'su-more'}, el('summary', {}, 'Go back to another factor'), back));
    sync();
    // Not on the page yet when the editor draws for the first time.
    setTimeout(() => measure(state));
  }
  draw();
  return box;
}
