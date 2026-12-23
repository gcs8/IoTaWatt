// Board's skin for the shared Setup pages. Everything else is in themes/_kit/setup*.js.
import {setup, forget} from '../../_kit/setup.js';

export {forget}; // the shell calls it when the meter refuses the login

let sheet;
const styled = () => sheet ||= new Promise(done => {
  const link = Object.assign(document.createElement('link'), {rel: 'stylesheet', href: 'setup.css', onload: done, onerror: done});
  document.head.append(link);
});

export function mount(el, ctx) {
  let stop, left = false;
  styled().then(() => { if (!left) stop = setup(el, ctx); });
  return () => { left = true; stop?.(); };
}
