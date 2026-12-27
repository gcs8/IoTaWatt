import {el, link} from './dom.js';

// Stands in for a page this theme does not have yet.
export const builtin = (title, can) => ({mount(root) {
  root.replaceChildren(el('h1', null, title), el('section', {className: 'panel note'},
    el('p', null, `${can} in the built-in UI. Instrument does not have this page yet.`),
    el('p', null, link('Open the built-in UI', '/?ui=classic'), ' · ', link('Back to the dashboard', '#/'))));
}});
