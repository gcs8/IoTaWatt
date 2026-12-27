// What the Tools pages share on screen. Markup only, like setup-ui.js.
import {el, button, link} from './setup-ui.js';

// A question before something that can't be taken back. Resolves to true only
// for the button that says so. Cancel has the focus, and Escape is Cancel.
export function question(host, {title, lines, go, danger}) {
  return new Promise(done => {
    let yes = false;
    const no = button('Cancel', () => dialog.close());
    const dialog = el('dialog', {class: 'su-dialog', 'aria-labelledby': 'to-ask', 'aria-describedby': 'to-why'},
      el('div', {class: 'su-sheet'}, el('h2', {id: 'to-ask'}, title), el('div', {id: 'to-why', class: 'to-lines'}, ...lines.filter(Boolean).map(line => typeof line === 'string' ? el('p', {}, line) : line)),
        el('div', {class: 'su-actions'}, button(go, () => { yes = true; dialog.close(); }, {class: danger ? 'su-danger' : 'su-primary'}), no)));
    dialog.addEventListener('close', () => { dialog.remove(); done(yes); });
    host.append(dialog);
    dialog.showModal();
    no.focus();
  });
}

// One line that says what happens now. It stays in the page, so that a screen
// reader announces each change.
export function status() {
  const node = el('p', {role: 'status', class: 'to-status'});
  node.say = (text = '', level = 'info') => { node.dataset.level = level; node.textContent = text; };
  return node;
}

// Run one action at a time. Its buttons stay in place but do nothing meanwhile.
export function single(node) {
  let busy = false;
  return async action => {
    if (busy) return;
    busy = true;
    node.setAttribute('aria-busy', 'true');
    try { return await action(); }
    finally { busy = false; node.removeAttribute('aria-busy'); }
  };
}
// What stands in for a page that could change or restart the meter meanwhile.
export const waiting = (pending, here) => el('div', {class: 'su-panel su-blank'}, el('h3', {}, pending ? 'The last update is not settled' : 'The meter is being updated'), el('p', {}, pending ? 'It is not known how it ended. Find that out first. Leave the power on.' : here ? 'Leave this page open and the power on. This page is back when it is done.' : 'Another tab installs firmware, or waits to learn how that ended. Leave the power on. This page is back when that is settled.'), el('div', {class: 'su-actions'}, link('See how far it is', '#/tools/update')));
export const facts = rows => el('dl', {class: 'to-facts'}, ...rows.filter(row => row[1] !== undefined && row[1] !== '').flatMap(([name, value]) => [el('dt', {}, name), el('dd', {}, value)]));
