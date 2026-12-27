// Setup / Passwords: the logins, who may read, and the metrics token. These are
// not part of the configuration, so nothing here goes into the draft. What is
// typed stays in its field and leaves it only in the request.
import {get, exclusive} from './api.js';
import {modes, wrong, unsendable, pairs, same, after, readers, readersOf, ending, metrics} from './setup-access-model.js';
import {el, button, link, field, group, note, toggle} from './setup-ui.js';
import {blocked} from './tools-install.js';

const reason = 'Anyone who reaches the meter can change its settings, delete its logs and set a password of their own. Another web site that you have open can do the same through your browser. An admin password stops both.';
const lost = 'Nobody can read a lost password back. Then only the SD card in a computer and a USB cable get you in again.';

async function ask(path, init) {
  const stop = new AbortController(), timer = setTimeout(() => stop.abort(), 20000);
  try {
    const answer = await fetch(path, {mode: 'same-origin', credentials: 'same-origin', cache: 'no-store', redirect: 'error', signal: stop.signal, ...init, headers: {'X-IotaWatt-Request': '1', 'Content-Type': 'text/plain'}});
    return {status: answer.status, text: (await answer.text()).trim()};
  } catch { return {status: 0}; } finally { clearTimeout(timer); }
}
// Another tab or program can have changed the logins since this page read them.
// What was meant for the old state could remove a login or set one again. With
// "device" a browser that is no longer logged in gets no prompt here.
async function deliver(list, from) {
  if (blocked()) return {end: 'update'};
  const body = btoa(JSON.stringify(Object.fromEntries(list))), seen = await ask('/status?device&passwords');
  if (seen.status !== 200) return {end: 'unread'};
  let now;
  try { now = JSON.parse(seen.text).passwords; } catch { return {end: 'unread'}; }
  if (!same(from, now)) return {end: 'changed'};
  const reply = await ask('/auth', {method: 'POST', body});
  return {...reply, end: ending(reply)};
}
// Send it while no other request can run. After a new admin password every
// other request would make the browser ask for a login, so the queue stays
// closed until the page is loaded again. held: it is closed already.
function change(list, from, fresh, held) {
  const run = async () => {
    const reply = await deliver(list, from), closed = fresh !== undefined && ['done', 'card', 'unknown'].includes(reply.end);
    return {...reply, closed: closed || held, inside: closed && fresh && reply.end !== 'unknown' ? await enter(fresh) : false};
  };
  if (held) return run();
  return new Promise(done => exclusive(async () => {
    const reply = await run();
    done(reply);
    if (reply.closed) await new Promise(() => {});
  }));
}
// Hand the browser the new login, so that it does not have to ask. The meter
// wants it at a path in the root, or the browser sends it for one folder only.
const enter = fresh => new Promise(done => {
  const request = new XMLHttpRequest();
  // The browser lists requests with the login in their address. Empty that list.
  // Then look without it: where reading is open, this request itself went
  // through as a viewer, because the browser shows a login only when asked.
  const end = async () => {
    performance.clearResourceTimings();
    if (request.status !== 200) return done(false);
    const {text} = await ask('/api/v1/info');
    try { done(JSON.parse(text).level === 'admin'); } catch { done(false); }
  };
  // It decodes %20 in a password before use, so encode it.
  request.open('GET', '/login?to=/api/v1/info', true, 'admin', encodeURIComponent(fresh));
  request.setRequestHeader('X-IotaWatt-Request', '1');
  request.timeout = 10000;
  request.onloadend = end;
  request.send();
});

