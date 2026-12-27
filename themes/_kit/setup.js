// Device, inputs, virtual outputs, integrators and uploads of one meter, for any theme:
//   const stop = setup(element, ctx)
// ctx is {device, reader, admin, navigate, changed}. The pages live at #/setup/device,
// #/setup/inputs/3, #/setup/outputs/0 and #/setup/uploaders/influxdb/2. Edits collect in one draft, which
// survives a visit to another page and reaches the meter in one save.
// changed() tells the theme to read names and wiring again.
import {get, poll} from './api.js';
import {readings, wiring} from './power.js';
import {fmt, watts, duration} from './format.js';
import {label, services} from './phases.js';
import {openConfig, startConfig, save, size, LIMIT} from './config.js';
import {equal} from './config-json.js';
import {burdensOf, owes, staleBurdens, storedBurdens, correctBurdens, catalogue, support, problems, changes, entities, consequence, vtOf} from './setup-model.js';
import {recall, remember as keep, forget, busy, running, launch, attach} from './setup-session.js';
import {wiring as phaseCheck, explain, names as labelsOf} from './setup-phases.js';
import {first, says, afterRename} from './setup-start.js';
import {plan, burdenChanges, burdenProblems, burdenWarnings, before, putBack} from './setup-burden.js';
import {calibrationWarnings, replaced} from './setup-calibrate.js';
import {effects, effectTable} from './setup-effect.js';
import {el, button, link, note, swap, phase} from './setup-ui.js';
import {deviceView, serviceNames} from './setup-device.js';
import {inputsView} from './setup-inputs.js';
import {outputsView, show} from './setup-outputs.js';
import {uploadsView} from './setup-uploads.js';
import {settle, tidy, uploadProblems, uploadChanges, uploadWarnings} from './setup-uploads-model.js';
import {watch} from './uploads.js';
import {accessView, accessViewer, openTab} from './setup-access.js';
import {integratorsView, integratorStates, integratorRows} from './setup-integrators.js';
import {integratorProblems, integratorChanges, integratorWarnings} from './setup-integrators-model.js';

const pages = {device: ['Device', deviceView], inputs: ['Inputs', inputsView], outputs: ['Outputs', outputsView], integrators: ['Integrators', integratorsView], uploaders: ['Uploads', uploadsView], passwords: ['Passwords', accessView]};
export {forget};

