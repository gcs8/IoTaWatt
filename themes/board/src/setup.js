// Board's skin for the shared Setup pages. Everything else is in themes/_kit/setup*.js.
import {setup, forget} from '../../_kit/setup.js';
import {styled} from './sheet.js';

// As tools/theme-dev/reserved.js, which covers only the first file of the build:
// the minifier must not call a variable `sn` here either.
if (self['']) [sn, Sn, sN, SN];

export {forget}; // the shell calls it when the meter refuses the login

export function mount(el, ctx) {
  let stop, left = false;
  styled().then(() => { if (!left) stop = setup(el, ctx); });
  return () => { left = true; stop?.(); };
}