export function accessView(s) {
  const root = el('div', {class: 'su-access'}), gate = note('Save or discard your other changes first. A new login loads this page again, and they would be lost.', 'warn');
  const said = el('p', {class: 'su-note', role: 'status', hidden: true, tabIndex: -1}), dialog = el('dialog', {class: 'su-dialog', 'aria-labelledby': 'su-told'}), host = el('div', {class: 'su su-host'}, dialog);
  const body = el('div', {class: 'su-access-body'}, el('p', {class: 'su-help'}, 'Reading the password settings…'));
  let state, busy = false, parts = [], sticky = false;
  const say = (text = '', level = 'info') => { said.textContent = text; said.dataset.level = level; said.hidden = !text; };
  const held = () => Boolean(s.changes.length || s.settling);
  const sync = () => {
    gate.hidden = !held();
    for (const b of root.querySelectorAll('form button, [data-act]')) b.disabled = busy || held();
  };
  root.sync = sync;

  // ---- Fields ----

  // error() is quiet until something was typed or the form was sent.
  function secret(label, options = {}) {
    const box = el('input', {type: 'password', autocomplete: `${options.known ? 'current' : 'new'}-password`, spellcheck: false, autocapitalize: 'off', maxLength: 128, 'data-pw': '',
      oninput: () => { node.late = ''; for (const part of parts) part.sync(); }});
    const check = () => options.check ? options.check(box.value) : wrong(box.value, options);
    const node = field(label, box, {help: options.help, error: () => node.late || (box.value || node.asked ? check() : '')});
    node.box = box;
    node.valid = () => { node.asked = true; node.sync(); return !check(); };
    node.refuse = text => { node.late = text; node.sync(); box.focus(); };
    parts.push(node);
    return node;
  }
  const short = (box, text) => box && box.value && box.value.length < 8 ? `${text} Short passwords are easy to guess.` : text;
  const form = (title, send, ...children) => {
    return group(title, el('form', {class: 'su-form', noValidate: true, onsubmit: e => { e.preventDefault(); if (!busy && !held()) send(); }}, ...children));
  };
  const go = (text, props) => el('button', {type: 'submit', class: 'su-primary', 'data-k': text, ...props}, text);
  const act = (text, onclick, props) => button(text, onclick, {'data-act': '', ...props});
  const promise = () => {
    const node = toggle('I have written the admin password down', false, () => { node.sync(); }, lost), box = node.querySelector('input');
    const missing = el('p', {class: 'su-error', role: 'alert', hidden: true}, 'Write it down first, then tick this.');
    const both = el('div', {}, node, missing);
    node.sync = () => { missing.hidden = box.checked || !both.asked; };
    both.valid = () => { both.asked = true; node.sync(); return box.checked; };
    return both;
  };
  // The first field that is not right gets the keyboard.
  const right = (...fields) => {
    const bad = fields.filter(f => !f.valid());
    if (bad.length) (bad[0].box ?? bad[0].querySelector('input')).focus();
    return !bad.length;
  };

  function choice(now, onpick) {
    let picked = now ?? 'login';
    const cards = el('div', {class: 'su-cards', role: 'radiogroup', 'aria-label': 'Who may read'}, ...Object.entries(modes).map(([id, [title, about]]) =>
      el('label', {}, el('input', {type: 'radio', name: 'su-read', value: id, checked: id === picked, 'data-k': 'read' + id, onchange: () => { picked = id; onpick(); }}),
        el('span', {}, el('b', {}, title, id === now && ' · now'), el('small', {}, about)))));
    return Object.assign(cards, {picked: () => picked});
  }

  // ---- Sending, and every way it can end ----

  // The dialog hangs in the page itself, not in this view: the reader can leave
  // with Back at any time, and the outcome and its button must stay.
  function tell(title, lines, ...actions) {
    const heading = el('h2', {id: 'su-told', tabIndex: -1}, title);
    dialog.replaceChildren(el('div', {class: 'su-sheet'}, heading, ...lines.filter(Boolean).map(l => typeof l === 'string' ? el('p', {}, l) : l), el('div', {class: 'su-actions'}, ...actions)));
    if (!host.isConnected) document.body.append(host);
    if (!dialog.open) dialog.showModal();
    (dialog.querySelector('[data-first]') ?? dialog.querySelector('button') ?? heading).focus();
  }
  dialog.addEventListener('cancel', e => { if (sticky) e.preventDefault(); });
  // A token must not stay in the page, however the dialog is closed.
  const shut = () => { dialog.replaceChildren(); dialog.close(); host.remove(); };
  dialog.addEventListener('close', () => { if (!dialog.open) { dialog.replaceChildren(); host.remove(); } });
  const closing = text => button(text, shut, {class: 'su-primary'});
  // On the page if it is still there, else in a dialog over the one that is.
  const report = (text, level) => {
    if (dialog.open) return;
    if (root.isConnected) { say(text, level); said.focus(); } else tell('Passwords', [text], closing('Close'));
  };
  const hold = event => event.preventDefault(); // a reload would lose the outcome
  // Through the login page: it makes the browser use the login everywhere. It
  // refuses an address with "?", so a graph opens without its settings.
  const again = () => location.assign('/recovery/login?to=' + encodeURIComponent(location.pathname + location.hash.split('?')[0]));

  // wish is what pairs() takes. fresh is the new admin password, or "" when it
  // is removed. Without it this page goes on with the login it has.
  function send(wish, more) {
    if (state.admin && !right(current)) return;
    return attempt({wish, ...more, from: state, now: state.admin ? current.box.value : undefined});
  }
  async function attempt(job, held = false) {
    const {wish, fresh, title, lines = [], from, now} = job;
    busy = sticky = true;
    say();
    sync();
    tell('Saving', ['Keep this page open.', el('progress', {'aria-labelledby': 'su-told'})]);
    addEventListener('beforeunload', hold);
    const {end, text, inside, closed} = await change(pairs(from, now, wish), from, fresh, held);
    removeEventListener('beforeunload', hold);
    busy = false;
    sticky = closed;
    const go = () => !fresh ? button('Continue', () => location.reload(), {class: 'su-primary'}) : button(inside || held ? 'Continue' : 'Log in', again, {class: 'su-primary'});
    const nothing = {
      current: 'Nothing was changed. That is not the current admin password.',
      changed: 'Nothing was changed. The settings changed since this page read them, in another tab or program. Look at them again first.',
      update: 'Nothing was sent. A firmware update is not finished. Look at Tools, Firmware.',
      unread: 'Nothing was sent, because the meter did not say what is set now. Try again.',
      refused: `Nothing was changed. ${text ? `The meter said: ${text.slice(0, 200)}` : ''}`,
    }[end];
    if (nothing && held) return tell('Still only on the SD card', [nothing, 'The new settings are in force. Leave the card in.'], go());
    if (nothing) {
      shut();
      sync();
      if (end === 'changed') await load();
      report(nothing, 'warn');
      if (end === 'current' && root.isConnected) current?.refuse('That is not the current admin password.');
      return;
    }
    for (const box of root.querySelectorAll('[data-pw]')) box.value = ''; // also gone from the page
    // In force, but the meter's own memory did not take it. It has to be sent
    // once more, and by now the new logins count. A token is made again instead.
    if (end === 'card' && !wish.metrics) {
      const retry = {...job, from: after(from, wish), now: wish.remove ? undefined : wish.admin ?? now};
      return tell(title, [...lines, 'It is in force, but stored only on the SD card and not in the meter’s own memory. Leave the card in and save it again.'],
        button('Save it again', () => attempt(retry, closed), {class: 'su-primary'}), closed ? go() : button('Leave it like this', async () => { shut(); await load(); }));
    }
    if (fresh !== undefined) {
      if (end === 'unknown') {
        return tell('The meter did not answer', [!fresh ? 'It is not known whether the passwords are gone. Load the page again to see.'
          : `It is not known whether the new password is stored. Log in as admin with the new one. ${from.admin ? 'If that fails, use the old one.' : 'If the browser doesn’t ask for it, no password is set yet.'}`],
        button(fresh ? 'Log in' : 'Load the page again', fresh ? again : () => location.reload(), {class: 'su-primary'}));
      }
      return tell(title, [...lines, fresh && (inside || held ? 'This browser is logged in with the new password.' : 'Next the browser asks for the login. Enter “admin” and the new password. If you cancel that by mistake, open the address of the meter again.')], go());
    }
    shut();
    const made = ['generate', 'rotate'].includes(wish.metrics), arrived = made && end === 'done' && /^[\da-f]{32}$/.test(text);
    if (arrived) reveal(text);
    await load();
    // The meter says what is in force now. Believe that, not the answer. It says
    // whether there is a user login, but not which password it has, and nothing
    // about the token.
    const kept = state && same(after(from, wish), state);
    if (made && !arrived) report(`No new token arrived. ${end === 'unknown' ? 'The meter did not answer. ' : ''}The old one may have stopped working. Make another one.`, 'warn');
    else if (end === 'unknown' && wish.metrics) report('The meter did not answer. Clear the token again, to be sure.', 'warn');
    else if (end === 'unknown' && (!state || wish.reader && from.user)) report(`The meter did not answer. ${wish.reader ? 'It is not known whether it has the new user password. Set it again to be sure.' : 'It is not known whether the change is stored. Look again in a moment.'}`, 'warn');
    else if (state && !kept) report(end === 'unknown' ? 'The meter did not answer, and nothing has changed.' : 'The meter took the change but reports other settings. Look again in a moment.', 'warn');
    else if (end === 'card') report('It is in force, but stored only on the SD card. Leave the card in and do it once more.', 'warn');
    else if (dialog.open) say(`${title}.`); // the token has the word
    else report(`${title}.`);
  }

  function reveal(text) {
    const box = el('input', {type: 'text', readOnly: true, value: text, 'aria-label': 'Metrics token', 'data-first': '', onfocus: () => box.select()}), done = el('span', {role: 'status'});
    tell('The new metrics token', ['Copy it now. It is shown only this once, and the meter keeps nothing it could be read from. The old token has stopped working.',
      el('div', {class: 'su-copied'}, box, button('Copy', () => { box.select(); done.textContent = document.execCommand('copy') ? 'Copied' : 'Press Ctrl+C or ⌘C'; }), done),
      'In Prometheus it goes under “authorization”, as the credentials of the job.'], closing('I have it'));
  }

  // ---- The page ----

  let current;
  const shown = () => toggle('Show what I type', false, on => { for (const box of root.querySelectorAll('[data-pw]')) box.type = on ? 'text' : 'password'; });

  function first() {
    const admin = secret('New admin password', {help: () => short(admin.box, 'For changing anything. The login is “admin”.')});
    const twice = secret('Repeat it', {check: text => text === admin.box.value ? undefined : 'The two are not the same.'});
    const user = secret('User password', {help: () => short(user.box, 'Optional, for Home Assistant and other readers. The login is “user”. It can’t change anything.'),
      check: text => wrong(text, {optional: true, other: admin.box.value})});
    const read = choice(undefined, () => effect.sync()), effect = el('p', {class: 'su-says', role: 'status'}), safe = promise();
    effect.sync = () => { effect.textContent = readers(undefined, read.picked(), user.box.value); };
    parts.push(effect);
    return [el('div', {class: 'su-panel'}, el('div', {class: 'su-group'}, note(`No admin password is set. ${reason}`, 'warn')),
      form('Set the passwords', () => {
        if (right(admin, twice, user, safe)) send({admin: admin.box.value, reader: user.box.value, mode: read.picked()}, {fresh: admin.box.value, title: 'The passwords are set',
          lines: [read.picked() !== 'login' ? readers(undefined, read.picked(), user.box.value) : user.box.value ? 'Now give the login “user” to Home Assistant and others that read the meter. Until then they get no data.' : 'Home Assistant and others get no data now, because there is no user login.']});
      }, admin, twice, user, shown(), el('h4', {}, 'Who may read'), read, effect, safe, el('div', {class: 'su-actions'}, go('Set the passwords'))))];
  }

  function settings() {
    current = secret('Current admin password', {known: true, check: text => text ? unsendable(text) : 'Enter the current admin password first.', help: 'Needed for every change on this page.'});
    const read = choice(state.readMode, () => effect.sync()), effect = el('p', {class: 'su-says', role: 'status'});
    effect.sync = () => { effect.textContent = readers(state.readMode, read.picked(), state.user); effect.dataset.level = read.picked() === state.readMode ? 'ok' : 'warn'; };
    const user = secret(`${['User', 'New user'][Number(state.user)]} password`, {help: state.user ? () => short(user.box, readersOf(state.readMode)) : undefined, check: text => wrong(text, {other: current.box.value})});
    const admin = secret('New admin password', {help: () => short(admin.box, 'Programs that log in as admin need the new one too.')});
    const twice = secret('Repeat it', {check: text => text === admin.box.value ? undefined : 'The two are not the same.'});
    const kept = state.user && secret('User password', {check: text => wrong(text, {optional: true, other: admin.box.value}),
      help: () => kept?.box.value ? 'Readers keep working if this is the password they have.' : `The meter can’t keep the old user password when the admin password changes. Enter it again. If this stays empty, the user login is removed.`});
    const safe = promise();
    parts.push(effect);
    const on = metrics(s.doc?.tree);
    return [el('div', {class: 'su-panel su-now'}, el('div', {class: 'su-group'}, current, shown())),
      el('div', {class: 'su-columns'},
        el('div', {class: 'su-panel'},
          form('Who may read', () => {
            if (read.picked() === state.readMode) return say('That is what is set now.');
            if (!right(current)) return;
            if (read.picked() === 'login' && !confirm(`${readers(state.readMode, 'login', state.user)}\n\nAsk for a login from now on?`)) return;
            send({mode: read.picked()}, {title: `Now reading works like this: ${modes[read.picked()][0].toLowerCase()}`});
          }, el('p', {class: 'su-help'}, 'Changing anything always needs the admin login.'), read, effect, el('div', {class: 'su-actions'}, go('Save who may read'))),
          group('Metrics token', el('p', {class: 'su-help'}, 'Prometheus can collect the readings with a token instead of a login. The token opens the metrics and nothing else.'),
            note(on === 'off' ? 'Metrics are turned off, so a token has no use yet.' : on === 'open' ? 'Metrics are open for everyone, so no token is needed.' : 'The meter does not say whether a token exists. A new one replaces the old one.'),
            el('div', {class: 'su-actions'}, act('Make a new token', () => { if (right(current) && confirm('Make a new metrics token? If there is one already, it stops working at once.')) send({metrics: 'rotate'}, {title: 'The new token is in force'}); }),
              act('Clear the token', () => { if (right(current) && confirm('Clear the metrics token? Prometheus stops getting data if it uses one.')) send({metrics: 'clear'}, {title: 'There is no metrics token now'}); })))),
        el('div', {class: 'su-panel'},
          form('User login', () => { if (right(current, user)) send({reader: user.box.value}, {title: state.user ? 'The user password is changed' : 'The user login is set'}); },
            el('p', {class: 'su-help'}, state.user ? 'There is a user login. It can read, but not change anything.' : 'There is no user login. Home Assistant and others can use one, so that they don’t need the admin password. It can read, but not change anything.'), user,
            el('div', {class: 'su-actions'}, go(`${state.user ? 'Change' : 'Set'} the user password`),
              state.user && act('Remove the user login', () => { if (right(current) && confirm(`Remove the user login? ${readersOf(state.readMode, true)}`)) send({reader: ''}, {title: 'The user login is removed'}); }))),
          form('Admin login', () => {
            if (!right(...[current, admin, twice, kept, safe].filter(Boolean))) return;
            if (kept && !kept.box.value && !confirm(`Remove the user login? ${readersOf(state.readMode, true)}`)) return;
            send({admin: admin.box.value, reader: kept ? kept.box.value : ''}, {fresh: admin.box.value, title: 'The admin password is changed', lines: [kept && (kept.box.value ? 'If the user password is a new one, give it to Home Assistant and the others that use it.' : 'The user login is removed.')]});
          }, admin, twice, kept, safe, el('div', {class: 'su-actions'}, go('Change the admin password'))),
          group('Without passwords', el('p', {class: 'su-help'}, `Needed only to rename the meter, because the name is part of every login. ${reason.replace(' An admin password stops both.', '')}`),
            el('div', {class: 'su-actions'}, act('Remove all passwords', () => {
              if (right(current) && confirm('Remove all passwords? Then anyone who reaches the meter can read and change everything. The metrics token goes too.')) send({remove: true}, {fresh: '', title: 'The passwords are removed', lines: ['Anyone who reaches the meter can now change it.']});
            }, {class: 'su-danger'})))))];
  }

  async function load() {
    parts = [];
    current = undefined;
    const problem = (line, ...more) => body.replaceChildren(el('div', {class: 'su-panel su-blank'}, el('h3', {}, 'Passwords'), el('p', {}, line), el('div', {class: 'su-actions'}, ...more)));
    let info;
    try {
      info = await get('/api/v1/info').catch(error => { if (error.status !== 404) throw error; });
      state = (await get('/status?passwords')).passwords;
      if (state) s.access = state; // Uploads says what Prometheus needs
    } catch { state = undefined; }
    if (info && !info.caps?.includes('themes') || state && !info || state?.admin && !state.readMode) {
      return problem('This firmware needs the built-in UI for its passwords.', link('Open the built-in UI', '/?ui=classic'));
    }
    if (!state) return problem('The password settings could not be read.', button('Try again', load));
    body.replaceChildren(...(state.admin ? settings() : first()));
    for (const part of parts) part.sync();
    sync();
  }
  gate.hidden = true;
  root.append(gate, said, body);
  load();
  return root;
}

// What the page list needs: a mark while nothing is protected, and the page of
// a reader without the admin login.
export const openTab = s => s.locked === false && el('i', {class: 'su-open', role: 'img', 'aria-label': 'No admin password', title: 'No admin password'}, '▲');
export const accessViewer = login => el('div', {class: 'su-panel su-viewer'}, el('div', {class: 'su-title'}, el('h3', {}, 'Passwords'), el('span', {}, 'View only')),
  el('p', {class: 'su-help'}, 'Only an admin can see or change the logins and who may read.'), el('div', {class: 'su-actions'}, login));