export function setup(root, ctx) {
  const kept = recall();
  // Draw the new page at once. hashchange comes a moment later, and until then
  // keys would still reach the editor of the previous entry.
  const s = {go: hash => { ctx.navigate(hash); route(); }, can: support(ctx.device.info), problems: [], changes: [], tables: catalogue(), burdens: [], fitted: [], same: equal, ...kept};
  s.find = name => [...stage.querySelectorAll('[data-k]')].find(x => x.dataset.k === name);
  s.live = channel => s.inputs?.find(i => i.ch === channel);
  s.output = name => s.outputs?.find(o => o.name === name)?.value;
  // How the uploads are doing, by the meter's clock and against what it has stored.
  const sends = watch(get);
  s.sends = () => sends.list(frame?.t ?? Date.now() / 1000, ctx.device.info.tier);
  s.wrong = (page, at) => s.problems.some(p => p.page === page && p.at === at);
  let view, closed = false, frame, cfg = kept?.cfg, base, trust = 0;

  const tabs = el('ul', {class: 'su-tabs'}), stage = el('div', {class: 'su-stage'}), notice = el('div', {role: 'status', class: 'su-notice'});
  const bar = el('div', {class: 'su-bar', role: 'region', 'aria-label': 'Changes', hidden: true});
  // The status line stays while the rest is replaced, so that it is read out.
  const spoken = el('p', {class: 'su-spoken', role: 'status'}), sheet = el('div', {class: 'su-sheet'});
  const dialog = el('dialog', {class: 'su-dialog', 'aria-labelledby': 'su-review'}, spoken, sheet);
  root.replaceChildren(el('div', {class: 'su'}, el('div', {class: 'su-top'}, el('h2', {}, 'Setup'), tabs,
    link('Open the built-in UI ↗', '/?ui=classic', {class: 'su-else'})), notice, stage, bar, dialog));

  const where = () => {
    const [, , page, item, sub] = location.hash.split('/');
    return [Object.hasOwn(pages, page ?? '') ? page : 'inputs', item, sub];
  };
  function drawTabs() {
    const [page] = where();
    tabs.replaceChildren(...Object.entries(pages).map(([id, [title]]) => el('li', {}, el('a', {href: '#/setup/' + id, 'aria-current': id === page ? 'page' : undefined},
      title, s.changes.some(c => c.page === id) && el('i', {class: 'su-dot', title: 'Not saved yet'}), id === 'passwords' && openTab(s)))));
  }
  // The editor belongs to the address, so Back and links work.
  let shown;
  function route() {
    if (closed || !/^#\/setup(\/|$)/.test(location.hash)) return;
    const [page, item, sub] = where();
    drawTabs();
    if (!s.doc) return ctx.admin ? undefined : viewer(page);
    const from = shown;
    shown = [page, item, sub].join('/');
    if (from === shown) return;
    s.calibrate = undefined; // a voltmeter reading belongs to this visit only
    view = pages[page][1](s, item, sub);
    swap(stage, view);
    stage.inert = busy() || Boolean(s.settling);
    // On a narrow screen the editor replaces the list, so start at its top.
    if (from && item !== undefined && getComputedStyle(root.firstChild).getPropertyValue('--su-narrow').trim() === '1') root.scrollIntoView();
  }

  let planned;
  s.touch = () => {
    if (planned !== s.doc.base) sends.plan(planned = s.doc.base);
    settle(s.doc);
    s.changes = [...changes(s.doc), ...burdenChanges(s), ...integratorChanges(s.doc), ...uploadChanges(s.doc)];
    s.problems = [...problems(s.doc, s.can, s.burdens), ...burdenProblems(s), ...integratorProblems(s.doc), ...uploadProblems(s.doc)];
    view?.sync();
    drawTabs();
    const n = s.changes.length, bad = s.problems.length;
    bar.hidden = !n && !s.settling;
    // Until the meter says what it stored, more edits would have no base.
    stage.inert = busy() || Boolean(s.settling);
    let bytes = 0;
    try { bytes = size(s.doc.print()); } catch { /* listed under problems */ }
    swap(bar, el('p', {}, el('b', {}, s.settling ? 'The last save is not confirmed' : `${n} change${n === 1 ? '' : 's'} not saved`),
      bad ? el('a', {class: 'su-fix', href: '#/setup/' + [s.problems[0].page, s.problems[0].at, s.problems[0].sub].filter(x => x !== undefined).join('/')}, s.problems[0].text)
        : bytes > LIMIT * 0.9 && el('span', {}, `Uses ${fmt(bytes / 1024, 'KiB', 1)} of 16 KiB`)),
    button('Discard', async () => { if (!confirm('Discard all changes that are not saved?')) return; const was = before(s); await reload(); putBack(s, was); }, {disabled: busy() || Boolean(s.settling)}),
    button(s.settling ? 'Check the last save' : 'Review and save', review, {class: 'su-primary', disabled: busy() || (bad > 0 && !s.settling)}));
  };

  // ---- Review, save and every way it can end ----

  function review() {
    if (s.settling) return outcome(s.settling);
    tidy(s.doc);
    s.touch();
    if (s.problems.length) return; // the bar at the bottom names them
    const all = s.changes, names = entities(s.doc), groups = Map.groupBy ? Map.groupBy(all, c => c.title) : all.reduce((m, c) => m.set(c.title, [...m.get(c.title) ?? [], c]), new Map());
    // Allowed, but worth a second look: a phase that the settings contradict.
    const {tree, base} = s.doc, svc = tree.device?.service;
    const odd = (tree.inputs ?? []).filter((x, i) => x?.type === 'CT' && !(equal(x, base.inputs?.[i]) && svc === base.device?.service) && phaseCheck(svc, x, vtOf(tree, x)).settings), sending = uploadWarnings(s.doc), summing = integratorWarnings(s.doc);
    const slips = [...burdenWarnings(s), ...calibrationWarnings(s)], shift = effects(s);
    const go = button('Save to the meter', send, {class: 'su-primary'});
    spoken.textContent = '';
    sheet.replaceChildren(el('h2', {id: 'su-review'}, 'Review changes'),
      el('div', {class: 'su-scroll', tabIndex: 0}, ...[...groups].map(([title, list]) => el('section', {}, el('h3', {}, title), el('dl', {}, ...list.flatMap(c => [el('dt', {}, c.what),
        el('dd', {}, c.from !== undefined && el('del', {}, c.from), c.from !== undefined && ' → ', c.to !== undefined && el('ins', {}, c.to))])))),
      odd.length ? el('section', {class: 'su-ha'}, el('h3', {}, 'Check these first'), el('ul', {}, ...odd.map(x => el('li', {}, el('b', {}, x.name), ': ', explain(svc, x, vtOf(tree, x), labelsOf(tree.device)))))) : null,
      slips.length ? el('section', {class: 'su-ha'}, el('h3', {}, 'Check these values'), el('ul', {}, ...slips.map(w => el('li', {}, el('b', {}, w.name), ': ', w.text)))) : null,
      shift.length ? el('section', {class: 'su-ha', 'data-level': 'info'}, el('h3', {}, 'What the readings become'), effectTable(shift, 12),
        el('p', {class: 'su-help'}, 'From the readings of this moment. Energy counts this way from the save on. What is already stored stays as it was.')) : null,
      summing.length ? el('section', {class: 'su-ha'}, el('h3', {}, 'Integrators: what this means'), el('ul', {}, ...summing.map(w => el('li', {}, el('b', {}, w.name), ': ', w.text)))) : null,
      sending.length ? el('section', {class: 'su-ha'}, el('h3', {}, 'Uploads: what this means'), el('ul', {}, ...sending.map(w => el('li', {}, el('b', {}, w.name), ': ', w.text, w.fix && ' ', w.fix && button(w.fix.label, () => { w.fix.run(); s.touch(); shown = undefined; route(); if (s.changes.length) review(); else dialog.close(); }))))) : null,
      names.length ? el('section', {class: 'su-ha', 'data-level': names.every(e => e.what === 'label') ? 'info' : 'warn'}, el('h3', {}, 'Home Assistant'),
        el('ul', {}, ...names.map(e => el('li', {}, consequence(e)))),
        names.some(e => e.what !== 'label') && el('p', {}, 'Dashboards, automations and the Energy page that use a sensor that stops need the new one.'),
        el('p', {class: 'su-help'}, 'These are the usual entity IDs. Yours differ if you changed a name before, here or in Home Assistant.')) : null),
      !plan(s) && staleBurdens(s.doc, s.flash) ? el('p', {class: 'su-help'}, 'The burden values in the file are not those of the meter. This save corrects them.') : '',
      s.doc.text && el('p', {class: 'su-help'}, 'The current configuration is copied to /backup on the SD card first.'),
      el('div', {class: 'su-actions'}, go, button('Keep editing', () => dialog.close())));
    if (!dialog.open) dialog.showModal();
    go.focus();
  }
  // An edit writes the whole list. Without one, correct what the file says about flash.
  const send = () => track('Saving. Keep this page open.', () => { const board = plan(s); if (!board) correctBurdens(s.doc, s.flash); return save(s.doc, board); });
  function working(title) {
    spoken.textContent = title;
    dialog.dataset.state = 'busy';
    const heading = el('h2', {id: 'su-review', tabIndex: -1}, title);
    sheet.replaceChildren(heading, el('progress', {'aria-labelledby': 'su-review'}), el('p', {class: 'su-help'}, 'Copy, upload, read back.'));
    if (!dialog.open) dialog.showModal();
    heading.focus();
  }
  function track(title, work) {
    working(title);
    keepDraft();
    launch(work, () => { sends.changed(); ctx.changed(); });
    s.touch();
  }
  // Neither a save nor a restart can be called off, and nothing else gets
  // through meanwhile. Browsers let a second Escape close a dialog anyway.
  const held = () => busy() || dialog.dataset.state === 'busy';
  dialog.addEventListener('cancel', e => { if (held()) e.preventDefault(); });
  dialog.addEventListener('close', () => { if (held() && !closed) dialog.showModal(); });

  function outcome(result) {
    const {state, reason, step, kind, backup} = result;
    const copy = backup ? `The previous configuration is on the card as ${backup}.` : '';
    s.settling = state === 'unknown' ? result : undefined;
    s.owed = owes(s, result);
    const say = (title, lines, ...actions) => {
      spoken.textContent = [title, ...lines.filter(Boolean)].join('. ').replaceAll('..', '.');
      sheet.replaceChildren(el('h2', {id: 'su-review'}, title), ...lines.filter(Boolean).map(line => el('p', {}, line)), el('div', {class: 'su-actions'}, ...actions));
      dialog.dataset.state = state;
      if (!closed && !dialog.open) dialog.showModal();
      dialog.querySelector('button')?.focus();
    };
    const close = () => dialog.close(), fresh = button('Load what the meter has now', () => { close(); reload(); }), keep = button('Keep my changes open', close);
    // The values in the meter's flash, if the configuration did not follow.
    const resistors = {left: 'The new burden values are stored, but not in use yet. The meter takes them at its next start or save, and the inputs would then read wrong. Save again or put them back.', new: 'Your new burden values are stored and may be in use. Check them.',
      loaded: 'The other save may have made the meter use your new burden values. The old ones are stored again, but the meter takes them only after a restart. Until then the inputs can read wrong. Restart it in Recovery.'}[result.burden];
    const recover = result.burden === 'loaded' && link('Open Recovery', '/recovery');
    if (state === 'saved') {
      const live = ctx.device.info.api >= 1; // takes a new name without a restart
      const factors = replaced(result.before, result.doc.base);
      if (s.damaged && s.checkedBurdens) notice.replaceChildren();
      Object.assign(s, {doc: result.doc, ...storedBurdens(s), calibrate: undefined, changes: [], problems: []});
      cfg = undefined;
      trust = Date.now() + 8000; // a reading can still be from before the save
      shown = undefined;
      route();
      s.touch();
      say('Saved and verified', ['The meter returned exactly what was sent.', copy, result.renamed && says(result.doc.base.device.name, result.renamed, live), ...factors.map(f => `The factor of ${f.name} was ${f.cal} and is ${f.now} now. If the readings are wrong, go back to ${f.cal} and save again.`)], button('Done', close, {class: 'su-primary'}),
        ...factors.map(f => button(`Go back to ${f.cal}${factors.length > 1 ? ` for ${f.name}` : ''}`, () => { close(); s.doc.tree.inputs[f.channel].cal = f.cal; shown = undefined; s.go('#/setup/inputs/' + f.channel); s.touch(); })), result.renamed && afterRename(sheet, result.doc.base.device.name, result.renamed, live, ctx.changed));
    } else if (state === 'conflict') {
      say('Someone else changed the configuration', [resistors ?? 'Nothing was written.', 'Your changes were made on an older version, and saving them would undo the other change.', 'Note what you need, load the current version and change it there.'], fresh, keep, recover);
    } else if (state === 'different' && step === 'burden') {
      const flash = result.stored;
      const values = s.burdens.flatMap((value, i) => flash?.[i] === value ? [] :
        [`Input ${i}: ${Number.isFinite(flash?.[i]) ? flash[i] + ' Ω' : 'unknown'} in flash, ${value} Ω on the card.`]);
      say('The meter has different burden values', ['The configuration was stored, but another page may have changed the burden values. Readings can be wrong.', ...values,
        'Load the settings again and check the burden of each input before saving.', copy], fresh);
    } else if (state === 'different') {
      say('The meter has a different configuration', ['It is neither the old one nor yours. Another page may have saved at the same time.', resistors, copy], fresh, keep, recover);
    } else if (state === 'unknown') {
      const locked = ['auth', 'forbidden'].includes(kind);
      say(locked ? 'Log in to check the last save' : 'The meter does not answer', [step === 'burden' ? 'The configuration was stored, but the burden values could not be checked.' : result.written ? 'The configuration was written but could not be checked.' : 'The configuration was sent, but it is not known whether it was stored. Do not save again until this is settled.',
        locked && 'The meter wants the admin login before it says more. Check again and enter it when the browser asks.', copy],
        result.again ? button('Check again', () => track('Asking the meter.', result.again), {class: 'su-primary'}) : fresh, button('Close', close));
    } else {
      const first = {check: 'It was not sent.', backup: 'The copy on the SD card failed, so nothing was changed. Check the card in Recovery.', read: 'The meter could not be read, so nothing was sent.', burden: 'The burden values could not be stored, so nothing was changed.', save: 'The meter kept its old configuration.'}[step];
      say('Not saved', [resistors ?? first, reason && `Reason: ${reason}`, kind === 'auth' && 'Log in as admin and save again.', 'Your changes are still here.'], button('Try again', send, {class: 'su-primary'}), keep);
    }
    keepDraft();
    s.touch();
  }

  // ---- Loading ----

  function keepDraft() {
    keep({doc: s.doc, tables: s.tables, burdens: s.burdens, fitted: s.fitted, known: s.known, flash: s.flash, damaged: s.damaged, checkedBurdens: s.checkedBurdens, owed: s.owed, locked: s.locked, access: s.access, cfg, settling: s.settling, expert: s.expert});
  }
  // Missing is an answer. Busy or cut off is none: do not guess.
  const optional = path => get(path).catch(error => { if (error.status !== 404 && error.kind !== 'invalid') throw error; });
  // The list in flash. null: there is none. undefined: damaged, also when asked again.
  async function flashBurdens() {
    for (let tries = 0; tries < 3; tries++) {
      if (tries) await new Promise(done => setTimeout(done, 1000));
      const list = await get('/esp_spiffs/config/device/burden.txt').catch(error => {
        if (error.status === 404) return null;
        if (error.kind !== 'invalid') throw error;
      });
      if (list === null || Array.isArray(list)) return list;
    }
  }
  // What else the meter knows: sensor models, burden resistors, passwords.
  async function board(doc) {
    s.tables = catalogue(await optional('/tables.txt'));
    s.flash = await flashBurdens();
    Object.assign(s, burdensOf(s.flash, doc.tree.device?.burden), {damaged: s.flash === undefined, checkedBurdens: false, owed: false, calibrate: undefined});
    s.fitted = [...s.burdens]; // what the meter has. burdens is the draft
    if (s.damaged) notice.replaceChildren(note('The burden values in the meter are damaged. Check them under Inputs, Burden resistors.', 'warn'));
    s.access = (await get('/status?passwords').catch(() => undefined))?.passwords;
    s.locked = s.access?.admin !== false;
  }
  async function begin() {
    stage.replaceChildren(el('p', {class: 'su-help'}, 'Asking the meter…'));
    try {
      const doc = await startConfig(first(frame?.meta?.name ?? ctx.device.name));
      await board(doc);
      if (closed) return;
      s.doc = doc;
      keepDraft();
      s.go('#/setup/inputs/0');
      s.touch();
    } catch (error) {
      if (!closed) problem('The setup did not start', [`${error.message}.`], button('Try again', reload), link('Open the built-in UI', '/?ui=classic'));
    }
  }
  const problem = (title, lines, ...actions) => stage.replaceChildren(el('div', {class: 'su-panel su-blank'}, el('h3', {}, title), ...lines.map(l => el('p', {}, l)), el('div', {class: 'su-actions'}, ...actions)));
  async function reload() {
    if (busy()) return; // the running save still needs its document
    forget();
    s.doc = view = shown = undefined;
    Object.assign(s, {changes: [], problems: [], settling: undefined});
    cfg = undefined;
    trust = Date.now() + 8000;
    bar.hidden = true;
    notice.replaceChildren();
    drawTabs();
    stage.replaceChildren(el('p', {class: 'su-help'}, 'Reading the configuration…'));
    let doc;
    try {
      doc = await openConfig();
      if (doc) await board(doc);
    } catch (error) {
      if (closed) return;
      const again = button('Try again', reload), recovery = link('Open Recovery', '/recovery');
      if (error.kind === 'damaged') problem('This configuration can’t be edited here', [`${error.message}.`, 'Nothing was changed. Repair it in Recovery.'], recovery, again);
      else if (error.kind === 'auth' || error.kind === 'forbidden') problem('Admin login needed', ['The meter did not accept the login.'], loginButton());
      else if (error.kind === 'conflict') problem('The meter still has to load its settings', ['The stored configuration is newer than the active one. Restart the meter, then come back.'], recovery, again);
      else problem('The configuration did not load', [error.kind === 'busy' ? 'The meter is busy.' : `${error.message}.`], again);
      window.sf?.ready?.();
      return;
    }
    if (closed) return;
    if (!doc) problem('No configuration yet', ['The meter has nothing to measure with. Start with one voltage input and choose its model. Nothing is written until you save.'],
      button('Set up this meter', begin, {class: 'su-primary'}), button('Try again', reload));
    else {
      s.doc = doc;
      keepDraft();
      route();
      s.touch();
    }
    window.sf?.ready?.();
  }

  // ---- Without admin rights: what the live data says, and no save ----

  const loginButton = () => button('Log in as admin', async () => {
    if (ctx.device.info.caps.includes('themes')) return location.assign('/recovery/login?to=' + encodeURIComponent(location.pathname + location.hash));
    // Older firmware: the browser asks on the first admin request.
    try { await get('/status?passwords'); location.reload(); } catch { notice.replaceChildren(note('Login cancelled or not accepted.', 'warn')); }
  }, {class: 'su-primary'});
  let viewed;
  function viewer(page) {
    const {meta = {}} = frame ?? {}, svc = meta.svc;
    const sign = JSON.stringify([page, meta, s.outputs?.map(o => o.value), s.inputs?.map(i => i.value), page === 'uploaders' && s.sends(), page === 'integrators' && integratorStates(s)]);
    if (viewed === sign) return;
    viewed = sign;
    const rows = page === 'device' ? [['Name', meta.name ?? ctx.device.name ?? '—'], ['Service', serviceNames[svc] ?? 'Not set'], ['Phase labels', (meta.ph_labels?.length ? meta.ph_labels : services[svc] ?? []).join(', ') || '—']]
      .map(([a, b]) => el('li', {}, el('b', {}, a), el('span'), el('output', {}, b)))
      : page === 'uploaders' ? (s.sends() ?? []).map(u => el('li', {}, el('b', {}, u.name), el('span', {}, u.lag === null ? '' : `last sent: ${duration(u.lag)} ago`), el('output', {'data-level': u.level}, u.state)))
      : page === 'integrators' ? integratorRows(integratorStates(s))
      : page === 'inputs' ? (s.inputs ?? []).map(i => el('li', {}, el('span', {class: 'su-ch'}, String(i.ch)), el('b', {}, i.name), i.phaseName ? phase(i.phase, i.phaseName) : el('span'), el('output', {}, i.vt ? fmt(i.value, 'V', 1) : watts(i.value))))
        : (s.outputs ?? []).map(o => el('li', {}, el('b', {}, o.name), el('span'), el('output', {}, show(o.value, o.unit))));
    if (page === 'passwords') return swap(stage, accessViewer(loginButton()));
    swap(stage, el('div', {class: 'su-panel su-viewer'}, el('div', {class: 'su-title'}, el('h3', {}, pages[page][0]), el('span', {}, 'View only')),
      el('p', {class: 'su-help'}, page === 'uploaders' ? 'Servers, keys and what is sent are part of the configuration, which only an admin can read or change.' : 'Sensor models, calibration and calculations are part of the configuration, which only an admin can read or change.'), el('div', {class: 'su-actions'}, loginButton()),
      el('ul', {class: 'su-list'}, ...rows, rows.length ? null : el('li', {class: 'su-none'}, page === 'uploaders' && !s.sends() ? 'Not read yet.' : 'Nothing set up yet.'))));
  }

  // ---- Live readings beside the editors ----

  const stop = poll(ctx.reader, () => ctx.device.live ? 2000 : 5000, data => {
    if (closed) return;
    frame = data;
    if (s.doc && base?.of !== s.doc.base) base = {of: s.doc.base, wiring: wiring(s.doc.base)};
    ({inputs: s.inputs, outputs: s.outputs} = readings(data, base?.wiring));
    if (where()[0] === 'uploaders') sends.read(data.t ?? Date.now() / 1000).then(news => { if (news && !closed) { if (s.doc) view?.sync(); else if (!ctx.admin) route(); } });
    if (!s.doc) { if (!ctx.admin) route(); return; }
    // The meter names each configuration. Say early that ours is out of date.
    if (cfg !== undefined && data.cfg !== cfg && !data.legacy && !busy() && !notice.firstChild) {
      notice.replaceChildren(note('The configuration on the meter changed after this page read it.', 'warn'), button('Load it again', () => { if (!s.changes.length || confirm('Discard your changes and load it?')) reload(); }));
    }
    if (Date.now() > trust) cfg ??= data.cfg;
    view?.sync();
  }, () => { s.inputs = s.outputs = undefined; view?.sync(); });

  const leave = event => { if (s.changes.length || s.settling) event.preventDefault(); };
  addEventListener('hashchange', route);
  addEventListener('beforeunload', leave);
  if (!ctx.admin) route();
  else if (kept) { route(); s.touch(); window.sf?.ready?.(); }
  else if (running) running.then(() => { if (!closed) reload(); });
  else reload();
  // A save from an earlier visit may still run, or have ended in between.
  if (ctx.admin && kept && busy()) working('Saving. Keep this page open.');
  const detach = ctx.admin ? attach(outcome) : () => {};

  return () => {
    closed = true;
    if (s.doc && recall()) keepDraft();
    detach();
    stop();
    dialog.close?.();
    removeEventListener('hashchange', route);
    removeEventListener('beforeunload', leave);
  };
}
