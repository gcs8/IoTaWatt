// Setup / Passwords in a real browser: every change, what is sent for it, how it
// can fail, and that the browser is still logged in afterwards. The logins are
// made up for each run. access.py plays the meter.
import assert from 'node:assert/strict';
import {randomUUID} from 'node:crypto';
import {setTimeout as delay} from 'node:timers/promises';

const kit = '../../themes/_kit/setup-access-model.js';

// What a change must never send along. An empty newadmin removes both passwords.
async function rules() {
  const {pairs, wrong, readers, ending} = await import(kit), names = (...given) => pairs(...given).map(([name, value]) => name + (value === '' ? ' empty' : ''));
  const locked = {admin: true};
  assert.deepEqual(names(locked, 'now', {mode: 'lan'}), ['oldadmin', 'readMode']);
  assert.deepEqual(names(locked, 'now', {metrics: 'rotate'}), ['oldadmin', 'metricsToken']);
  assert.deepEqual(pairs(locked, 'now', {reader: 'r'}).map(p => p[1]), ['now', 'now', 'r']);
  assert.deepEqual(names(locked, 'now', {admin: 'next', reader: ''}), ['oldadmin', 'newadmin', 'newuser empty']);
  assert.deepEqual(names(locked, 'now', {remove: true}), ['oldadmin', 'newadmin empty', 'newuser empty']);
  assert.deepEqual(names({admin: false}, undefined, {admin: 'next', reader: 'r', mode: 'login'}), ['newadmin', 'newuser', 'readMode']);
  for (const text of ['', 'grün', ' lead', 'trail ', 'x'.repeat(65)]) assert.ok(wrong(text), text);
  assert.ok(wrong('same', {other: 'same'}));
  for (const text of ['a', '"\\:\'&%', 'x'.repeat(64)]) assert.equal(wrong(text), undefined);
  assert.match(readers('lan', 'login', false), /stop getting data.*only the admin login/);
  assert.equal(ending({status: 503, text: 'Busy'}), 'refused');
  assert.equal(ending({status: 0}), 'unknown');
}

