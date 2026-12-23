// Edit JSON as a tree without rewriting what wasn't edited. Every value that
// stays the same keeps its original text: scripts, escapes, number formats and
// keys this version has never heard of.
const wrap = value => value !== null && typeof value === 'object';
const damaged = message => Object.assign(new Error(message), {kind: 'damaged'});

// As the file would say it: an undefined key is a missing key.
export function equal(a, b) {
  if (!wrap(a) || !wrap(b)) return JSON.stringify(a) === JSON.stringify(b);
  const used = x => Object.keys(x).filter(name => x[name] !== undefined);
  return Array.isArray(a) === Array.isArray(b) && used(a).length === used(b).length &&
    used(a).every(name => Object.hasOwn(b, name) && equal(a[name], b[name]));
}

export function parse(text) {
  JSON.parse(text); // reports a syntax error, so the scan below can trust the text
  const origin = new WeakMap();
  let at = 0;
  const blank = () => { while (/[ \t\r\n]/.test(text[at] ?? '')) at++; };
  function value() {
    blank();
    const from = at, open = text[at];
    if (open !== '{' && open !== '[') {
      const atom = /"(?:[^"\\]|\\.)*"|[^\s,\]}]+/y;
      atom.lastIndex = at;
      const raw = atom.exec(text)[0];
      at += raw.length;
      return {value: JSON.parse(raw), raw};
    }
    const result = open === '{' ? {} : [], parts = new Map();
    at++;
    for (blank(); text[at] !== '}' && text[at] !== ']'; blank()) {
      let name = result.length;
      if (open === '{') {
        const title = value();
        name = title.value;
        if (parts.has(name)) throw damaged(`The key "${name}" appears twice in one section`);
        blank();
        at++; // the colon
        parts.set(name, {label: title.raw});
      }
      const child = value();
      parts.set(String(name), {...parts.get(name), ...child});
      // Not plain assignment: "__proto__" is a legal key.
      Object.defineProperty(result, name, {value: child.value, enumerable: true, writable: true, configurable: true});
      blank();
      if (text[at] === ',') at++;
    }
    at++;
    const node = {value: result, raw: text.slice(from, at)};
    origin.set(result, {raw: node.raw, parts});
    return node;
  }
  const root = value().value;

  function print(item) {
    if (typeof item === 'number' && !Number.isFinite(item)) throw damaged('A number is missing');
    if (!wrap(item)) return JSON.stringify(item) ?? 'null';
    const old = origin.get(item), list = Array.isArray(item);
    const names = Object.keys(item).filter(name => list || item[name] !== undefined);
    let same = old?.parts.size === names.length; // in any order: a key that left and came back is no change
    const out = names.map(name => {
      const part = old?.parts.get(name), now = item[name];
      const kept = part && Object.is(part.value, now);
      const raw = kept && !wrap(now) ? part.raw : print(now);
      if (!kept || raw !== part.raw) same = false;
      return list ? raw : (part?.label ?? JSON.stringify(name)) + ':' + raw;
    });
    if (same) return old.raw;
    return list ? `[${out}]` : `{${out}}`;
  }
  return {root, print: () => {
    const raw = print(root);
    const next = raw === origin.get(root)?.raw ? text : raw;
    if (!equal(JSON.parse(next), root)) throw damaged('The edited configuration did not survive a check');
    return next;
  }};
}
