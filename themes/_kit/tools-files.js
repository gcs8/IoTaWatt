import {ask, stream, head, failure, explain, download} from './tools-io.js';
import {whole} from './tools-messages.js';
import {exclusive} from './api.js';
import {remove, upload} from '../../recovery/steadfast-api.v1.js';
import {el, button, link, field, text, group, note, swap} from './setup-ui.js';
import {question, status, single} from './tools-ui.js';
import {pick} from './tools-firmware.js';
import {recall, remember} from './setup-session.js';
import {catalogue} from './setup-model.js';
import {LIMIT, TAIL, UPLOAD, rules, setAside, isText, isJson, nameProblem, join, address, raw, facts, bytes, equal, decode, encode} from './tools-files-model.js';

let dir = '/', draft; // draft: a file in the editor. It survives a visit to another page
export const forget = () => { dir = '/'; draft = undefined; };
const dirty = () => Boolean(draft && !draft.closed && draft.text !== draft.was);
const parent = path => path.slice(0, path.lastIndexOf('/')) || '/';
// Setup keeps the sensor models while the page is open, with changes that are not
// saved. Give it the new ones, or it would go on filling in the old values.
const isTables = path => path.toLowerCase() === '/tables.txt';
function renew(path, data) {
  const kept = isTables(path) && recall();
  if (kept) remember({...kept, tables: catalogue(JSON.parse(new TextDecoder().decode(data)))});
}
const inFlash = path => path.toLowerCase().startsWith('/esp_spiffs'); // it knows no partial reads

