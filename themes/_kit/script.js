// Virtual outputs. The meter reads a script strictly from left to right: there
// is no precedence, only parentheses. Tokens keep their own text, so printing
// an unchanged script returns the same bytes.
export const LIMITS = {inputs: 15, constants: 31, depth: 8, virtual: 31};
export const units = ['Watts', 'Volts', 'Amps', 'Hz', 'PF', 'VA', 'VAR', 'VARh'];
export const symbols = {'+': '+', '-': '−', '*': '×', '/': '÷', '<': 'min', '>': 'max', '|': 'abs', '(': '(', ')': ')'};
const binary = '+-*/<>';

const kinds = [
  ['input', /@(\d+)/y],
  ['number', /#([+-]?(?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?)/iy],
  ['integrator', /!([+-]?)([^=+\-*/<>|()]+)/y],
  ['virtual', /~(\d+)/y],
  ['op', /[-+*/<>|()]/y],
];

// {tokens} or {tokens: null, reason}. A script this can't read is kept as it is.
export function parse(script) {
  if (typeof script !== 'string') return {tokens: null, reason: 'It is stored in the format of an old release.'};
  const tokens = [];
  for (let at = 0; at < script.length;) {
    let found;
    for (const [type, pattern] of kinds) {
      pattern.lastIndex = at;
      if (!(found = pattern.exec(script))) continue;
      const part = {type, raw: found[0]};
      if (type === 'input' || type === 'virtual') part.n = Number(found[1]);
      if (type === 'number') part.value = Number(found[1]);
      if (type === 'integrator') Object.assign(part, {method: found[1], name: found[2]});
      tokens.push(part);
      break;
    }
    if (!found) {
      return {tokens: null, reason: script[at] === '=' ? 'The meter stops reading at "=".'
        : `This editor does not know "${script.slice(at, at + 8)}" at position ${at + 1}.`};
    }
    at += found[0].length;
  }
  return {tokens};
}
export const print = tokens => tokens.map(t => t.raw).join('');
const isOp = (t, set) => t?.type === 'op' && set.includes(t.raw);
const isValue = t => Boolean(t) && (t.type !== 'op' || t.raw === ')' || t.raw === '|');

export function text(part, inputs = []) {
  if (part.type === 'input') return inputs[part.n]?.name || `Input ${part.n}`;
  if (part.type === 'number') return part.raw.slice(1).replace('-', '−');
  if (part.type === 'integrator') return `${part.name}${{'+': ' (positive)', '-': ' (negative)'}[part.method] ?? ' (net)'}`;
  if (part.type === 'virtual') return part.n ? `Simulated ${part.n}` : 'Simulated solar';
  return symbols[part.raw];
}
export const describe = (tokens, inputs) => tokens.map(t => text(t, inputs)).join(' ').replace(/\( /g, '(').replace(/ \)/g, ')');

// Problems as {level, at, text}: an error is something the meter would refuse
// or misread, a warning is probably a mistake, a note explains.
export function check(tokens, {inputs = [], integrators = [], unit = 'Watts'} = {}) {
  const found = [], add = (level, at, message) => found.push({level, at, text: message});
  const name = t => `"${text(t, inputs)}"`;
  const open = [];
  let sum = false, order = false;
  tokens.forEach((t, at) => {
    const before = tokens[at - 1], start = !before || isOp(before, '(');
    if (t.type !== 'op' || t.raw === '(') {
      if (isValue(before)) add('error', at, `Put an operator between ${name(before)} and ${name(t)}.`);
    } else if (t.raw === '|') {
      if (!isValue(before)) add('error', at, '"abs" goes after the value it applies to.');
    } else if (t.raw === ')') {
      if (!open.length) add('error', at, 'This ")" has no "(" before it.');
      else if (isOp(before, '(')) add('error', at, 'There is nothing between these parentheses.');
      else if (!isValue(before)) add('error', at, `A value is missing after ${name(before)}.`);
    } else if (start ? !'+-'.includes(t.raw) : !isValue(before)) {
      add('error', at, start ? `${name(t)} needs a value before it.` : `A value is missing between ${name(before)} and ${name(t)}.`);
    }
    if (isOp(t, '(')) { open.push({at, sum}); sum = false; }
    if (isOp(t, ')') && open.length) ({sum} = open.pop());
    if (isOp(t, '+-') && !start) sum = true;
    if (isOp(t, '*/')) order ||= sum;
    if (open.length === LIMITS.depth + 1 && isOp(t, '(')) add('error', at, `The meter allows ${LIMITS.depth} levels of parentheses.`);
    if (t.type === 'input') {
      const input = inputs[t.n];
      if (t.n >= LIMITS.inputs) add('error', at, `There is no input ${t.n}. The meter has inputs 0 to ${LIMITS.inputs - 1}.`);
      else if (!input) add('warning', at, `Input ${t.n} is not set up, so it counts as 0.`);
      else if (input.type === 'VT' && !['Volts', 'Hz'].includes(unit)) add('warning', at, `${name(t)} is a voltage input. In ${unit} its reading is not meaningful.`);
    }
    if (t.type === 'virtual' && t.n > LIMITS.virtual) add('error', at, `There is no simulated input ${t.n}. The meter knows 0 to ${LIMITS.virtual}.`);
    // It reads numbers as 32-bit floats.
    if (t.type === 'number' && !Number.isFinite(Math.fround(t.value))) add('error', at, `${name(t)} is too large for the meter.`);
    if (t.type === 'number' && t.value && !Math.fround(t.value)) add('error', at, `${name(t)} is too small for the meter, which reads it as 0.`);
    // integrators is false inside an integrator.
    if (t.type === 'integrator' && !(Array.isArray(integrators) && integrators.some(i => i?.name === t.name))) add('error', at, integrators ? `There is no integrator called "${t.name}".` : 'An integrator can’t use another integrator.');
    if (isOp(before, '/') && t.type === 'number' && !t.value) add('warning', at, 'Dividing by 0 gives 0.');
  });
  const last = tokens.at(-1);
  if (!last) add('error', 0, 'Add at least one input or number.');
  else if (!isValue(last)) add('error', tokens.length - 1, `A value is missing after ${name(last)}.`);
  for (const {at} of open) add('error', at, 'This "(" is never closed.');
  if (tokens.filter(t => t.type === 'number').length > LIMITS.constants) add('error', tokens.length - 1, `The meter allows ${LIMITS.constants} numbers in one output.`);
  if (order) add('note', 0, 'The meter works from left to right: 2 + 3 × 4 is 20. Use parentheses to change that.');
  return found.sort((a, b) => a.at - b.at);
}

// The meter's own arithmetic (IotaScript.cpp) on one reading. read(channel)
// returns {main: watts or volts, second: VA or Hz, volts, hz}. Null if a part
// is missing or needs the logs, such as an integrator.
export function evaluate(tokens, unit, read) {
  const known = {watts: 'Watts', volts: 'Volts', amps: 'Amps', hz: 'Hz', pf: 'PF', va: 'VA', var: 'VAR', varh: 'VAR', wh: 'Watts', kwh: 'kWh', vah: 'VA'};
  const as = known[String(unit).toLowerCase()] ?? 'Watts';
  const value = (t, u) => {
    if (t.type === 'number') return t.value;
    if (t.type !== 'input') return NaN;
    const {main, second, volts, hz} = read(t.n) ?? {};
    if (u === 'Watts') return main ?? NaN;
    if (u === 'VA') return second ?? NaN;
    if (u === 'Volts') return volts ?? NaN;
    if (u === 'Hz') return hz ?? NaN;
    if (u === 'Amps') return volts ? (second ?? NaN) / volts : volts ?? NaN;
    return second == null || main == null ? NaN : Math.sqrt(Math.max(0, second ** 2 - main ** 2));
  };
  const apply = (a, op, b) => op === '+' ? a + b : op === '-' ? a - b : op === '*' ? a * b
    : op === '/' ? (b === 0 ? 0 : a / b) : op === '<' ? Math.min(a, b) : Math.max(a, b);
  const run = u => {
    let at = 0;
    const level = () => {
      let result = 0, op = '+', operand = 0;
      for (; at < tokens.length; at++) {
        const t = tokens[at];
        if (isOp(t, binary)) {
          result = apply(result, op, operand);
          op = t.raw;
          operand = '*/'.includes(op) ? 1 : 0;
        } else if (isOp(t, '|')) operand = Math.abs(operand);
        else if (isOp(t, '(')) { at++; operand = level(); }
        else if (isOp(t, ')')) break;
        else operand = value(t, u);
      }
      return apply(result, op, operand);
    };
    return level();
  };
  let result;
  if (as === 'VA' || as === 'PF') {
    const w = run('Watts');
    const measured = as === 'PF' && tokens.length === 1 && tokens[0].type === 'input';
    const va = measured ? run('VA') : Math.hypot(run('VAR'), w);
    if (!Number.isFinite(va)) return null;
    result = as === 'VA' ? va : va === 0 ? 0 * w : w / va;
  } else if (as === 'kWh') result = run('Watts') / 1000;
  else result = run(as);
  return Number.isFinite(result) ? result : null;
}

// Channel readings for evaluate(), from the kit's readings().
export const channels = (inputs, reference) => n => {
  const row = inputs.find(i => i.ch === n);
  if (!row) return {main: 0, second: 0, volts: 0, hz: 0};
  if (row.vt) return {main: row.value, second: row.hz, volts: row.value, hz: row.hz};
  const {vt, scale} = reference(n), v = inputs.find(i => i.ch === vt);
  return {main: row.value, second: row.va, volts: v?.value == null ? null : v.value * scale, hz: v?.hz};
};

// ---- Editing. A state is {tokens, at}: at is the caret, before tokens[at]. ----

export const make = {
  input: n => ({type: 'input', n, raw: '@' + n}),
  integrator: (name, method = '') => ({type: 'integrator', name, method, raw: '!' + method + name}),
  op: raw => ({type: 'op', raw}),
};
const number = raw => ({type: 'number', raw, value: Number(raw.slice(1)) || 0});
const splice = ({tokens, at}, from, remove, ...items) => ({
  tokens: [...tokens.slice(0, from), ...items, ...tokens.slice(from + remove)], at: at + items.length - (from < at ? remove : 0)});

// token is one from make. A value put right after another value gets a "+".
export function insert(state, part) {
  const {tokens, at} = state, before = tokens[at - 1];
  if (isOp(part, binary) && isOp(before, binary)) return splice(state, at - 1, 1, part);
  if (part.type !== 'op' && isValue(before)) return splice(state, at, 0, make.op('+'), part);
  return splice(state, at, 0, part);
}
// One keystroke: a digit, ".", an operator, or a named action. Null if it isn't ours.
export function press(state, stroke) {
  const {tokens, at} = state, before = tokens[at - 1];
  const digits = before?.type === 'number' ? before : null;
  if (/^[\d.]$/.test(stroke)) {
    if (digits) {
      const body = digits.raw.slice(1);
      if (stroke === '.' && /[.e]/i.test(body)) return state;
      return splice(state, at - 1, 1, number('#' + (/^-?0$/.test(body) && stroke !== '.' ? body.replace('0', stroke) : body + stroke)));
    }
    const fresh = number(stroke === '.' ? '#0.' : '#' + stroke);
    return isValue(before) ? splice(state, at, 0, make.op('+'), fresh) : splice(state, at, 0, fresh);
  }
  if (stroke.length === 1 && Object.hasOwn(symbols, stroke)) return insert(state, make.op(stroke));
  switch (stroke) {
    case 'sign': return digits ? splice(state, at - 1, 1, number('#' + (digits.raw[1] === '-' ? digits.raw.slice(2) : '-' + digits.raw.slice(1).replace('+', '')))) : state;
    case 'back': {
      if (!before) return state;
      const short = digits?.raw.slice(0, -1);
      return short && /\d\.?$/.test(short) ? splice(state, at - 1, 1, number(short)) : splice(state, at - 1, 1);
    }
    case 'delete': return at < tokens.length ? splice(state, at, 1) : state;
    case 'clear': return {tokens: [], at: 0};
    case 'left': return {tokens, at: Math.max(0, at - 1)};
    case 'right': return {tokens, at: Math.min(tokens.length, at + 1)};
    case 'home': return {tokens, at: 0};
    case 'end': return {tokens, at: tokens.length};
  }
  return null;
}
