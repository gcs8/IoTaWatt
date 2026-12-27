// Setup / Passwords in a real browser: every change, what is sent for it, how it
// can fail, and that the browser is still logged in afterwards. The logins are
// made up for each run. access.py plays the meter.
import assert from 'node:assert/strict';
import {randomUUID} from 'node:crypto';
import {setTimeout as delay} from 'node:timers/promises';

const kit = '../../themes/_kit/setup-access-model.js';

// What a change must never send along. An empty newadmin removes both passwords.
async function rules() {
  const {pairs, wrong, unsendable, same, after, readers, ending} = await import(kit), names = (...given) => pairs(...given).map(([name, value]) => name + (value === '' ? ' empty' : ''));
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
  assert.match(unsendable('a€b'), /“€”/);
  assert.match(unsendable('é'), /“é”/);
  assert.equal(unsendable('%"\\~ '), undefined);
  assert.ok(!same({admin: true, user: false, readMode: 'lan'}, {admin: true, user: true, readMode: 'lan'}));
  assert.ok(!same({admin: false}, undefined), 'no answer about it means no admin login');
  assert.deepEqual(after({admin: true, user: true, readMode: 'lan'}, {admin: 'x', reader: ''}), {admin: true, user: false, readMode: 'lan'});
  assert.match(readers('lan', 'login', false), /stop getting data.*only the admin login/);
  assert.equal(ending({status: 503, text: 'Busy'}), 'refused');
  assert.equal(ending({status: 0}), 'unknown');
}