export function filesView(s) {
  // Status links only to the two folders where the meter sets logs aside.
  const folder = /^#\/tools\/files(\/iotawatt(?:\/integrations)?)$/.exec(location.hash);
  if (folder) dir = folder[1];
  const {signal} = s, root = el('div', {class: 'to-stack'}), run = single(root), news = status();
  const heading = el('div', {class: 'to-crumbs', role: 'navigation', 'aria-label': 'Folder'}), rows = el('ul', {class: 'su-list to-files'}), more = el('div', {class: 'su-end su-actions'}), form = el('form', {class: 'to-form to-new', hidden: true, noValidate: true});
  const stage = el('div', {});
  let found = [], visit = new AbortController();
  signal.addEventListener('abort', () => visit.abort());
  const guard = event => { if (dirty()) event.preventDefault(); };
  addEventListener('beforeunload', guard);
  signal.addEventListener('abort', () => removeEventListener('beforeunload', guard));
  const act = (words, action) => run(async () => {
    news.say(words);
    try { await action(); }
    catch (error) { if (error.kind !== 'cancelled') news.say(explain(error), 'warn'); }
  });

  // A click while the page is reading waits for its turn.
  const soon = async action => { while (root.hasAttribute('aria-busy') && !signal.aborted) await new Promise(done => setTimeout(done, 60)); if (!signal.aborted) return action(); };

  // ---- The folder ----

  // What was changed gets its size again, the rest keeps the one it has. quiet: a
  // look at the names alone. fresh: nothing is taken for known.
  async function open(path, focus, {changed, quiet, fresh} = {}) {
    const all = JSON.parse((await ask('/list?dir=' + encodeURIComponent(path), {signal})).text);
    if (signal.aborted) throw failure('cancelled');
    const known = new Map(path === dir && !fresh ? found.filter(f => f.name.toLowerCase() !== changed).map(f => [f.name, f.size]) : []);
    dir = path;
    visit.abort();
    visit = new AbortController();
    found = all.filter(f => typeof f?.name === 'string' && !f.name.includes('/') && ['dir', 'file'].includes(f.type)).map(f => ({name: f.name, folder: f.type === 'dir', path: join(path, f.name), size: known.get(f.name)}))
      .sort((a, b) => b.folder - a.folder || a.name.localeCompare(b.name));
    draw();
    if (focus) heading.querySelector('[aria-current]').focus();
    news.say();
    if (!quiet) sizes(visit.signal);
  }
  const enter = (path, options) => soon(() => act('Reading the folder…', () => open(path, true, options)));
  function draw() {
    const parts = dir.split('/').filter(Boolean), step = (name, path, last) => last ? el('b', {tabIndex: -1, 'aria-current': 'location'}, name) : button(name, () => enter(path));
    heading.replaceChildren(step('SD card', '/', !parts.length), ...parts.flatMap((name, i) => ['/', step(name, '/' + parts.slice(0, i + 1).join('/'), i === parts.length - 1)]));
    rows.replaceChildren(...found.map(row), ...found.length ? [] : [el('li', {class: 'su-none'}, 'This folder is empty.')]);
    form.hidden = true;
    const {edit} = rules(join(dir, 'x.txt'));
    for (const b of adding) b.disabled = !edit;
    why.textContent = edit || dir === '/' ? '' : `Nothing can be added here. ${rules(dir, 'dir').why ?? ''}`;
  }
  function row(f) {
    const r = rules(f.path, f.folder ? 'dir' : 'file'), view = !f.folder && r.read && isText(f.name), size = el('output', {}, bytes(f.size)), name = f.folder || view ? button(f.name, () => f.folder ? enter(f.path) : act('Reading the file…', () => show(f)), {class: 'to-name'}) : el('span', {class: 'to-name'}, f.name);
    f.output = size;
    const actions = [
      !f.folder && r.read && button('Download', () => fetchFile(f), {'aria-label': `Download ${f.name}`}),
      !f.folder && r.read && /\.bin$/i.test(f.name) && button('Install…', () => { pick(f.path); location.hash = '#/tools/update'; }, {'aria-label': `Install ${f.name}`}),
      r.remove ? button('Delete…', () => kill(f), {class: 'su-danger', 'aria-label': `Delete ${f.name}`}) : el('span', {class: 'to-lock'}, 'Locked')].filter(Boolean);
    return el('li', {'data-folder': f.folder ? '' : undefined}, name, size, el('div', {class: 'to-do'}, ...actions),
      r.why && el('p', {class: 'su-help'}, r.why, ...r.to ? [' ', link(r.to[0], r.to[1])] : []));
  }
  // The list has no sizes. Ask for each, one after the other, while the reader
  // stays. head() leaves the meter a moment after each: it measures meanwhile.
  async function sizes(signal) {
    const open = found.filter(f => !f.folder && f.size === undefined && rules(f.path).read && !inFlash(f.path)), now = open.slice(0, 60); // each size is a request
    more.replaceChildren();
    for (const f of now) {
      try { f.size = (await head(raw(f.path), signal)).size; }
      catch (error) {
        if (signal.aborted) return;
        if (error.kind === 'busy' || error.kind === 'offline' || error.kind === 'auth') break; // the names are enough
        f.size = null;
      }
      f.output.textContent = f.size === null ? 'size unknown' : bytes(f.size);
    }
    const left = found.filter(f => open.includes(f) && f.size === undefined).length;
    if (left && !signal.aborted) more.replaceChildren(button(`Show the size of ${left} more`, () => sizes(visit.signal)));
  }
  const again = async (focus, options) => { try { await open(dir, focus, options); return true; } catch { return false; } };

  // ---- Download, delete, add ----

  const fetchFile = f => act(`Downloading ${f.name}…`, async () => {
    if (f.size > 8 * UPLOAD) return news.say(`${f.name} has ${bytes(f.size)}. The meter stops after ten seconds, so take such a file from the card with a computer.`, 'warn');
    let data;
    if (isText(f.name) && !inFlash(f.path)) data = await whole(address(f.path), {signal, progress: part => news.say(`Downloading ${f.name}… ${Math.round(100 * part)} %`)});
    else {
      const reply = await stream(raw(f.path), {signal, timeout: 25000});
      if (reply.cut || reply.size && reply.data.length !== reply.size) return news.say(`Not downloaded: only ${bytes(reply.data.length)} of ${bytes(reply.size)} arrived. The meter stops after ten seconds. Take the file from the card with a computer.`, 'warn');
      ({data} = reply);
    }
    download(f.name, data, 'application/octet-stream');
    news.say(`${f.name} is downloaded, ${bytes(data.length)}.`, 'ok');
  });
  const kill = f => run(async () => {
    if (!await question(s.root, {title: `Delete ${f.path}?`, go: 'Delete', danger: true, lines: [f.folder ? 'Everything in this folder goes with it.' : false, 'This can’t be undone.', /^\/backup(\/|$)/i.test(f.path) && 'It is a copy of the configuration that you may need to go back.', dirty() && draft.path.toLowerCase().startsWith(f.path.toLowerCase()) && 'It is open in the editor with changes that are not saved.']})) return;
    // The meter deletes folders recursively. Check the entry is still a file.
    if (setAside(f.path) && (!await again(false, {quiet: true}) || !found.some(x => !x.folder && x.path === f.path)))
      return news.say('Nothing deleted. Read the folder again to check the file.', 'warn');
    news.say(`Deleting ${f.name}…`);
    let problem;
    try { await exclusive(() => remove(f.path, {unsafe: true})); } catch (error) { problem = error; }
    // Ask the card, whatever the answer was.
    const refreshed = await again(true);
    if (problem?.status === 409 && problem.message.startsWith('Nothing deleted:')) return news.say(problem.message, 'warn');
    if (!refreshed) return news.say(`It is not known whether ${f.path} was deleted. ${problem ? explain(problem) : ''} Open the folder again to see.`, 'warn');
    const gone = !found.some(x => x.name.toLowerCase() === f.name.toLowerCase());
    if (gone) { if (draft && !dirty() && (draft.path + '/').toLowerCase().startsWith(f.path.toLowerCase() + '/')) { draft = undefined; edit(); } return news.say(`${f.path} is deleted.`, 'ok'); }
    const partial = f.folder && (problem?.kind === 'offline' || (problem?.status === 409 && problem.message === 'Unsafe SD delete'));
    news.say(`Not deleted. ${problem ? explain(problem) : ''}${partial ? ' Some files in the folder may be gone.' : ''}`, 'warn');
  });

  // One line for a name. kind: folder or text.
  function name(kind) {
    let wrong = '';
    const what = kind === 'folder' ? 'New folder' : 'New text file', box = text('', () => { wrong = ''; line.sync(); }, {maxLength: 80, autocapitalize: 'none'});
    const line = field(`${what} in ${dir === '/' ? 'the SD card' : dir}`, box, {error: () => wrong, help: kind === 'folder' ? 'Without a point.' : 'With an ending, for example notes.txt.'});
    form.onsubmit = event => {
      event.preventDefault();
      const value = box.value.trim().toLowerCase();
      wrong = nameProblem(dir, value, kind, found.map(f => f.name)) ?? '';
      line.sync();
      if (wrong) return box.focus();
      const path = join(dir, value);
      if (kind === 'text') return act('', async () => { if (!await leaving()) return; form.hidden = true; draft = {path, text: '', was: '', bytes: null, end: '\n'}; edit(true); news.say(); });
      act('Making the folder…', async () => {
        let problem;
        try { await ask('/edit?path=' + encodeURIComponent(path), {method: 'PUT'}); } catch (error) { problem = error; }
        const fresh = await again(true), made = found.some(f => f.folder && f.name.toLowerCase() === value);
        if (!fresh) news.say(`It is not known whether the folder was made. ${problem ? explain(problem) : ''}`, 'warn');
        else if (made) news.say(`${path} is there.`, 'ok');
        else news.say(`No folder was made. ${problem ? explain(problem) : ''}`, 'warn');
      });
    };
    swap(form, line, el('div', {class: 'su-actions'}, el('button', {type: 'submit', class: 'su-primary', 'data-k': 'make'}, kind === 'folder' ? 'Make the folder' : 'Open the editor'), button('Cancel', () => { form.hidden = true; })));
    form.hidden = false;
    line.sync();
    box.focus();
  }
  const chooser = el('input', {type: 'file', hidden: true, 'aria-label': 'File to upload', onchange: () => { const [file] = chooser.files; chooser.value = ''; if (file) soon(() => put(file)); }});
  const put = file => act('', async () => {
    const value = file.name.toLowerCase(), path = join(dir, value), wrong = nameProblem(dir, value, 'upload');
    if (wrong) return news.say(`Not uploaded. ${wrong}`, 'warn');
    if (file.size > UPLOAD) return news.say(`Not uploaded. The file has ${bytes(file.size)}, and the meter takes at most 1 MB. Copy it to the card with a computer.`, 'warn');
    const data = new Uint8Array(await file.arrayBuffer());
    if (isTables(path)) {
      try { if (data.length > LIMIT) throw new Error('It is too large.'); JSON.parse(new TextDecoder().decode(data)); }
      catch (error) { return news.say(`Not uploaded. The meter could not read its sensor models then. ${error.message}`, 'warn'); }
    }
    if (!await again(false, {quiet: true})) return news.say('Not uploaded. The meter does not answer.', 'warn');
    const there = found.find(f => f.name.toLowerCase() === value);
    if (there?.folder) return news.say(`Not uploaded. ${path} is a folder.`, 'warn');
    if (there && !await question(s.root, {title: `Replace ${path}?`, go: 'Replace', danger: true, lines: ['A file with this name is there already. Its content is lost.']})) { sizes(visit.signal); return news.say(); }
    news.say(`Uploading ${value}…`);
    // Small files are read back. Of a large one only the meter can say that it is
    // another file than before.
    const small = data.length <= 4 * LIMIT, look = async () => facts((await head(address(path), signal)).headers);
    let problem, before;
    try {
      if (there && !small) before = await look();
      await exclusive(() => upload(path, data, {unsafe: true}));
    } catch (error) { problem = error; }
    if (problem?.kind === 'cancelled') return;
    if (problem?.status) return news.say(`Not uploaded. ${/transfer limit/i.test(problem.message) ? 'It took longer than the ten seconds the meter allows. Copy the file to the card with a computer.' : explain(problem)}`, 'warn');
    let same; // undefined: not known
    try {
      if (small) same = equal((await stream(raw(path), {signal, timeout: 25000})).data, data);
      else {
        const now = await look();
        if (now && now.size !== data.length || now && now.version === before?.version) same = false;
        else if (now && (!there || before)) same = true;
      }
    } catch (error) { if (error.status === 404) same = false; }
    await again(false, {changed: value});
    if (same || same === undefined && !problem) renew(path, data); // Setup would go on with the old one
    if (same) return news.say(`${path} is on the card, ${bytes(data.length)}${small ? ', and reads back the same' : ''}.`, 'ok');
    news.say(same === false ? `${path} is not what was sent. Upload it again.` : !problem ? `The meter took ${path} without a complaint. This page couldn’t check whether it is stored as it was sent.` : `It is not known whether ${path} was stored. The connection broke. Upload it again.`, 'warn');
  });

  // ---- A text file ----

  const leaving = async () => !dirty() || await question(s.root, {title: `Discard the changes to ${draft.path}?`, go: 'Discard', danger: true, lines: ['They are not saved.']});
  async function read(path) {
    const enough = data => data.length > LIMIT, reply = await stream(raw(path), {signal, enough});
    if (reply.data.length > LIMIT) return null;
    if (reply.cut || reply.size && reply.size !== reply.data.length) throw Object.assign(new Error('The file did not arrive completely'), {kind: 'http'});
    return reply.data;
  }
  async function show(f) {
    if (!await leaving()) return news.say();
    const r = rules(f.path), data = f.size > LIMIT ? null : await read(f.path);
    if (!data) {
      const end = await stream(`${address(f.path)}?textpos=-${TAIL}`, {signal});
      draft = {path: f.path, text: new TextDecoder().decode(end.data), closed: `Only the end is shown, ${bytes(end.data.length)}${f.size ? ` of ${bytes(f.size)}` : ''}. A file of more than ${bytes(LIMIT)} can’t be edited here: saving a part would lose the rest.`};
      draft.was = draft.text;
    } else {
      const plain = decode(data);
      draft = plain ? {path: f.path, text: plain.text, was: plain.text, bytes: data, end: plain.end, mixed: plain.mixed, closed: r.edit ? undefined : `${r.why} It can only be read here.`}
        : {path: f.path, text: '', was: '', closed: 'This is not plain text, so it can’t be shown.'};
    }
    news.say();
    edit(true);
  }
  function edit(focus) {
    if (!draft) return stage.replaceChildren();
    const said = status(), area = el('textarea', {id: 'to-text', rows: 18, spellcheck: false, autocapitalize: 'none', autocomplete: 'off', wrap: 'off', readOnly: Boolean(draft.closed), value: draft.text, 'aria-describedby': 'to-about', oninput: () => { draft.text = area.value; said.say(); sync(); }});
    let saving = false; // a second click must not save again after a no to the first
    const save = async () => { if (saving) return; saving = true; try { await soon(() => run(async () => { if (draft && (dirty() || draft.bytes === null)) await store(said, sync); })); } finally { saving = false; } };
    const keep = button('Save', save, {class: 'su-primary'}), drop = button('Undo all changes', () => { area.value = draft.text = draft.was; sync(); }), state = el('span', {class: 'su-help'});
    function sync() {
      keep.disabled = drop.disabled = !dirty() && draft.bytes !== null;
      state.textContent = draft.closed ? '' : draft.bytes === null ? 'New, not saved yet' : dirty() ? 'Not saved' : '';
    }
    // Not in the middle of a save: that would go on after "Discard".
    const close = () => soon(async () => { if (!draft || !await leaving()) return; draft = undefined; edit(); heading.querySelector('[aria-current]').focus(); });
    swap(stage, el('div', {class: 'su-panel'}, el('div', {class: 'su-title'}, el('h3', {}, el('label', {htmlFor: 'to-text'}, draft.path)), state, button('Close', close)),
      el('div', {class: 'su-group'}, el('p', {id: 'to-about', class: 'su-help'}, draft.closed ?? [isJson(draft.path) ? 'JSON. It is checked before it is saved.' : '', draft.mixed ? 'This file has two kinds of line ends. Saving makes them all the same.' : ''].join(' ').trim()), area, said,
        draft.closed ? null : el('div', {class: 'su-actions'}, keep, drop))));
    sync();
    if (focus) { area.focus({preventScroll: true}); area.setSelectionRange(0, 0); stage.scrollIntoView({block: 'nearest'}); }
  }
  async function store(said, sync) {
    const mine = draft, {path} = mine, data = encode(mine.text, mine.end), sent = mine.text;
    if (data.length > LIMIT) return said.say(`Not saved. The text has ${bytes(data.length)}, and this editor takes at most ${bytes(LIMIT)}.`, 'warn');
    if (isJson(path)) {
      try { JSON.parse(mine.text); }
      catch (error) {
        if (isTables(path)) return said.say(`Not saved. The meter could not read its sensor models then. ${error.message}`, 'warn');
        if (!await question(s.root, {title: 'Save it all the same?', go: 'Save', danger: true, lines: ['This is not valid JSON, so a program that reads it may fail.', error.message]})) return;
      }
    }
    const now = async () => { try { return await read(path); } catch (error) { if (error.status === 404) return undefined; throw error; } };
    // Nobody else may have changed it since it was opened. null: too large by now.
    said.say('Checking that nobody else changed the file…');
    let there;
    try { there = await now(); } catch (error) { return error.kind === 'cancelled' ? undefined : said.say(`Not saved. ${explain(error)}`, 'warn'); }
    // Or it is there already: this page was left before it could see that.
    const as = there && equal(there, data) || (mine.bytes === null ? there === undefined : Boolean(there && equal(there, mine.bytes)));
    if (!as && !await question(s.root, {title: mine.bytes === null ? 'A file with this name is there now' : there === undefined ? 'Someone deleted this file' : 'Someone else changed this file', go: there === undefined ? 'Save it again' : 'Replace it with mine', danger: true,
      lines: [there === undefined ? 'It is no longer on the card.' : 'It is not what this page opened. Saving replaces the other version, and it is lost.', 'Cancel keeps your text here.']})) return said.say('Not saved. Your text is still here.', 'warn');
    said.say('Saving…');
    let problem, stored;
    try { await exclusive(() => upload(path, data, {unsafe: true})); } catch (error) { problem = error; }
    if (!problem?.status) try { stored = await now(); } catch { stored = null; }
    if (stored && equal(stored, data)) {
      renew(path, data);
      Object.assign(mine, {path: path.toLowerCase(), bytes: data, was: sent, mixed: false});
      sync();
      said.say(`Saved. The meter returned exactly what was sent.${isTables(path) ? ' The meter uses it after the next save in Setup or a restart.' : ''}`, 'ok');
      if (dir === parent(mine.path)) await again(false, {changed: mine.path.slice(mine.path.lastIndexOf('/') + 1)});
      return;
    }
    if (problem?.status) return said.say(`Not saved. ${explain(problem)} Your text is still here.`, 'warn');
    said.say(stored === undefined || stored && mine.bytes && equal(stored, mine.bytes) ? 'Not saved. The connection broke, and the card has the old version. Your text is still here.'
      : 'It is not known whether the file was saved. Your text is still here. Save again when the meter answers.', 'warn');
  }

  const adding = [button('Upload…', () => chooser.click()), button('New text file…', () => name('text')), button('New folder…', () => name('folder'))], why = el('span', {class: 'su-help'});
  root.append(el('div', {class: 'su-panel'}, el('div', {class: 'su-title'}, el('h3', {}, 'Files'), el('span', {}, 'On the SD card of the meter'), button('Read again', () => enter(dir, {fresh: true})), ...adding, chooser), heading, form, el('div', {class: 'to-find'}, news, why), rows, more), stage);
  draw();
  edit();
  act('Reading the folder…', async () => { try { await open(dir); } catch (error) { if (dir === '/' || error.kind === 'cancelled') throw error; await open('/'); } });
  return root;
}
