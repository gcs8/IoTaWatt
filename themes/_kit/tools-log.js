import {explain, download, fileName} from './tools-io.js';
import {el, button, text} from './setup-ui.js';
import {status, single} from './tools-ui.js';
import {journal, whole, dayName, LOG, BEFORE} from './tools-messages.js';

// Newest first. The meter is asked only when the page opens or a button is used.
export function logView(s) {
  const {signal} = s, log = journal(), list = el('ol', {class: 'to-log'}), news = status(), count = el('p', {role: 'status', class: 'su-help'});
  let loaded = false;
  const root = el('div', {class: 'su-panel'}), run = single(root);

  // The text with every place that matches the search marked.
  function marked(value, want) {
    if (!want) return [value];
    const out = [], low = value.toLowerCase();
    let from = 0;
    if (low.length !== value.length) return [value]; // a letter that changes its length: don't mark the wrong place
    for (let at; (at = low.indexOf(want, from)) >= 0; from = at + want.length) out.push(value.slice(from, at), el('mark', {}, value.slice(at, at + want.length)));
    return [...out, value.slice(from)];
  }
  function draw() {
    const want = search.value.trim().toLowerCase(), {rows} = log;
    const hits = want ? rows.filter(r => r.raw.toLowerCase().includes(want)) : rows;
    let day;
    const items = [];
    for (const r of [...hits].reverse()) {
      // Before the time zone is known a line is in UTC, maybe a day ahead. It
      // starts a day only if a search left out the lines around it.
      if (r.date && r.date !== day && (!r.utc || !day || want && r.date < day)) items.push(el('li', {class: 'to-day'}, el('h4', {}, dayName(day = r.date))));
      const time = r.time ? `${r.date === day ? '' : r.date.slice(5) + ' '}${r.time}${r.utc ? ' UTC' : ''}` : '';
      items.push(r.restart ? el('li', {class: 'to-restart'}, el('span', {}, 'Restart')) : el('li', {}, el('time', {title: time ? r.raw.split(' ').slice(0, 2).join(' ') : 'The clock was not set yet'}, time || 'no time'), el('span', {}, ...marked(r.text, want))));
    }
    list.replaceChildren(...items);
    const oldest = rows.find(r => r.date)?.date, back = oldest ? `, back to ${dayName(oldest)}` : '';
    count.textContent = !loaded ? '' : !rows.length ? 'The log is empty.' : want ? `${hits.length} of ${rows.length} loaded messages contain “${search.value.trim()}”.${log.first ? '' : ' Older ones are not searched until you load them.'}`
      : `${rows.length} messages loaded${back}.`;
    more.hidden = !loaded || log.first;
    past.hidden = log.file !== BEFORE;
    end.hidden = !log.first;
  }
  const act = (words, action) => run(async () => {
    news.say(words);
    try { await action(); news.say(); }
    catch (error) { if (error.kind !== 'cancelled') news.say(explain(error), 'warn'); }
  });
  const latest = () => act('Reading the latest messages…', async () => { await log.latest(signal); loaded = true; draw(); });
  const older = () => act('Reading older messages…', async () => {
    await log.older(signal);
    draw();
    if (log.first) search.focus({preventScroll: true}); // the button has gone
  });
  const save = (file, what) => act('Downloading…', async () => download(fileName(what, s.name, 'txt'), await whole(file, {signal, progress: part => news.say(`Downloading… ${Math.round(100 * part)} %`)})));

  const search = text('', draw, {type: 'search', 'data-k': 'search', 'aria-label': 'Search the loaded messages', placeholder: 'Search the loaded messages'});
  const more = button('Load older messages', older), past = button('Download the older file', () => save(BEFORE, 'messages-before')), end = el('p', {class: 'su-help'}, 'This is the oldest message on the card.');
  root.append(el('div', {class: 'su-title'}, el('h3', {}, 'Messages'), el('span', {}, 'Newest first, in the meter’s time'), button('Load the latest', latest), button('Download', () => save(LOG, 'messages')), past),
    el('div', {class: 'to-find'}, search, count, news), list, el('div', {class: 'su-end su-actions'}, more, end));
  draw();
  latest();
  return root;
}
