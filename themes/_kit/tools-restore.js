// A configuration file to restore: is it one, what is in it, what does it change.
import {parse} from './config-json.js';
import {check, size, LIMIT} from './config.js';
import {failure} from './tools-io.js';

const names = list => (Array.isArray(list) ? list : []).filter(Boolean).map(x => String(x.name ?? ''));
export const services = {influxdb: 'InfluxDB 1', influxdb2: 'InfluxDB 2', emoncms: 'Emoncms', pvoutput: 'PVOutput'};

// Classic Restore writes the original file, comments included. Match quoted
// strings first so comment marks inside a token or a URL stay untouched.
const bare = text => text.replace(/"(?:[^"\\]|\\.)*"|\/\*[\s\S]*?\*\/|\/{2}[^\r\n]*/g, part => part.startsWith('"') ? part : ' ');
// The meter's own configuration can hold comments too.
export function readable(text) {
  try { return JSON.parse(bare(text)); } catch { return undefined; }
}

// The stored text, or an error that says why it can't be used. The meter also
// reads comments, but the pages here don't, so they are left out.
export function candidate(text) {
  const bad = (why = 'This isn’t an IoTaWatt configuration file') => failure('input', why);
  const source = text.replace(/^\uFEFF/, '');
  text = bare(source);
  let tree;
  try { tree = parse(text).root; }
  catch (error) { throw bad(error.kind === 'damaged' ? `This file can’t be used. ${error.message}` : undefined); }
  if (source.includes('\uFFFD') || JSON.stringify(tree).includes('\uFFFD')) throw bad('Choose a UTF-8 backup without replacement characters');
  if (!tree || typeof tree !== 'object' || !tree.device || !Array.isArray(tree.inputs)) throw bad();
  const problem = check(tree);
  if (problem) throw bad(`This file can’t be used. ${problem.message}`);
  if (size(text) > LIMIT) throw bad('This file is larger than the 16 KiB the meter can store');
  return {text, tree};
}

// What to know before it replaces `now`, the stored tree or null. The meter
// refuses another name while it has passwords.
export function effects(tree, now, locked) {
  const name = tree.device.name || 'no name', old = now?.device?.name, count = (list, one) => { const n = names(list).length; return `${n} ${one}${n === 1 ? '' : 's'}`; };
  const uploads = Object.keys(services).filter(id => tree[id]).map(id => services[id]);
  const other = Boolean(old && tree.device.name && tree.device.name !== old), missing = (a, b) => names(a).filter(x => !names(b).includes(x));
  const gone = now ? [...missing(now.inputs, tree.inputs), ...missing(now.outputs, tree.outputs)] : [], logs = now ? missing(now.integrators, tree.integrators) : [];
  return {
    name, blocked: other && locked,
    holds: `${[count(tree.inputs, 'input'), count(tree.outputs, 'output'), count(tree.integrators, 'integrator')].join(', ')}, ${uploads.length ? 'uploads to ' + uploads.join(', ') : 'no uploads'}.`,
    lines: [
      other && `It is from another meter. “${old}” will be called “${name}”.`,
      gone.length && `These names disappear, and Home Assistant sensors with them: ${gone.join(', ')}.`,
      logs.length && `These integrators are not in the file, so the meter deletes their logs: ${logs.join(', ')}. That can’t be undone.`,
    ].filter(Boolean),
  };
}
