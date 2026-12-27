import {get} from '../../_kit/api.js';
import {fmt, duration} from '../../_kit/format.js';
import {$, el, sync, text, time} from './dom.js';
import {createFeed} from './feed.js';
import {conditions, vitals} from '../../_kit/health.js';
import {builtin} from './builtin.js';
import * as dashboard from './dashboard.js';
import * as status from './status.js';

// One entry per page. A view exports mount(root, ctx) and returns a cleanup
// function. Give a large view as () => import('./x.js') to load it on first use.
const views = {
  '': dashboard,
  status,
  graphs: builtin('Graphs', 'Plot any channel or output over any period'),
  setup: builtin('Setup', 'Change inputs, outputs, uploads and passwords'),
  tools: builtin('Tools', 'Manage files, messages, Wi-Fi and restarts')
};

function remember(select, name, apply) {
  try { select.value = localStorage.getItem(name) || select.value; } catch { /* Storage is optional. */ }
  if (select.selectedIndex < 0) select.selectedIndex = 0;
  select.onchange = () => {
    apply();
    try { localStorage.setItem(name, select.value); } catch { /* Keep it for this page. */ }
  };
  apply();
}
const system = matchMedia('(prefers-color-scheme: light)');
function palette() {
  const choice = $('#appearance').value;
  document.documentElement.dataset.theme = choice === 'system' ? (system.matches ? 'light' : 'dark') : choice;
}
system.addEventListener('change', palette);
remember($('#appearance'), 'sf.instrument.appearance', palette);

const cadence = $('#cadence'), enter = $('#login');
let mounted, ready = false;
// A page with its own requests gets the meter to itself, apart from a slow
// check that it still answers.
const feed = createFeed(() => mounted?.lazy ? 30000 : 1000 * cadence.value);

function unmount() {
  const old = mounted;
  mounted = undefined;
  old?.cleanup?.();
  if (old?.lazy) feed.stop?.wake?.();
}
async function route() {
  const name = /^#\/([^/?]*)/.exec(location.hash)?.[1] || '';
  for (const anchor of document.querySelectorAll('nav a')) {
    if (anchor.hash === '#/' + name) anchor.setAttribute('aria-current', 'page');
    else anchor.removeAttribute('aria-current');
  }
  // A view follows changes below its own #/name itself.
  if (!feed.frame || mounted?.name === name) return;
  unmount();
  const {device} = feed, root = $('#view');
  const entry = Object.prototype.hasOwnProperty.call(views, name) ? views[name] : builtin('Page not found', 'Everything else is');
  const view = mounted = {name, lazy: typeof entry === 'function'};
  root.replaceChildren();
  scrollTo(0, 0);
  try {
    const {mount} = view.lazy ? await entry() : entry;
    if (mounted !== view) return;
    view.cleanup = mount(root, {device, admin: device.admin, feed,
      reader: () => Promise.resolve(feed.frame), navigate: hash => { location.hash = hash; }});
  } catch (error) {
    if (!view.lazy) throw error;
    // Also reached when an update replaced the file this page refers to.
    if (mounted === view) root.replaceChildren(el('p', null, 'This page did not load. '), el('button', {onclick: () => location.reload()}, 'Reload'));
  }
}
addEventListener('hashchange', route);

enter.onclick = async () => {
  if (feed.device?.info.caps.includes('themes')) {
    location.assign('/recovery/login?to=' + encodeURIComponent(location.pathname));
    return;
  }
  enter.disabled = true;
  try {
    // The only stand-alone login challenge, and only on request.
    if ((await get('/status?passwords')).passwords) return location.reload();
  } catch { /* Cancelled, or refused. */ }
  text($('#access'), 'Not logged in.');
  enter.disabled = false;
};

// The annunciator: a quiet clock while readings arrive, named flags otherwise.
let spoken = '';
function annunciate() {
  const {error, last, frame} = feed;
  const stale = feed.stale();
  let state = 'live', label = `${stale ? 'Last' : 'Live'} ${time(last)}`;
  if (error) {
    const denied = ['auth', 'forbidden'].includes(error.kind);
    const left = Math.ceil((error.until - Date.now()) / 1000);
    label = denied ? 'Locked' : {busy: 'Meter busy', incompatible: 'Unsupported API'}[error.kind] || 'No answer';
    if (!error.stopped) label += left > 0 ? `, retry in ${left} s` : ', trying again';
    state = error.stopped ? 'lost' : 'wait';
  } else if (!frame) [state, label] = ['wait', 'Connecting'];
  if (stale) state = 'lost';
  $('#feed').dataset.state = state;
  text($('#feed span'), label);
  document.body.classList.toggle('stale', stale);

  const flags = conditions(feed);
  sync($('#flags'), flags.map(({id, ...rest}) => [id, rest]), () => el('a', {href: '#/status'}), (node, [, {level, label: name, detail}]) => {
    node.className = level;
    node.title = detail;
    text(node, name);
  });
  // Speak only when a problem appears or goes, not when its numbers change.
  const names = flags.map(flag => flag.label).join(', ');
  if (names !== spoken) text($('#spoken'), names || 'No warnings');
  spoken = names;
  const {heap, rssi, up} = vitals(feed);
  text($('#vitals'), [heap !== null && `${fmt(heap / 1024, 'KiB', 1)} free`, rssi !== null && fmt(rssi, 'dBm'),
    up !== null && `Up ${duration(up)}`].filter(Boolean).join('   '));
}

feed.watch(reset => {
  const {device, frame, error} = feed;
  if (device && cadence.disabled) {
    if (device.live) cadence.prepend(new Option('2 s', '2', true, true));
    cadence.disabled = false;
    remember(cadence, 'sf.instrument.refresh', () => feed.stop?.wake?.());
  }
  const ended = error && !frame && error.stopped, old = error?.kind === 'incompatible';
  enter.hidden = old || !ended && (!device || device.admin);
  if (device || ended) text($('#access'), old ? '' : ended ? 'Login required.' : device.admin ? 'Admin. This theme only reads.' : 'Viewer, read-only.');
  if (ended) {
    unmount();
    $('#view').replaceChildren(el('section', {className: 'panel note'}, el('h1', null, old ? 'This firmware needs a newer theme' : 'The meter asks for a login'),
      el('p', null, old ? 'Update Instrument, or use the built-in UI.' : 'Answer the browser\'s login prompt, then reload this page.')));
  } else if (frame) {
    if (reset) {
      const name = frame.meta.name || device.name || 'Steadfast';
      text($('#unit'), name);
      document.title = name + ' · Instrument';
      const version = frame.meta.fw || feed.stats?.version || device.info.fw;
      text($('#version'), `Instrument 0.1${version ? `, firmware ${version}` : ''}`);
    }
    route();
  }
  annunciate();
  if (!ready) {
    ready = true;
    window.sf?.ready?.();
  }
});
setInterval(annunciate, 1000);
document.addEventListener('visibilitychange', annunciate);
// The page list stays below the bar when its flags need a second line.
new ResizeObserver(([entry]) => document.documentElement.style.setProperty('--bar', entry.target.offsetHeight + 'px')).observe($('header'));
route();
feed.start();
