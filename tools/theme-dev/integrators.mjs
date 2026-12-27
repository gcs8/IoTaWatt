// Setup / Integrators in a real browser: seen, added, renamed, removed and
// restarted, with every warning before the log is lost. integrators.py plays
// the meter.
import assert from 'node:assert/strict';
import {replay} from './replay.mjs';
import {randomUUID} from 'node:crypto';

export async function integrators(browser, preview, folder) {
  const home = '/themes/board/', list = '#/setup/integrators';
  const open = async (origin, visit, password) => {
    const username = 'admin';
    const context = await browser.newContext({serviceWorkers: 'block', ...(password && {httpCredentials: {origin, username, password}})});
    const page = await context.newPage(), failures = [], asked = [], commands = [];
    let mine = false; // the test itself reads, which may collide with the page
    page.setDefaultTimeout(8000);
    page.on('pageerror', error => failures.push(error.message));
    page.on('dialog', dialog => { asked.push(dialog.message()); return dialog.accept(); });
    page.on('request', request => {
      const url = new URL(request.url());
      if (url.origin !== origin) failures.push('external request');
      if (url.pathname === '/command') commands.push(url.search);
    });
    // The preview refuses overlapping requests. After a save the page has some of its own.
    const pending = new Set();
    page.on('request', request => pending.add(request));
    for (const end of ['requestfinished', 'requestfailed']) page.on(end, request => pending.delete(request));
    const quiet = async () => { for (let calm = 0; calm < 5; await new Promise(done => setTimeout(done, 20))) calm = pending.size ? 0 : calm + 1; };
    page.on('response', reply => { if (reply.status() === 429 && !mine) failures.push('overlapping request'); });
    const t = {page, asked, commands, button: name => page.getByRole('button', {name, exact: true}), field: name => page.getByLabel(name, {exact: true}),
      row: name => page.locator('.su-uploads li').filter({hasText: name}), go: hash => page.goto(origin + home + hash),
      stored: async () => { await quiet(); mine = true; const config = await page.evaluate(async () => { for (;;) { const reply = await fetch('/config.txt'); if (reply.status !== 429) return reply.json(); await new Promise(done => setTimeout(done, 50)); } }); await page.waitForTimeout(200); mine = false; return config; },
      review: async () => { await t.button('Review and save').click(); return page.locator('dialog').innerText(); },
      save: async () => { await t.button('Save to the meter').click(); await page.locator('dialog h2').filter({hasText: 'Saved and verified'}).waitFor(); await t.button('Done').click(); }};
    try { await visit(t); assert.deepEqual(failures, []); } finally { await context.close(); }
  };

  // From nothing to import and export, with the keyboard where it matters.
  await preview(folder, 'mains-72', null, origin => open(origin, async ({page, button, field, row, go, stored, review, save}) => {
    await go(list);
    await page.getByText('No integrators yet.').waitFor();
    await button('Add an integrator').click();
    assert.equal(await field('Name').inputValue(), 'Net');
    assert.match(await page.getByText(/^Nothing yet\./).innerText(), /Watts/);
    await field('Name').fill('Volt age');
    await page.locator('.su-error', {hasText: 'Use only letters'}).waitFor();
    await field('Name').fill('Grid');
    assert.ok(await button('Review and save').isDisabled(), 'no calculation yet');
    await page.getByRole('button', {name: /^@1\b/}).click();
    await page.getByText(/^Now [\d,.]+ W, counted as/).waitFor();
    await button('Add an integrator').click();
    // One is not offered inside another, and refused when typed.
    assert.equal(await page.locator('.su-picks li', {hasText: 'Σ'}).count(), 0);
    await field('Script as stored').fill('!+Grid');
    await page.locator('.su-problems', {hasText: 'An integrator can’t use another integrator.'}).waitFor();
    await button('Remove').click();
    await go('#/setup/outputs');
    await button('Add an output').click();
    await field('Name').fill('Imported');
    assert.equal(await field('Unit').inputValue(), 'Watts');
    await page.locator('.su-picks').getByRole('button', {name: /Grid positive/}).click();
    assert.match(await review(), /Integrator · Grid[^]*Added[^]*takes about 10 minutes/);
    await save();
    const config = await stored();
    assert.deepEqual(config.integrators, [{name: 'Grid', units: 'Wh', script: '@1'}]);
    assert.equal(config.outputs.at(-1).script, '!+Grid');
    await go(list);
    await row('Grid').getByText(/^Catching up/).waitFor();
    await row('Grid').getByText('Up to date').waitFor({timeout: 45000});
  }));

  const answer = randomUUID(), digest = ['admin', answer].join(':');
  await preview(folder, 'mains-72', null, origin => open(origin, async ({page, asked, commands, button, field, row, go, stored, review, save}) => {
    // Seen without opening anything, on the first page too.
    await page.goto(new URL('/recovery/login?to=' + encodeURIComponent('/themes/board/#/'), origin).href);
    await page.waitForFunction(() => /Integrator Barn: waiting|Integrator Barn: stuck/.test(document.querySelector('#alerts').textContent));
    await go('#/status');
    await page.locator('#page dt', {hasText: 'Integrator Pool'}).waitFor();
    assert.match(await page.locator('#page').innerText(), /Integrator Barn\s+Stuck · 49\.8 MB/);
    await go(list);
    for (const [name, state] of [['Grid', 'Up to date'], ['Barn', 'Stuck, 7h 0m behind'], ['Garage', 'Catching up, 5h 0m to go'], ['Pool', 'Set aside, 20h 0m to go']]) await row(name).getByText(state, {exact: true}).waitFor();

    // A rename says what it costs and who uses it, then takes them along.
    await row('Grid').getByRole('link').click();
    assert.ok(await button('Restart this integrator').isHidden(), 'nothing is wrong with this one');
    await button('Rename').click();
    const ask = page.locator('.su-ask');
    await ask.getByText(/The log of “Grid” is deleted from the card with all its totals/).waitFor();
    assert.match(await ask.innerText(), /Output · Imported[^]*Output · Exported/);
    await field('New name').fill('Barn');
    await ask.getByText('Another input, output or integrator has this name.').waitFor();
    await field('New name').press('Enter');
    assert.ok(await ask.isVisible());
    await button('Keep the name').click();
    assert.ok(await page.getByRole('region', {name: 'Changes'}).isHidden());
    await button('Rename').click();
    await field('New name').fill('Mains');
    await field('New name').press('Enter');
    await page.getByText('Mains, was Grid').waitFor();
    const text = await review();
    assert.match(text, /Integrators: what this means[^]*The log of “Grid” is deleted[^]*last 24 hours/);
    await save();
    assert.deepEqual((await stored()).outputs.slice(0, 2).map(o => o.script), ['!+Mains', '!-Mains*#-1']);

    // Removing one that is used: named before, and no save until that is solved.
    await go(list + '/1');
    await button('Remove').click();
    assert.match(asked.at(-1), /Remove “Barn”\? The log of “Barn” is deleted[^]*Output · Barn_in/);
    assert.ok(await button('Review and save').isDisabled());
    await page.locator('.su-fix', {hasText: 'Barn_in uses the integrator “Barn”'}).click();
    assert.match(page.url(), /outputs\/2$/);
    await button('Discard').click();
    await page.getByRole('region', {name: 'Changes'}).waitFor({state: 'hidden'});

    // A single direction is fine. Applying max to a sum can give a wrong daily total.
    await go('#/setup/uploaders/pvoutput');
    await button('Add PVOutput').click();
    await button('Add a value').click();
    await field('Name').selectOption('consumption');
    await page.locator('.su-picks').getByRole('button', {name: /Mains positive/}).click();
    assert.ok(await page.getByText(/wrong energy total|daily energy/).isHidden());
    await field('Script as stored').fill('(!+Mains+@1)>#0');
    await page.getByText(/daily energy/).waitFor();
    await button('Discard').click();
    await page.getByRole('region', {name: 'Changes'}).waitFor({state: 'hidden'});

    // One that only waits recovers by itself. A restart would delete its log.
    const answer = async (change, times) => page.route(url => url.pathname === '/status' && url.searchParams.has('integrations'), async route => {
      const reply = await replay(route), body = await reply.json();
      if (reply.status() === 200) Object.assign(body.integrations.find(i => i.name === 'Barn') ?? {}, change);
      await route.fulfill({response: reply, json: body});
    }, times && {times});
    await answer({failures: 3});
    await go('#/');
    await go(list + '/1');
    await row('Barn').getByText(/^Waiting/).waitFor();
    assert.equal(await page.getByRole('button', {name: 'Restart this integrator'}).count(), 0);
    await page.unrouteAll({behavior: 'wait'});

    // It says stuck, but has recovered when the button is used.
    await go('#/');
    await go(list + '/1');
    await button('Restart this integrator').waitFor();
    await answer({state: 'ok', failures: 0});
    await button('Restart this integrator').click();
    await page.getByText('does not report this integrator as stuck any more').waitFor();
    assert.deepEqual(commands, []);
    await page.unrouteAll({behavior: 'wait'});

    // Another tab starts a firmware update while the question is open.
    await go('#/');
    await go(list + '/1');
    await button('Restart this integrator').waitFor();
    await page.evaluate(() => { const real = window.confirm; window.confirm = () => { window.confirm = real; localStorage.setItem('sf.install', Date.now()); return true; }; });
    await button('Restart this integrator').click();
    await page.waitForTimeout(500);
    assert.deepEqual(commands, []);
    await page.evaluate(() => localStorage.removeItem('sf.install'));

    // The stuck one. While the command is on its way, no second one can start,
    // also not after the page was left or drawn again.
    await go('#/');
    await go(list + '/1');
    await button('Restart this integrator').waitFor();
    let let_go;
    const held = new Promise(done => { let_go = done; });
    await page.route('**/command?resetintegration=*', async route => { await held; await route.continue(); }, {times: 1});
    await button('Restart this integrator').click();
    await page.getByText('Asking the meter…').waitFor();
    assert.ok(await button('Restart this integrator').isDisabled());
    await button('Rename').click();
    await button('Keep the name').click();
    assert.ok(await button('Restart this integrator').isDisabled(), 'drawn again');
    for (const hash of [list + '/0', list + '/1']) await page.evaluate(to => { location.hash = to; }, hash);
    assert.ok(await button('Restart this integrator').isDisabled(), 'opened again');
    let_go();
    assert.match(asked.at(-1), /Its totals start again/);
    await page.getByText('It starts again. The old log is kept').waitFor();
    assert.deepEqual(commands, ['?resetintegration=Barn']);
    assert.equal(await page.getByRole('button', {name: 'Restart this integrator'}).count(), 0, 'from the old answer');
    await row('Barn').getByText(/^Set aside/).waitFor();
    await row('Barn').getByText('Up to date').waitFor({timeout: 45000});
  }, answer), digest, 'integrators');

  // One that the meter has not loaded reaches the first page, but not from an
  // answer that is older than the settings.
  await preview(folder, 'mains-72', null, origin => open(origin, async ({page}) => {
    await page.clock.install();
    await page.route(url => url.pathname === '/status' && url.searchParams.has('integrations'), async route => {
      const reply = await replay(route), body = await reply.json().catch(() => undefined);
      if (body?.integrations) body.integrations = body.integrations.filter(i => i.name !== 'Pool');
      await route.fulfill(body ? {response: reply, json: body} : {response: reply});
    });
    await page.goto(origin + home);
    const alerts = page.locator('#alerts'), missing = 'Integrator Pool: not running';
    for (let i = 0; i < 4; i++) { await page.clock.fastForward(2500); await page.waitForTimeout(150); }
    assert.match(await alerts.innerText(), /Integrator Barn: stuck/);
    assert.ok(!(await alerts.innerText()).includes(missing), 'too early to say');
    for (let i = 0; i < 30 && !(await alerts.innerText()).includes(missing); i++) { await page.clock.fastForward(2500); await page.waitForTimeout(150); }
    assert.ok((await alerts.innerText()).includes(missing));
  }), null, 'integrators');
  // Without an admin login the meter refuses. The page says so, and doesn't try.
  await preview(folder, 'mains-72', null, origin => open(origin, async ({page, commands, button, go}) => {
    await go(list + '/1');
    await page.getByText('The meter does this only if it has an admin password.', {exact: false}).waitFor();
    assert.ok(await button('Restart this integrator').isDisabled());
    assert.deepEqual(commands, []);
    await page.getByRole('link', {name: 'Set one under Passwords'}).click();
    await button('Set the passwords').waitFor();
  }), null, 'integrators');
  // A viewer sees the states and nothing of the configuration.
  await preview(folder, 'mains-72', null, origin => open(origin, async ({page, go}) => {
    await go(list);
    await page.locator('.su-viewer li', {hasText: 'Barn'}).getByText(/^Stuck/).waitFor();
    assert.equal(await page.locator('.su input').count(), 0);
  }), digest, 'integrators');
  console.log('C7 board: integrators added, renamed, removed and restarted, each loss said before it happens');
}
