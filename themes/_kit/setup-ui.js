// Small page helpers for the Setup modules. Markup only: class names start with
// "su-" and a theme styles them. Text always goes in as text.
let ids = 0;
export function el(tag, props = {}, ...children) {
  const node = document.createElement(tag);
  for (const [name, value] of Object.entries(props)) {
    if (value === undefined || value === null) continue;
    if (name === 'class') node.className = value;
    else if (name in node && !name.startsWith('aria')) node[name] = value;
    else node.setAttribute(name, value);
  }
  node.append(...children.flat().filter(x => x !== null && x !== undefined && x !== false));
  return node;
}
// data-k names a control, so focus can return to it after a rebuild.
export const button = (text, onclick, props) => el('button', {type: 'button', onclick, 'data-k': text, ...props}, text);
export const link = (text, href, props) => el('a', {href, ...props}, text);
export const note = (text, level = 'info') => el('p', {class: 'su-note', 'data-level': level}, text);

// A labelled control. sync() on the result refreshes the help and error lines.
export function field(label, control, {help, error, focus} = {}) {
  const id = control.id ||= `su-${++ids}`;
  control.dataset.k = focus ?? label;
  const hint = el('p', {id: id + 'h', class: 'su-help'}), wrong = el('p', {id: id + 'e', class: 'su-error', role: 'alert'});
  control.setAttribute('aria-describedby', `${id}h ${id}e`);
  const node = el('div', {class: 'su-field'}, el('label', {htmlFor: id}, label), el('div', {}, control, hint, wrong));
  const say = (line, value) => {
    const text = (typeof value === 'function' ? value() : value) ?? '';
    if (line.textContent !== text) line.textContent = text;
    line.hidden = !text;
    return text;
  };
  node.sync = () => {
    say(hint, help);
    control.setAttribute('aria-invalid', String(Boolean(say(wrong, () => control.hint?.() ?? (typeof error === 'function' ? error() : error)))));
  };
  return node;
}
export const text = (value, oninput, props) => el('input', {type: 'text', autocomplete: 'off', spellcheck: false, value: value ?? '', oninput: e => oninput(e.target.value), ...props});
// Empty means "not set". Anything else that is no number becomes NaN, which
// the checks report and the save refuses. One comma is a decimal comma, except
// before exactly three digits: 1,732 is √3 to some readers and a large number
// to others. A whole number takes no separator at all.
const tidy = raw => raw.trim().replace(/[−‐‑‒–—﹣－]/g, '-');
export function parsed(raw, whole) {
  raw = tidy(raw);
  if (!raw) return undefined;
  if (whole) return /^\+?\d+$/.test(raw) ? Number(raw) : NaN;
  if (/,\d{3}(?!\d)/.test(raw)) return NaN;
  raw = raw.replace(',', '.');
  return /^[+-]?(\d+\.?\d*|\.\d+)(e[+-]?\d+)?$/i.test(raw) ? Number(raw) : NaN;
}
// What to type instead, with the reader's own digits.
export function hint(raw, whole) {
  raw = tidy(raw);
  const bare = raw.replace(/[.,]/g, '');
  if (whole) return /^\+?\d{1,3}([.,]\d{3})+$/.test(raw) ? `Write the whole number without a point or comma: ${bare}.` : undefined;
  if (/^[+-]?\d+,\d{3}$/.test(raw)) return `Write a decimal point: ${raw.replace(',', '.')}.${/^[+-]?0/.test(raw) ? '' : ` Or write ${bare} if you mean that.`}`;
  return raw.includes(',') && Number.isNaN(parsed(raw)) ? 'Write a decimal point, and no comma between thousands.' : undefined;
}
export function number(value, oninput, {whole, ...props} = {}) {
  const box = text(value ?? '', raw => oninput(parsed(raw, whole)), {inputMode: whole ? 'numeric' : 'decimal', ...props});
  box.hint = () => hint(box.value, whole);
  return box;
}
export function select(options, value, onchange, props) {
  const box = el('select', {onchange: e => onchange(e.target.value), ...props});
  for (const [id, name] of options) box.add(new Option(name, id));
  box.value = value;
  return box;
}
export function toggle(label, value, onchange, help) {
  const box = el('input', {type: 'checkbox', checked: Boolean(value), onchange: e => onchange(e.target.checked), 'data-k': label});
  return el('label', {class: 'su-toggle'}, box, el('span', {}, label, help && el('small', {}, help)));
}
export const group = (title, ...children) => el('section', {class: 'su-group'}, el('h3', {}, title), ...children);

// Replace what a node shows and keep the keyboard where it was.
export function swap(node, ...children) {
  const kept = node.contains(document.activeElement) && document.activeElement.dataset.k;
  node.replaceChildren(...children);
  if (kept) [...node.querySelectorAll('[data-k]')].find(x => x.dataset.k === kept)?.focus({preventScroll: true});
}
export const phase = (tag, name, detail) => el('span', {class: 'su-phase', 'data-phase': !tag || tag === 'unknown' || tag === 'none' ? 'off' : tag.length > 1 ? 'pair' : tag}, name, detail && el('small', {}, detail));
