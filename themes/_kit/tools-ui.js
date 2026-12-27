// What the Tools pages share on screen. Markup only, like setup-ui.js.
import {el, button} from './setup-ui.js';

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
export const facts = rows => el('dl', {class: 'to-facts'}, ...rows.filter(row => row[1] !== undefined && row[1] !== '').flatMap(([name, value]) => [el('dt', {}, name), el('dd', {}, value)]));
