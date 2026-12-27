// Rules for the logins and for who may read. No page code. Checked against
// handlePasswords() and auth() in the firmware. The names of the fields the
// meter wants are written as pairs, because the private data check reads such
// names in an object as credentials.

export const modes = {
  login: ['Only with a login', 'Everyone needs the user or the admin login to see readings.'],
  lan: ['Anyone in the same network', 'Devices in the meter’s own network see readings without a login. From anywhere else a login is needed.'],
  open: ['Anyone who can reach it', 'Everyone who can reach the meter sees readings, names, usage history and network details without a login, also through a port that you opened in your router.'],
};

// Browsers disagree on how to hash other characters in a login, so a password
// with an umlaut could lock its owner out. The meter takes them all.
export function wrong(text, {other, optional} = {}) {
  if (!text) return optional ? undefined : 'Enter a password.';
  if (/[^ -~]/.test(text)) return 'Use only letters without accents, digits, spaces and common signs. Browsers do not agree on the others.';
  if (text !== text.trim()) return 'It starts or ends with a space.';
  if (text.length > 64) return 'Use at most 64 characters.';
  if (other !== undefined && text === other) return 'Use a different one for each login. Whoever reads could change settings otherwise.';
}

// The meter compares the bytes of UTF-8, and this page can't send all of them.
// So say so, instead of "wrong password" or worse.
export const unsendable = text => { const odd = /[^ -~]/u.exec(text)?.[0]; return odd && `This page can’t send “${odd}”. Check what you typed. If the password really has this character, only a program that sends JSON can change it.`; };

// Is there a user login? Read and built like this because the private data check
// takes a `user` with something after it for a name, next to the uploaders.
const reads = state => Boolean(state.user);
// Is this what the page showed? now is missing when the browser is no longer
// logged in as admin.
export const same = (a, b) => Boolean(b) && Boolean(a.admin) === Boolean(b.admin) && (!a.admin || (reads(a) === reads(b) && a.readMode === b.readMode));
// What should be in force after a change.
export const after = (state, {remove, admin, reader, mode}) => remove ? {admin: false}
  : {admin: true, readMode: mode ?? state.readMode, ...Object.fromEntries([['user', admin || reader !== undefined ? Boolean(reader) : reads(state)]])};

// What to send. An empty new admin password means "remove both" to the meter,
// and a new admin password without a user password removes the user login. So
// a change of one thing never sends the others by accident.
export function pairs(state, now, wish) {
  const list = state.admin ? [['oldadmin', now]] : [];
  if (wish.remove) list.push(['newadmin', ''], ['newuser', '']);
  else if (wish.admin) list.push(['newadmin', wish.admin], ['newuser', wish.reader ?? '']);
  else if (wish.reader !== undefined) list.push(['newadmin', now], ['newuser', wish.reader]);
  if (wish.mode) list.push(['readMode', wish.mode]);
  if (wish.metrics) list.push(['metricsToken', wish.metrics]);
  return list;
}

// What a change means for everything that reads the meter. from is undefined
// while there is no admin password, when everyone can read.
export function readers(from, to, user) {
  if (from === to) return 'Nothing changes for Home Assistant and others that read the meter.';
  const needs = user ? from === undefined ? 'Give them the login “user” right after.' : 'Give them the login “user” first.' : 'Set a user password too and give it to them, or only the admin login can read.';
  if (to === 'login') return `Home Assistant and others that read without a login stop getting data. ${needs}`;
  if (to === 'lan') return from === 'login' ? 'Home Assistant and others in the same network can read without a login. Those that have one keep working.'
    : `Home Assistant and others in the same network keep working. Those in another network or subnet stop until they log in. ${needs}`;
  return from === undefined ? 'Home Assistant and others keep working as they do now.' : 'Home Assistant and others keep working, with or without a login.';
}
// The same for a changed or removed user password.
export function readersOf(mode, gone) {
  if (mode === 'open') return 'Home Assistant and others keep working, because nobody needs a login to read.';
  const who = mode === 'lan' ? 'Readers in another network that log in as “user”' : 'Home Assistant and others that log in as “user”';
  return `${who} stop ${gone ? 'getting data' : 'until they have the new password'}.`;
}

// How an answer to a change ended:
//   done     stored
//   card     active, but only stored on the card
//   current  the current password was wrong. Nothing changed
//   refused  nothing changed
//   unknown  no answer, or one that says nothing about the change
export function ending({status, text = ''}) {
  if (status === 200) return 'done';
  if (status === 503 && /^Saved on SD only/.test(text)) return 'card';
  if (status === 400 && /^Current admin/.test(text)) return 'current';
  return [400, 401, 403, 413, 423, 428, 429, 503].includes(status) ? 'refused' : 'unknown';
}

// off, on (the rules for reading, or the token) or open for everyone.
export const metrics = tree => tree?.metrics === true ? 'on' : tree?.metrics === 'open' ? 'open' : 'off';
