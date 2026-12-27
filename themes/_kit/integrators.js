// How the integrators are doing, in plain words. No page code. The meter's own
// words are in health() of Firmware/IotaWatt/integrator.h.
const words = {
  ok: ['Up to date', 'ok', ''],
  recovering: ['Catching up', 'info', 'It is reading the meter’s log. Until it is done, outputs that use it can have no value.'],
  backoff: ['Waiting', 'warn', 'The meter could not read or write its log. It tries again by itself, at least every 5 minutes. Until then, outputs that use it can have no value.'],
  quarantined: ['Set aside', 'warn', 'Its old log was set aside as a copy on the card, and a new one is being built. The totals start again.'],
};
// Six quick tries are normal after a hiccup. Then the meter calls it persistent.
const STUCK = 7;

// reply is what /status?integrations gave, better with &datalogs. names are the
// stored ones, if the reader may know them. loading: the configuration has just
// changed. Returns null if the meter doesn't report them, else a list of
// {name, state, level, note, stuck, since, behind}. Times are seconds.
export function judge(reply, names, {loading} = {}) {
  const rows = reply?.integrations, logs = reply?.datalogs ?? [];
  if (!Array.isArray(rows)) return null;
  const newest = logs.find(l => l.id === 'Current')?.lastkey;
  const list = rows.map(row => {
    const [state, level, note] = words[row.state] ?? [String(row.state), 'warn', ''];
    const log = logs.slice(2).find(l => l.id === row.name), stuck = row.state === 'backoff' && row.failures >= STUCK;
    return {name: row.name, state: stuck ? 'Stuck' : state, level: stuck ? 'bad' : level, stuck,
      note: stuck ? `The meter failed ${row.failures} times in a row to read or write its log. It keeps trying every 5 minutes. Until then, outputs that use it can have no value.` : note,
      since: log?.firstkey || null, behind: log?.lastkey && newest ? Math.max(0, newest - log.lastkey) : null};
  });
  for (const name of names ?? []) {
    if (rows.some(row => row.name === name)) continue;
    list.push({name, ...(loading ? {state: 'Loading', level: 'info', note: ''} : {state: 'Not running', level: 'bad', note: 'The meter has not loaded it. The message log can name the reason.'}), stuck: false, since: null, behind: null});
  }
  return list;
}
export const names = tree => (Array.isArray(tree?.integrators) ? tree.integrators : []).map(i => i?.name).filter(name => typeof name === 'string' && name);
export const troubles = list => (list ?? []).filter(i => i.level === 'warn' || i.level === 'bad');

// One reader for a page, at most every 30 seconds, and faster after a change.
export function watch(get) {
  let reply, due = 0, hold = 0, turn = 0;
  return {
    // What the meter said before says nothing any more, also if it is still on its way.
    changed() { hold = Date.now() + 15000; due = 0; reply = undefined; turn++; },
    async read() {
      if (Date.now() < due) return false;
      due = Date.now() + (Date.now() < hold ? 5000 : 30000);
      const mine = turn;
      try {
        const news = await get('/status?integrations&datalogs');
        if (mine !== turn) return false;
        reply = news;
        return true;
      } catch (error) {
        if (mine === turn) due = Date.now() + Math.max(60000, 1000 * (error.retryAfter || 0));
        return false;
      }
    },
    // undefined: not read yet. null: this firmware doesn't tell.
    list: names => reply && judge(reply, names, {loading: Date.now() < hold}),
  };
}
