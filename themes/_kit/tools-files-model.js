// Which files are whose, and how to edit a text file without changing more than
// was typed. No page code. The meter's own guard (webServer.cpp, removePath and
// handleFileUpload) leaves out some files that it needs, so this one is stricter.
export const LIMIT = 32768; // a larger text is shown from its end
export const TAIL = 10000;
export const UPLOAD = 1048576;

// Pages that are also built into the firmware. It answers with its own copy, so
// the one on the card can't even be read here.
const web = /^\/(?:index\.htm|edit\.htm|cnfstyle\.css|iotanav\.js|bootstrap\.min\.(?:css|js)|prism\.min\.js|codearea\.js|favicon\.ico)(?:\.gz)?$/;
const taken = /^\/(?:recovery|login|steadfast-api\.v1\.js|graphs?|graph2?\.(?:htm|js)|graph2|uplot\.min\.(?:js|css))(?:[./].*)?$/;

// IotaLog::saveDamaged appends the meter's local time as an unsigned decimal.
export function setAside(path) {
  const match = /^\/iotawatt\/(?:iotalog|histlog|integrations\/[^\/\\~:*?"<>|\x00-\x1f]+)\.log\.damaged-(0|[1-9]\d{0,9})$/i.exec(path);
  return !!match && Number(match[1]) <= 0xffffffff;
}

// {why, to, read, edit, remove}: read, edit and remove say what this page
// offers. why explains what it doesn't, and to is where that can be done.
export function rules(path, type = 'file') {
  const p = path.toLowerCase(), locked = (why, more) => ({read: false, edit: false, remove: false, why, ...more});
  if (/[\\~]|[. ](?:\/|$)|\/\//.test(p)) return locked('The meter can’t reach a name like this. Use the card in a computer.');
  if (/^\/esp_spiffs(?:\/|$)/.test(p)) return locked('In the meter’s own memory: its settings, such as the burden values.', {read: true});
  if (/^\/iotawatt\/iotamsgs\./.test(p)) return locked('The message log.', {to: ['Messages', '#/tools/messages']});
  if (/^\/iotawatt\/(?:auth|config|trust|update)\./.test(p)) return locked('Passwords and settings. The meter gives them to nobody.');
  if (type === 'file' && setAside(path)) return {read: true, edit: false, remove: true, why: 'Set aside. The meter no longer writes to this log.'};
  if (/^\/iotawatt(?:\/|$)/.test(p)) return locked('The energy logs and settings of the meter.', {read: true});
  if (/^\/config[^/]*$/.test(p)) return locked('The configuration, with the passwords of your uploads.', {to: ['Backup', '#/tools/backup']});
  if (/^\/themes(?:\/|$)/.test(p)) return locked('The files of a theme belong together, and this page may be one of them.', {read: true, to: ['Themes in Recovery', '/recovery#themes']});
  if (p === '/tables.txt.gz') return locked('Browsers would get it instead of tables.txt, but the meter would not.', {read: true});
  if (p === '/tables.txt') return {read: true, edit: true, remove: false, why: 'The sensor models. The meter needs this file.'};
  if (/^\/backup\/./.test(p)) return {read: true, edit: false, remove: true, why: 'A copy of the configuration.', to: ['Backup', '#/tools/backup']};
  if (p === '/download/upload.tmp') return locked('The meter uses it during a firmware update.');
  if (web.test(p)) return locked('A page of the built-in UI. The meter has its own copy.');
  if (taken.test(p) || p.endsWith('.src')) return {read: false, edit: false, remove: true, why: 'The meter uses this address itself, so the file can’t be opened here.'};
  return {read: true, edit: true, remove: true};
}
export const isText = path => /\.(?:txt|json|jsonl|csv|md|ini|yaml|yml|xml|htm|html|css|js|svg|old|alt|bak|pem)$/i.test(path);
export const isJson = path => /\.json$|^\/tables\.txt$/i.test(path);

// A name for something new in a folder. The meter stores names in lower case.
export function nameProblem(folder, name, kind, taken = []) {
  if (!name) return 'Enter a name.';
  if (!/^[\w ()+,.@=-]+$/.test(name)) return 'Use letters without accents, digits, spaces and _ - . ( ) + , @ =';
  if (/^[. ]|[. ]$/.test(name)) return 'A name can’t start or end with a point or a space.';
  // PUT /edit takes any path with a point for a file, also in the folders above.
  if (kind === 'folder' && name.includes('.')) return 'A folder name can’t have a point.';
  if (kind === 'folder' && folder.includes('.')) return 'The meter can’t make a folder below one with a point in its name.';
  if (kind === 'text' && !isText(name)) return 'Give it an ending for text, for example .txt or .json.';
  const path = join(folder, name);
  if (path.length > 200) return 'The name is too long.';
  if (taken.some(x => x.toLowerCase() === name.toLowerCase())) return kind === 'upload' ? undefined : 'This name is already there.';
  const {edit, why} = rules(path);
  return edit ? undefined : `This name can’t be used here. ${why}`;
}
export const join = (folder, name) => (folder === '/' ? '/' : folder + '/') + name;
// The address of a file. Names can have signs that mean something in one.
export const address = path => path.split('/').map(encodeURIComponent).join('/');

// The file itself, as a download: never a packed sibling or the firmware's own copy.
export const raw = path => address(path) + '?download=true';

// The ETag of a file on the card is its size, time and place, and a number that
// is new after every start of the meter. Undefined if the answer was about
// something else, such as a packed sibling, or the firmware has no such ETag.
export const bootOf = headers => facts(headers, true)?.boot;
export function facts(headers, packed) {
  const [, version, size, boot] = /^W\/"((\d+)-\d+-\d+)-([\da-f]+)"$/.exec(headers.get('ETag') ?? '') ?? [];
  return version && (packed || !headers.get('Content-Encoding')) ? {version, size: Number(size), boot} : undefined;
}
export const bytes = n => n === undefined || n === null ? '' : n < 1024 ? `${n} B` : n < 1048576 ? `${(n / 1024).toFixed(n < 10240 ? 1 : 0)} KB` : n < 1073741824 ? `${(n / 1048576).toFixed(1)} MB` : `${(n / 1073741824).toFixed(2)} GB`;

export const equal = (a, b) => a.length === b.length && a.every((x, i) => x === b[i]);
// A text field turns every line end into \n. Remember how the file had them.
export function decode(data) {
  let text;
  try { text = new TextDecoder('utf-8', {fatal: true, ignoreBOM: true}).decode(data); } catch { return null; }
  if (text.includes('\0')) return null;
  const dos = (text.match(/\r\n/g) ?? []).length, all = (text.match(/\r\n|\r|\n/g) ?? []).length;
  return {text: text.replace(/\r\n?/g, '\n'), end: dos && dos >= all - dos ? '\r\n' : '\n', mixed: dos !== all && /\r/.test(text)};
}
export const encode = (text, end = '\n') => new TextEncoder().encode(text.replace(/\r\n?|\n/g, end));
