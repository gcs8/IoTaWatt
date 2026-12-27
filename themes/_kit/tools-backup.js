import {ask, explain, download, fileName} from './tools-io.js';
import {exclusive} from './api.js';
import {loadConfig} from '../../recovery/steadfast-api.v1.js';
import {save} from './config.js';
import {recall, forget as drop, busy, running, launch} from './setup-session.js';
import {el, button, note, group} from './setup-ui.js';
import {question, status, single} from './tools-ui.js';
import {candidate, effects, readable} from './tools-restore.js';

let settling; // a restore that nobody has confirmed yet, see config.js
export const forget = () => { settling = undefined; };

export function backupView(s) {
  const {signal} = s, got = status(), news = status(), root = el('div', {class: 'su-columns'}), run = single(root), after = el('div', {class: 'su-actions'});
  const current = () => exclusive(loadConfig);

  const fetchCopy = () => run(async () => {
    got.say('Reading the configuration…');
    try {
      const {text, json} = await current();
      if (json === null) return got.say('The meter has no configuration yet, so there is nothing to save.', 'warn');
      const name = fileName('config', json?.device?.name ?? s.name, 'json');
      download(name, text, 'application/json');
      got.say(json ? `Saved as ${name}.` : `Saved as ${name}, but it is damaged: it is not valid JSON.`, json ? 'ok' : 'warn');
    } catch (error) { got.say(`Not saved. ${explain(error)}`, 'warn'); }
  });

  const file = el('input', {type: 'file', accept: '.json,.txt', 'data-k': 'file', 'aria-label': 'Backup file', onchange: () => { news.say(); after.replaceChildren(); }});
  const restore = () => run(async () => {
    const chosen = file.files[0];
    after.replaceChildren();
    if (settling) return finish(settling);
    if (!chosen) { news.say('Choose a backup file first.', 'warn'); return file.focus(); }
    if (busy()) return news.say('Setup is saving. Wait until it has finished.', 'warn');
    if (recall()?.settling) return news.say('The last save in Setup is not settled. Open Setup and check it first.', 'warn');
    let next, stored, now, about;
    try {
      if (chosen.size > 65536) throw Object.assign(new Error('This isn’t an IoTaWatt configuration file'), {kind: 'input'});
      next = candidate(await chosen.text());
      news.say('Comparing it with the configuration on the meter…');
      stored = await current();
      const locked = JSON.parse((await ask('/status?passwords', {signal})).text).passwords?.admin !== false;
      now = stored.json === undefined ? readable(stored.text) : stored.json;
      about = effects(next.tree, now, locked);
    } catch (error) { return error.kind === 'cancelled' ? undefined : news.say(`Not restored. ${explain(error)}`, 'warn'); }
    if (signal.aborted) return;
    if (stored.text === next.text) return news.say('The meter already has exactly this configuration.', 'ok');
    if (about.blocked) return news.say(`Not restored. This backup is from “${about.name}”. The meter can’t change its name while it has passwords. Remove the passwords, restore, then set them again.`, 'warn');
    news.say();
    const kept = recall()?.doc;
    let dirty;
    try { dirty = kept && kept.print() !== kept.text; }
    catch { return news.say('Correct or discard the invalid changes in Setup before restoring.', 'warn'); }
    if (!await question(s.root, {title: `Restore the configuration of “${about.name}”?`, go: 'Restore', danger: true, lines: [
      `The file holds ${about.holds}`, 'It replaces the whole configuration of this meter.', ...about.lines,
      now === undefined && 'The configuration on the meter is damaged now.',
      dirty && 'Setup has changes that are not saved. They are lost.',
      stored.text && 'The current configuration is copied to /backup on the SD card first.']})) return;
    drop();
    news.say('Restoring. Keep this page open.');
    // Only what save() needs. It checks that nobody changed the file since.
    await finish(await launch(() => save({text: stored.text, sha: stored.sha, print: () => next.text}), s.ctx.changed));
  });

  function finish({state, step, kind, reason, backup, written, again}) {
    const copy = backup ? ` The previous configuration is on the card as ${backup}.` : '', locked = ['auth', 'forbidden'].includes(kind);
    settling = state === 'unknown' ? {state, step, kind, reason, backup, written, again} : undefined;
    after.replaceChildren();
    if (state === 'saved') { file.value = ''; return news.say(`Restored and checked. The meter returned exactly what was sent.${copy} Restart it if its name has changed.`, 'ok'); }
    if (state === 'conflict') return news.say('Not restored. Someone else changed the configuration in the meantime. Try again to see what it would replace now.', 'warn');
    if (state === 'different') return news.say(`${written ? 'The configuration was written, but the read-back differs.' : 'The meter has a configuration that is neither the old one nor the backup.'} Another page may have saved at the same time.${copy}`, 'warn');
    if (state === 'unknown') {
      after.replaceChildren(button('Check again', () => run(async () => { news.say('Asking the meter…'); await finish(await launch(again, s.ctx.changed)); })));
      if (written) return news.say(`The configuration was written but could not be checked. ${locked ? 'Log in and check again.' : 'Check again before restoring another file.'}${copy}`, 'warn');
      return news.say(`${locked ? 'Log in to see whether it worked.' : 'The meter does not answer.'} The backup was sent, but it is not known whether it was stored. Check before you restore again.${copy}`, 'warn');
    }
    const why = {backup: 'The copy on the SD card failed. Check the card.', read: 'The meter could not be read.'}[step] ?? 'The meter kept its old configuration.';
    news.say(`Not restored. ${why}${locked ? ' Log in as admin and try again.' : reason ? ` Reason: ${reason.replace(/\.$/, '')}.` : ''}`, 'warn');
  }

  root.append(el('div', {class: 'su-panel'}, group('Backup', el('p', {}, 'One file with everything from Setup: device, inputs, outputs, integrators and uploads. The logs and the passwords of the meter are not in it.'),
    note('The file holds the passwords and tokens of your upload services in plain text. Keep it private.', 'warn'), el('div', {class: 'su-actions'}, button('Download the configuration', fetchCopy, {class: 'su-primary'})), got)),
  el('div', {class: 'su-panel'}, group('Restore', el('p', {}, 'Go back to a backup, or give its settings to a replacement meter. You see what is in the file before anything changes.'),
    file, el('div', {class: 'su-actions'}, button('Restore…', restore)), news, after)));
  if (running && !recall()) {
    news.say('Restoring. Keep this page open.');
    run(async () => finish(await running));
  } else if (settling) finish(settling);
  return root;
}
