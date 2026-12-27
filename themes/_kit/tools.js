// Messages, Wi-Fi, backup, files, firmware and restart, for any theme:
//   const stop = tools(element, ctx)
// ctx is what setup() takes. The pages live at #/tools/messages and so on.
// A new page is one line in `pages`. Everything here needs an admin.
import {el, button, link} from './setup-ui.js';
import {logView} from './tools-log.js';
import {wifiView, forget as forgetWifi} from './tools-wifi.js';
import {backupView, forget as forgetBackup} from './tools-backup.js';
import {restartView, forget as forgetRestart} from './tools-restart.js';
import {filesView, forget as forgetFiles} from './tools-files.js';
import {firmwareView, forget as forgetFirmware} from './tools-firmware.js';
import {installing, elsewhere, pending, watch} from './tools-install.js';

const pages = {messages: ['Messages', logView], wifi: ['Wi-Fi', wifiView], backup: ['Backup', backupView], files: ['Files', filesView], update: ['Firmware', firmwareView], restart: ['Restart', restartView]};
export const forget = () => { forgetWifi(); forgetBackup(); forgetFiles(); forgetFirmware(); forgetRestart(); };

export function tools(root, ctx) {
  const {info} = ctx.device, name = info.name ?? ctx.device.name;
  const tabs = el('ul', {class: 'su-tabs'}), stage = el('div', {class: 'su-stage'});
  const box = el('div', {class: 'su'}, el('div', {class: 'su-top'}, el('h2', {}, 'Tools'), tabs,
    el('p', {class: 'su-else'}, link('Themes in Recovery ↗', '/recovery#themes'))), stage);
  let shown, visit;
  root.replaceChildren(box);

  function route() {
    if (!/^#\/tools(\/|$)/.test(location.hash)) return;
    const part = location.hash.split('/')[2], page = Object.hasOwn(pages, part ?? '') ? part : 'messages';
    // The meter can do nothing else during an install, and must not restart.
    // Not knowing how one ended is no better. Only its messages may help then.
    const wait = page !== 'update' && (installing() || elsewhere() || pending() && page !== 'messages'), next = page + (wait ? ' waits' : '');
    if (next === shown) return;
    shown = next;
    tabs.replaceChildren(...Object.entries(pages).map(([id, [title]]) => el('li', {}, el('a', {href: '#/tools/' + id, 'aria-current': id === page ? 'page' : undefined}, title))));
    leave();
    visit = new AbortController();
    stage.replaceChildren(wait ? waiting() : ctx.admin ? pages[page][1]({ctx, name, root: box, signal: visit.signal}) : viewer(pages[page][0]));
  }
  // Stop what the page was reading and answer an open question with no.
  const leave = () => { visit?.abort(); for (const dialog of box.querySelectorAll('dialog')) dialog.close(); };
  const viewer = title => el('div', {class: 'su-panel su-blank'}, el('h3', {}, title), el('p', {}, 'The messages, the Wi-Fi network, the configuration, the files, the firmware and a restart are only for admins.'),
    el('div', {class: 'su-actions'}, button('Log in as admin', ctx.login, {class: 'su-primary'})));

  const waiting = () => el('div', {class: 'su-panel su-blank'}, el('h3', {}, pending() ? 'The last update is not settled' : 'The meter is being updated'), el('p', {}, pending() ? 'It is not known how it ended. Find that out first. Leave the power on.' : installing() ? 'Leave this page open and the power on. The other tools are back when it is done.' : 'Another tab installs firmware, or waits to learn how that ended. Leave the power on. The other tools are back when that is settled.'), el('div', {class: 'su-actions'}, link('See how far it is', '#/tools/update')));

  const stop = watch(route);
  addEventListener('hashchange', route);
  route();
  window.sf?.ready?.();
  return () => { leave(); stop(); removeEventListener('hashchange', route); };
}
