import {ask, explain, sleep, failure} from './tools-io.js';
import {el, button, group} from './setup-ui.js';
import {question, status, single} from './tools-ui.js';
import {recall} from './setup-session.js';

let sent; // Keep the start, not the poll, while the reader visits another page.
export const forget = () => { sent = undefined; };

export function restartView(s) {
  const {signal} = s, news = status(), root = el('div', {class: 'su-panel su-blank'}), run = single(root);

  // The meter is back once it has run for less time than has passed since then.
  async function back() {
    for (let tries = 0, same = 0; tries < 36; tries++) {
      await sleep(5000, signal);
      let up;
      try { up = JSON.parse((await ask('/status?stats', {signal, timeout: 5000})).text).stats.runseconds; }
      catch (error) {
        if (['cancelled', 'auth', 'forbidden'].includes(error.kind)) throw error;
        continue;
      }
      if (typeof up !== 'number') continue; // short of memory it leaves this out
      if (1000 * up <= performance.now() - sent) return;
      if (++same > 2) throw failure('http', 'The meter answers but has not restarted. The messages may say why');
    }
    throw failure('http', 'The meter has not answered for three minutes. Check its power and the network');
  }
  const go = () => run(async () => {
    try {
      if (sent === undefined) {
        if (recall()?.settling?.step === 'rollback') return news.say('Setup has to put the old burden values back first. The meter would start with the new ones. Open Setup.', 'warn');
        if (!await question(s.root, {title: 'Restart the meter?', go: 'Restart', lines: ['It does not measure or answer for up to 30 seconds. The logs keep a small gap. Settings and logs stay as they are.']})) return;
        sent = performance.now();
        news.say('Restarting…');
        // Without an answer it may restart all the same, so look before saying no.
        try { await ask('/command?restart', {signal}); }
        catch (error) { if (error.kind !== 'offline') throw error; }
      }
      news.say('Restarting. This page says when the meter is back.');
      await back();
      news.say(`The meter is back after ${Math.round((performance.now() - sent) / 1000)} seconds.`, 'ok');
      s.ctx.changed();
    } catch (error) {
      if (error.kind === 'cancelled') return;
      news.say(explain(error), 'warn');
    }
    sent = undefined;
  });
  root.append(el('h3', {}, 'Restart'), el('p', {}, 'Restart the meter after a change of its name, or if something hangs. This can’t repair a missing SD card: then switch the power off, check the card and switch it on again.'),
    el('div', {class: 'su-actions'}, button('Restart…', go)), news);
  if (sent !== undefined) go();
  return root;
}
