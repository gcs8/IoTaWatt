// Two rare moments: the first configuration of a blank card, and what follows
// a new device name.
import {browserZone, useZone} from './setup-zones.js';
import {addInput} from './setup-model.js';
import {restart} from './restart.js';
import {blocked} from './tools-install.js';
import {el, button, link} from './setup-ui.js';

// As the built-in UI makes it: one voltage input and 14 free ones. The burden
// is left out, because nobody has said what is on the board. The meter then
// goes on with the values in its flash, or 24 Ω.
export function first(name = 'IotaWatt') {
  const tree = {format: 2, timezone: 0, device: {name, version: 3, channels: 15}, inputs: Array(15).fill(null), outputs: []};
  const zone = browserZone();
  if (zone) useZone(tree, zone[0]);
  Object.assign(addInput(tree, 0, 'VT', 0), {cal: 10, phase: 2});
  return tree;
}

// Current firmware takes a new name at once. Older firmware announces it only
// after a restart, and a restart is also how the built-in UI does it.
const address = name => `${location.protocol}//${name}.local${location.pathname}${location.hash}`;
// Whether this page was opened under the old name. Nothing can be asked there
// once the meter goes by the new one. live: the firmware changes it at once.
const moved = old => location.hostname.split('.')[0].toLowerCase() === String(old).toLowerCase();
export const says = (name, old, live) => moved(old) ? live ? `The meter is now ${name}. This page was opened as ${location.hostname}, which stops working. Open ${name}.local in a minute. Recovery can restart the meter there.`
  : `The new name is ${name}. This firmware uses it after a restart. Until then the meter stays at ${location.hostname}, afterwards it is at ${name}.local.`
  : `The meter is now ${name}. Its address ${name}.local can take a minute to work. Restart the meter if it does not.`;
export function afterRename(sheet, name, old, live, changed) {
  const gone = moved(old), dialog = sheet.closest('dialog');
  if (gone && live) return link(`Open ${name}.local`, address(name));
  const show = (title, lines, ...more) => {
    const heading = el('h2', {id: 'su-review', tabIndex: -1}, title);
    sheet.replaceChildren(heading, ...lines.map(line => el('p', {}, line)), ...more);
    heading.focus();
    return heading;
  };
  const go = async () => {
    dialog.dataset.state = 'busy'; // stays open, see setup.js
    const waiting = show('Restarting', ['The meter does not measure for about half a minute. Nothing is lost that it has stored.'], el('progress', {'aria-labelledby': 'su-review'}));
    const {state, reason} = blocked() ? {state: 'refused', reason: 'a firmware update is not finished'} : await restart(!gone);
    if (!waiting.isConnected) return; // another page took over
    dialog.dataset.state = state;
    if (state !== 'sent') changed();
    const actions = el('div', {class: 'su-actions'}, button('Done', () => dialog.close(), {class: 'su-primary'}), !['back', 'sent'].includes(state) && button('Restart again', go));
    if (state === 'back') show('The meter is back', [el('span', {}, 'From now on you can open it as ', link(`${name}.local`, address(name)), '.')], actions);
    else if (state === 'sent') show('Restarting', [el('span', {}, 'Open ', link(`${name}.local`, address(name)), ' in about a minute.'), `If it does not open, load this page again. If ${location.hostname} still answers, the meter did not restart.`], actions);
    else if (state === 'refused') show('Not restarted', [`The meter did not accept the restart: ${reason}.`], actions);
    else if (state === 'same') show('Not restarted', ['The meter answers but has not restarted. Its message log may say why.'], actions);
    else show('No answer', [`The meter has not answered here for three minutes. Try ${name}.local, then check its power and network.`], actions);
  };
  return button('Restart the meter', go);
}