// What goes wrong around a change: another tab, Back, a lost or odd answer.
async function awkward(browser, preview, folder) {
  const home = '/themes/board/', view = '#/setup/passwords';
  const meter = visit => preview(folder, 'mains-72', null, async origin => {
    const context = await browser.newContext({serviceWorkers: 'block'}), page = await context.newPage(), failures = [], sent = [];
    page.setDefaultTimeout(8000);
    page.on('pageerror', error => failures.push(error.message));
    page.on('dialog', dialog => dialog.accept());
    page.on('request', request => { if (request.method() === 'POST') sent.push(Object.keys(JSON.parse(Buffer.from(request.postData(), 'base64')))); });
    const t = {origin, page, sent, field: (name, at = 0) => page.getByLabel(name, {exact: true}).nth(at), button: name => page.getByRole('button', {name, exact: true}),
      told: page.locator('dialog[aria-labelledby=su-told]'), said: page.locator('.su-access > [role=status]'), now: page.getByLabel('Current admin password', {exact: true}),
      go: hash => page.evaluate(to => { location.hash = to; }, hash),
      // Another program with the same login.
      elsewhere: async (...list) => {
        const status = await page.evaluate(async body => {
          for (;;) {
            const reply = await fetch('/auth', {method: 'POST', body, headers: {'X-IotaWatt-Request': '1'}});
            if (reply.status !== 429) return reply.status;
            await new Promise(done => setTimeout(done, 50));
          }
        }, btoa(JSON.stringify(Object.fromEntries(list))));
        assert.equal(status, 200);
        sent.length = 0;
      },
      setUp: async (admin, reader = '', mode = /^Anyone in the same network/) => {
        await t.field('New admin password').fill(admin);
        await t.field('Repeat it').fill(admin);
        await t.field('User password').fill(reader);
        await page.getByLabel(mode).check();
        await page.getByLabel(/^I have written the admin password down/).check();
        await t.button('Set the passwords').click();
      },
      carryOn: async () => { await t.told.getByRole('button', {name: 'Continue'}).click(); await t.now.waitFor(); sent.length = 0; }};
    try {
      // Two entries in the history, so that Back stays in Board.
      await page.goto(origin + home + '#/setup/device');
      await page.getByLabel('Name', {exact: true}).waitFor();
      await t.go(view);
      await t.button('Set the passwords').waitFor();
      await visit(t);
      assert.deepEqual(failures, []);
    } finally { await context.close(); }
  });
  const slowly = (t, act) => t.page.route(t.origin + '/auth', async route => { await delay(600); await act(route); }, {times: 1});

  // A password with % and two digits is not decoded on the way.
  for (const word of ['foo%20bar', '100%25']) {
    await meter(async t => {
      await t.setUp(word);
      await t.told.getByText('This browser is logged in with the new password.').waitFor();
      await t.carryOn();
      assert.equal(await t.page.locator('#access').innerText(), 'Admin');
    });
  }

  await meter(async t => {
    const {page, field, button, told, said, now, sent, go} = t, admin = randomUUID(), reader = randomUUID();
    const stale = async () => { await said.getByText('The settings changed since this page read them', {exact: false}).waitFor(); assert.deepEqual(sent, [], 'a change meant for the old state was sent'); };
    // Set elsewhere while this page still says that nothing is set.
    await t.elsewhere(['newadmin', admin], ['newuser', ''], ['readMode', 'open']);
    await t.setUp(randomUUID());
    await said.or(page.getByText('Only an admin can see')).first().waitFor();
    assert.deepEqual(sent, []);
    await page.goto('about:blank');
    { const [username, password] = ['admin', admin]; await page.context().setHTTPCredentials({username, password}); }
    await page.goto(t.origin + '/recovery/login?to=' + encodeURIComponent(home + view));
    await now.waitFor();
    // A user login added elsewhere would be removed by a new admin password.
    await t.elsewhere(['oldadmin', admin], ['newadmin', admin], ['newuser', reader]);
    await now.fill(admin);
    await field('New admin password').fill(randomUUID());
    await field('Repeat it').fill(await field('New admin password').inputValue());
    await page.getByLabel(/^I have written the admin password down/).check();
    await button('Change the admin password').click();
    await stale();
    await page.getByText('There is a user login.', {exact: false}).waitFor();
    // Passwords removed elsewhere would come back with a change of the user login.
    await t.elsewhere(['oldadmin', admin], ['newadmin', ''], ['newuser', '']);
    await now.fill(admin);
    await button('Remove the user login').click();
    await stale();
    await page.getByText(/^No admin password is set/).waitFor();
  });

  await meter(async t => {
    const {page, field, button, told, said, now, sent, go} = t, admin = randomUUID();
    // Back on the last dialog: it stays, and its button leads on.
    await t.setUp(admin, randomUUID());
    await told.getByText('This browser is logged in').waitFor();
    assert.ok(!(await told.innerText()).includes('Set a user password too'), 'one was just set');
    await page.goBack();
    await page.waitForFunction(() => location.hash === '#/setup/device');
    await told.getByText('This browser is logged in').waitFor();
    await told.getByRole('button', {name: 'Continue'}).click();
    await page.getByText('The name is part of the login.', {exact: false}).waitFor();
    await go(view);
    await now.waitFor();
    sent.length = 0;

    // Characters that would arrive as something else are refused here.
    for (const odd of ['€', 'é']) {
      await now.fill(admin + odd);
      await button('Clear the token').click();
      await page.locator('.su-error', {hasText: `can’t send “${odd}”`}).waitFor();
    }
    assert.deepEqual(sent, []);

    // Whatever comes of a save reaches a reader who has left.
    const leave = async (press, act, text) => {
      await now.fill(admin);
      await slowly(t, act);
      await press();
      await told.getByText('Keep this page open.').waitFor();
      await go('#/setup/device');
      await told.getByText(text, {exact: false}).waitFor();
      await told.getByRole('button', {name: 'Close'}).click();
      assert.equal(await page.locator('.su-host').count(), 0);
      await go(view);
      await now.waitFor();
    };
    const open = async () => { await page.getByLabel(/^Anyone who can reach it/).check(); await button('Save who may read').click(); };
    await leave(open, route => route.fulfill({status: 400, body: 'Error saving passwords.'}), 'Nothing was changed. The meter said: Error saving passwords.');
    await leave(open, route => route.fulfill({status: 400, body: 'Current admin password invalid.'}), 'That is not the current admin password.');
    await leave(open, route => route.continue(), 'Now reading works like this: anyone who can reach it.');
    await leave(async () => { await field('New user password').fill(randomUUID()); await button('Change the user password').click(); }, route => route.abort('connectionreset'), 'It is not known whether it has the new user password.');

    // An answer without a token is no new token.
    await now.fill(admin);
    await page.route(t.origin + '/auth', route => route.fulfill({status: 200, body: 'Passwords reset.'}), {times: 1});
    await button('Make a new token').click();
    await said.getByText('No new token arrived.', {exact: false}).waitFor();
    assert.ok(await told.isHidden());

    // Stored on the card only: in force, and it can be saved again.
    const once = () => page.evaluate(() => {
      const real = window.fetch;
      window.fetch = async (...given) => { const reply = await real(...given); if (given[0] !== '/auth') return reply; window.fetch = real; return new Response('Saved on SD only. Keep card installed and retry.', {status: 503}); };
    });
    await once();
    await now.fill(admin);
    await page.getByLabel(/^Anyone in the same network/).check();
    sent.length = 0;
    await button('Save who may read').click();
    await told.getByRole('button', {name: 'Save it again'}).click();
    await said.getByText('Now reading works like this: anyone in the same network.').waitFor();
    assert.deepEqual(sent.splice(0), [['oldadmin', 'readMode'], ['oldadmin', 'readMode']]);
    await once();
    await now.fill(admin);
    await button('Remove all passwords').click();
    await told.getByRole('button', {name: 'Save it again'}).click();
    await told.getByText('Anyone who reaches the meter can now change it.').waitFor();
    await page.waitForFunction(() => !document.querySelector('dialog[aria-labelledby=su-told]').textContent.includes('SD card'));
    assert.deepEqual(sent, [['oldadmin', 'newadmin', 'newuser'], ['newadmin', 'newuser']]);
    await told.getByRole('button', {name: 'Continue'}).click();
    await page.getByText(/^No admin password is set/).waitFor();
  });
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
      await page.locator('.su-error', {hasText: 'That is not the current admin password.'}).waitFor();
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
          if (given[0] !== '/auth') return real(...given);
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
      await told.getByRole('button', {name: 'Save it again'}).click();
      await told.getByText('This browser is logged in with the new password.').waitFor();
      assert.ok(!(await told.innerText()).includes('SD card'));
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
  await awkward(browser, preview, folder);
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
