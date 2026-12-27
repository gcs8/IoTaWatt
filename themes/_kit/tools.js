// Messages, Wi-Fi, backup and restart, for any theme:
//   const stop = tools(element, ctx)
// ctx is what setup() takes. The pages live at #/tools/messages and so on.
// A new page is one line in `pages`. Everything here needs an admin.
import {el, button, link} from './setup-ui.js';
import {logView} from './tools-log.js';
import {wifiView, forget as forgetWifi} from './tools-wifi.js';
import {backupView, forget as forgetBackup} from './tools-backup.js';
import {restartView, forget as forgetRestart} from './tools-restart.js';

const pages = {messages: ['Messages', logView], wifi: ['Wi-Fi', wifiView], backup: ['Backup', backupView], restart: ['Restart', restartView]};
export const forget = () => { forgetWifi(); forgetBackup(); forgetRestart(); };

export function tools(root, ctx) {
  const {info} = ctx.device, name = info.name ?? ctx.device.name;
  const tabs = el('ul', {class: 'su-tabs'}), stage = el('div', {class: 'su-stage'});
  const box = el('div', {class: 'su'}, el('div', {class: 'su-top'}, el('h2', {}, 'Tools'), tabs,
    el('p', {class: 'su-else'}, link('Files, themes and firmware in Recovery ↗', '/recovery'))), stage);
  let shown, visit;
  root.replaceChildren(box);

  function route() {
    if (!/^#\/tools(\/|$)/.test(location.hash)) return;
    const part = location.hash.split('/')[2], page = Object.hasOwn(pages, part ?? '') ? part : 'messages';
    if (page === shown) return;
    shown = page;
    tabs.replaceChildren(...Object.entries(pages).map(([id, [title]]) => el('li', {}, el('a', {href: '#/tools/' + id, 'aria-current': id === page ? 'page' : undefined}, title))));
    leave();
    visit = new AbortController();
    stage.replaceChildren(ctx.admin ? pages[page][1]({ctx, name, root: box, signal: visit.signal}) : viewer(pages[page][0]));
  }
  // Stop what the page was reading and answer an open question with no.
  const leave = () => { visit?.abort(); for (const dialog of box.querySelectorAll('dialog')) dialog.close(); };
  const viewer = title => el('div', {class: 'su-panel su-blank'}, el('h3', {}, title), el('p', {}, 'The messages, the Wi-Fi network, the configuration and a restart are only for admins.'),
    el('div', {class: 'su-actions'}, button('Log in as admin', ctx.login, {class: 'su-primary'})));

  addEventListener('hashchange', route);
  route();
  window.sf?.ready?.();
  return () => { leave(); removeEventListener('hashchange', route); };
}