export async function access(browser, preview, folder) {
  await rules();
  const invent = () => 'pw ' + randomUUID().slice(0, 13), home = '/themes/board/#/setup/passwords';
  await preview(folder, 'mains-72', null, async origin => {
    const context = await browser.newContext({serviceWorkers: 'block'});
    const page = await context.newPage(), failures = [], sent = [], asked = [];
    page.setDefaultTimeout(8000);
    page.on('pageerror', error => failures.push(error.message));
    page.on('dialog', dialog => { asked.push(dialog.message()); return dialog.accept(); });
    page.on('request', request => {
      if (new URL(request.url()).origin !== origin) failures.push('external request');
      if (request.method() === 'POST') sent.push(Object.keys(JSON.parse(Buffer.from(request.postData(), 'base64'))));
    });
    page.on('response', reply => { if (reply.status() === 429) failures.push('overlapping request'); });
    const field = (name, at = 0) => page.getByLabel(name, {exact: true}).nth(at), button = name => page.getByRole('button', {name, exact: true});
    const told = page.locator('dialog[aria-labelledby=su-told]'), said = page.locator('.su-access > [role=status]');
    const now = field('Current admin password');
    const load = async () => { await page.goto('about:blank'); await page.goto(origin + home); };
    // No secret in the page, its address, its storage or the browser's list of requests.
    const clean = async (...texts) => {
      const seen = await page.evaluate(() => JSON.stringify([location.href, document.documentElement.outerHTML, {...localStorage}, {...sessionStorage},
        performance.getEntries().map(e => e.name), [...document.querySelectorAll('input')].map(i => i.value)]));
      texts.forEach((text, i) => { for (const form of [text, encodeURIComponent(text), btoa(text)]) assert.ok(!seen.includes(form), `secret ${i + 1} is left in the page`); });
    };
    const carryOn = async () => {
      await told.getByRole('button', {name: 'Continue'}).click();
      await now.waitFor();
      assert.equal(await page.locator('#access').innerText(), 'Admin');
    };
    try {
      let admin = invent(), reader = invent();
      await load();
      await page.getByText(/^No admin password is set\. Anyone who reaches the meter/).waitFor();
      await page.locator('.su-tabs').getByRole('img', {name: 'No admin password'}).waitFor();
      // Nothing is sent before the form is right and the warning is ticked.
      await field('New admin password').fill('grün');
      await page.getByText(/letters without accents/).waitFor();
      await field('New admin password').fill(admin);
      await field('Repeat it').fill(admin + 'x');
      await field('User password').fill(admin);
      await button('Set the passwords').click();
      await page.getByText('The two are not the same.').waitFor();
      await page.getByText(/Use a different one for each login/).waitFor();
      await page.getByText('Write it down first, then tick this.').waitFor();
      await field('Repeat it').fill(admin);
      await field('User password').fill(reader);
      await page.getByText(/^Home Assistant and others that read without a login stop getting data/).waitFor();
      await page.getByLabel(/^I have written the admin password down/).check();
      assert.deepEqual(sent, []);
      await field('Repeat it').press('Enter');
      await told.getByText('This browser is logged in with the new password.').waitFor();
      await page.keyboard.press('Escape');
      assert.ok(await told.isVisible(), 'the page has no login to go on with');
      assert.deepEqual(sent.splice(0), [['newadmin', 'newuser', 'readMode']]);
      await clean(admin, reader);
      await carryOn();
      await clean(admin, reader);
      assert.equal(await page.locator('.su-tabs [role=img]').count(), 0);

      // Reading: nobody gets in without a login, then the same network does.
      const outside = async ([username, password] = []) => {
        const other = await browser.newContext(username && {httpCredentials: {origin, username, password}});
        try { return (await (await other.newPage()).goto(origin + '/status?device')).status(); } finally { await other.close(); }
      };
      const status = async login => { for (;;) { const code = await outside(login); if (code !== 429) return code; await delay(60); } };
      assert.equal(await status(), 401);
      assert.equal(await status(['user', reader]), 200);
      await page.getByLabel(/^Anyone in the same network/).check();
      await button('Save who may read').click();
      await page.getByText('Enter the current admin password first.').waitFor();
      await now.fill('wrong one');
      await button('Save who may read').click();
      await page.getByText('That is not the current admin password.').waitFor();
      await now.fill(admin);
      await button('Save who may read').click();
      await said.getByText('Now reading works like this: anyone in the same network.').waitFor();
      assert.deepEqual(sent.splice(0), [['oldadmin', 'readMode'], ['oldadmin', 'readMode']]);
      assert.equal(await status(), 200);
      await page.getByText('There is a user login.', {exact: false}).waitFor();
      await clean(admin);

      // The token is on the screen once and nowhere after that.
      await now.fill(admin);
      await button('Make a new token').click();
      const issued = await told.getByLabel('Metrics token').inputValue();
      assert.match(issued, /^[\da-f]{32}$/);
      await told.getByRole('button', {name: 'I have it'}).click();
      await said.getByText('The new token is in force.').waitFor();
      await clean(admin, issued);
      await now.fill(admin);
      await button('Clear the token').click();
      await said.getByText('There is no metrics token now.').waitFor();
      assert.deepEqual(sent.splice(0), [['oldadmin', 'metricsToken'], ['oldadmin', 'metricsToken']]);

      // The user password alone, then none. The admin login stays. A lost answer
      // is no success, because the meter only says that there is a user login.
      const next = invent();
      await now.fill(admin);
      await field('New user password').fill(next);
      await page.route(origin + '/auth', route => route.abort('connectionreset'), {times: 1});
      await button('Change the user password').click();
      await said.getByText('It is not known whether it has the new user password.', {exact: false}).waitFor();
      assert.equal(sent.splice(0).length, 1);
      await now.fill(admin);
      await field('New user password').fill(next);
      await button('Change the user password').click();
      await said.getByText('The user password is changed.').waitFor();
      await now.fill(admin);
      await button('Remove the user login').click();
      await said.getByText('The user login is removed.').waitFor();
      await page.getByText('There is no user login.', {exact: false}).waitFor();
      assert.deepEqual(sent.splice(0), [['oldadmin', 'newadmin', 'newuser'], ['oldadmin', 'newadmin', 'newuser']]);
      await now.fill(admin);
      await field('User password').fill(next);
      await button('Set the user password').click();
      await said.getByText('The user login is set.').waitFor();

      // Ask for a login again. The page warns first, and goes on.
      await now.fill(admin);
      await page.getByLabel(/^Only with a login/).check();
      await button('Save who may read').click();
      await said.getByText('Now reading works like this: only with a login.').waitFor();
      assert.match(asked.at(-1), /Home Assistant and others that read without a login stop getting data/);

      // A new admin password. The old one is worth nothing, the user login stays.
      const old = admin;
      admin = invent();
      const change = async () => {
        await now.fill(old);
        await field('New admin password').fill(admin);
        await field('Repeat it').fill(admin);
        await field('User password').fill(next);
        await page.getByLabel(/^I have written the admin password down/).check();
        await button('Change the admin password').click();
      };
      // First the answer gets lost before the meter hears of it.
      await page.route(origin + '/auth', route => route.abort('connectionreset'), {times: 1});
      await change();
      await told.getByText('It is not known whether the new password is stored.', {exact: false}).waitFor();
      await clean(old, admin, next);
      await told.getByRole('button', {name: 'Log in'}).click(); // the old login still works, so nothing is asked
      await now.waitFor();
      // Then it is stored on the card only.
      await page.evaluate(() => {
        const real = window.fetch;
        window.fetch = async (...given) => {
          window.fetch = real;
          return new Response((await real(...given)).ok ? 'Saved on SD only. Keep card installed and retry.' : 'refused', {status: 503});
        };
      });
      // Meanwhile the reader goes back to another page. The outcome comes along.
      await page.route(origin + '/auth', async route => { await delay(700); await route.continue(); }, {times: 1});
      await change();
      await told.getByText('Keep this page open.').waitFor();
      await page.evaluate(() => { location.hash = '#/setup/device'; });
      await now.waitFor({state: 'detached'});
      await told.getByText(/not in the meter’s own memory/).waitFor();
      await clean(old, admin, next);
      await told.getByRole('button', {name: 'Continue'}).click();
      await page.getByText('The name is part of the login.', {exact: false}).waitFor();
      await page.goto(origin + home);
      await now.waitFor();
      assert.equal(await page.locator('#access').innerText(), 'Admin');
      assert.equal(await status(['admin', old]), 401);
      assert.equal(await status(['admin', admin]), 200);
      assert.equal(await status(['user', next]), 200);

      // Other changes wait in the draft, and a new login would lose them.
      await page.goto(origin + '/themes/board/#/setup/inputs/1');
      await page.getByLabel('Name', {exact: true}).fill('Waiting');
      await page.goto(origin + home);
      await page.getByText('Save or discard your other changes first.', {exact: false}).waitFor();
      assert.ok(await button('Remove all passwords').isDisabled());
      await button('Discard').click();
      await now.waitFor();
      await now.fill(admin);
      await button('Remove all passwords').click();
      await told.getByRole('button', {name: 'Continue'}).click();
      await page.getByText(/^No admin password is set/).waitFor();
      assert.equal(await status(), 200);
      assert.deepEqual(failures, []);
    } finally { await context.close(); }
  });
  // A viewer sees no settings and is not asked for a login.
  await preview(folder, 'mains-72', null, async origin => {
    const page = await browser.newPage(), denied = [];
    try {
      page.on('response', reply => { if (reply.status() === 401) denied.push(reply.url()); });
      await page.goto(origin + home);
      await page.getByText('Only an admin can see or change the logins').waitFor();
      assert.equal(await page.locator('.su input').count(), 0);
      assert.deepEqual(denied, []);
    } finally { await page.close(); }
  }, 'admin:' + randomUUID());
  await preview(folder, 'legacy-fw', null, async origin => {
    const page = await browser.newPage();
    try {
      await page.goto(origin + home);
      await page.getByText('This firmware needs the built-in UI for its passwords.').waitFor();
    } finally { await page.close(); }
  });
  console.log('C7 board: passwords, read access and the metrics token, with the browser logged in throughout');
}
