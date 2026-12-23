export const $ = query => document.querySelector(query);

// el('td', {className: 'x', onclick}, 'text', node). Null children are skipped.
export function el(tag, props, ...children) {
  const node = document.createElement(tag);
  for (const [name, value] of Object.entries(props || {})) {
    // Not every browser reflects these as properties.
    if (/^(role|aria-)/.test(name)) node.setAttribute(name, value);
    else node[name] = value;
  }
  node.append(...children.filter(child => child != null));
  return node;
}
export const link = (text, href) => el('a', {href}, text);

export function svg(tag, attributes, ...children) {
  const node = document.createElementNS($('svg').namespaceURI, tag);
  for (const [name, value] of Object.entries(attributes)) node.setAttribute(name, value);
  node.append(...children);
  return node;
}

// Leave the DOM alone when nothing changed, so a selection survives a refresh.
export function text(node, value) {
  if (node.textContent !== value) node.textContent = value;
}

// A reading with a quiet unit: "3,250 W". Missing readings have no unit.
export function reading(node, value) {
  if (node.reading === value) return;
  node.reading = value;
  const [, digits, unit] = /^(\S+)(?: (.+))?$/.exec(value);
  node.replaceChildren(digits, ...(unit ? [' ', el('small', null, unit)] : []));
}

// Show one node per item, [key, ...]. Nodes keep their identity, and stay in the
// document, as long as their key does, so focus and selections survive.
const kept = new WeakMap();
export function sync(box, items, make, fill) {
  const old = kept.get(box) || new Map(), now = new Map();
  for (const item of items) now.set(item[0], old.get(item[0]) || make(item));
  for (const [key, node] of old) if (!now.has(key)) node.remove();
  items.forEach((item, i) => {
    const node = now.get(item[0]);
    if (box.children[i] !== node) box.insertBefore(node, box.children[i] || null);
    fill(node, item);
  });
  kept.set(box, now);
}

export const panel = (title, className, ...children) =>
  el('section', {className: 'panel ' + className}, el('h2', null, title), ...children);
export const pairs = (list, rows) => sync(list, rows, ([name]) => el('div', null, el('dt', null, name), el('dd')),
  (node, [, value]) => text(node.lastChild, value));

const clock = new Intl.DateTimeFormat(undefined, {hour: 'numeric', minute: '2-digit', second: '2-digit'});
export const time = t => clock.format(t);
export const channel = ch => 'CH' + String(ch).padStart(2, '0');
export function badge(phase, name) {
  return el('span', {className: 'phase', title: name === 'Unknown' ? 'Phase could not be worked out from the wiring' : ''},
    name === 'Unknown' ? '?' : name || '—');
}
export function mark(node, phase) {
  node.dataset.phase = phase?.length === 2 ? 'pair' : phase || 'none';
  return node;
}
