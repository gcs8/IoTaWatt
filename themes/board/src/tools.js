// Board's skin for the shared Tools pages. Everything else is in themes/_kit/tools*.js.
import {tools, forget} from '../../_kit/tools.js';
import {styled} from './sheet.js';
import css from './tools.css';

export {forget};
let own;
export function mount(el, ctx) {
  let stop, left = false;
  // Come back to this page. Older firmware can't, so there Board's own button asks.
  const login = () => ctx.device.info.caps.includes('themes')
    ? location.assign('/recovery/login?to=' + encodeURIComponent(location.pathname + location.hash)) : document.querySelector('#login').click();
  if (!own) document.head.append(own = Object.assign(document.createElement('style'), {textContent: css}));
  styled().then(() => { if (!left) stop = tools(el, {...ctx, login}); });
  return () => { left = true; stop?.(); };
}
