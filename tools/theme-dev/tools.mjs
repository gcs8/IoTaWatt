// Board's Tools pages in a real browser, against the fixture server.
import assert from 'node:assert/strict';
import {randomUUID} from 'node:crypto';
import {readFileSync} from 'node:fs';
import {setTimeout as delay} from 'node:timers/promises';
import {replay} from './replay.mjs';

const home = '/themes/board/#/tools/';
const button = (page, name) => page.getByRole('button', {name, exact: true});
const says = (page, text) => page.locator('.to-status', {hasText: text}).waitFor();
// What the pages asked of the meter, without Board's own reads.
function record(page, origin) {
  const seen = [];
  page.on('request', request => {
    const url = new URL(request.url());
    if (url.origin !== origin || /^\/(?:themes|api)\//.test(url.pathname) || /^\/(?:query|status|config\.txt)$/.test(url.pathname)) return;
    seen.push({text: `${request.method()} ${url.pathname}${url.search}`, body: request.postData(), marked: request.headers()['x-iotawatt-request'] === '1'});
  });
  return seen;
}
const outside = async (page, path) => { // the preview refuses overlapping requests with 429
  for (;;) {
    const reply = await page.request.get(path);
    if (reply.status() !== 429) return reply;
    await delay(50);
  }
};
// The page waits for minutes. Move its clock, but let each request finish.
async function advance(page, done, steps = 60) {
  for (let i = 0; i < steps && !await done(); i++) { await page.clock.fastForward(2500); await delay(120); }
  assert.ok(await done(), await page.locator('.to-status').allInnerTexts().then(String));
}

async function messages(browser, preview, folder, boardPage) {
  await preview(folder, 'mains-72', null, async origin => boardPage(browser, origin, async page => {
    const seen = record(page, origin), rows = page.locator('.to-log li:not(.to-day)');
    await page.goto(origin + home + 'messages');
    await rows.first().waitFor();
    // Text from the log is never markup, and the newest comes first.
    assert.match(await rows.first().innerText(), /23:10:04\s*<b>Mock<\/b> log/);
    const search = page.getByRole('searchbox');
    await search.fill('write FAILED');
    assert.match(await page.locator('.to-find .su-help').innerText(), /^\d+ of \d+ loaded messages.*Older ones are not searched/);
    assert.equal(await rows.count(), await page.locator('.to-log mark').count());
    await search.fill('Reset reason');
    assert.ok((await page.locator('.to-log time').allInnerTexts()).every(t => /^\d\d:\d\d:\d\d UTC$/.test(t)), 'a hit under the wrong day');
    await search.fill('');
    const more = button(page, 'Load older messages');
    let count = await rows.count();
    for (let i = 0; i < 9 && await more.isVisible(); i++) {
      await more.click();
      await page.locator('.su-panel:not([aria-busy])', {has: page.locator('.to-log')}).waitFor();
      const next = await rows.count();
      assert.ok(next > count || await more.isHidden(), 'nothing older came');
      count = next;
    }
    await page.getByText('This is the oldest message on the card.').waitFor();
    const [now, old] = await Promise.all(['txt', 'old'].map(async end => (await outside(page, `${origin}/iotawatt/iotamsgs.${end}`)).text()));
    assert.equal(count, (old + now).split(/\r?\n/).filter(x => x.trim()).length);
    assert.ok(seen.every(r => /^GET \/iotawatt\/iotamsgs\.(?:txt|old)\?textpos=-\d+$/.test(r.text)), 'only partial reads');
    const [saved] = await Promise.all([page.waitForEvent('download'), button(page, 'Download').click()]);
    assert.match(saved.suggestedFilename(), /^iotawatt-messages-Iotw01-\w+\.txt$/);
    assert.equal(readFileSync(await saved.path(), 'utf8'), now);
    // Nothing is read in the background.
    const asked = seen.length;
    await delay(3000);
    assert.equal(seen.length, asked);
  }));
  console.log('C6 tools: the log in pieces, search, download');
}

async function wifi(browser, preview, folder, boardPage) {
  // The reverse proxy serves Board over HTTPS. The meter itself only serves HTTP.
  await preview(folder, 'mains-72', null, async origin => boardPage(browser, origin, async page => {
    const proxy = 'https://meter.test';
    await page.route(proxy + '/**', async route => route.fulfill({response: await page.request.get(route.request().url().replace(proxy, origin))}));
    await page.goto(proxy + home + 'wifi');
    await page.locator('.to-steps').waitFor();
    assert.ok((await page.locator('.to-steps').innerText()).includes('http://192.168.4.1/'));
  }));
  await preview(folder, 'mains-72', null, async origin => boardPage(browser, origin, async page => {
    const seen = record(page, origin), typed = 'wrong-password', news = page.locator('.to-status');
    await page.clock.install();
    await page.goto(origin + home + 'wifi');
    const facts = page.locator('.to-facts');
    await facts.waitFor();
    assert.match(await facts.innerText(), /HomeNet[^]*192\.0\.2\.72[^]*02:00:5E:00:00:72/);
    assert.deepEqual(seen, [], 'a visit alone starts no scan');
    const open = async () => {
      await button(page, 'Change network…').click();
      await advance(page, () => page.locator('.to-networks li').first().isVisible());
      await advance(page, async () => /networks found/.test(await page.locator('.to-form .to-status').innerText()));
    };
    const word = page.getByLabel('Password', {exact: true});
    await open();
    await page.locator('.to-networks button', {hasText: 'Workshop'}).click();
    assert.ok(await word.evaluate(x => x === document.activeElement && x.type === 'password'));
    // What the meter would refuse is not sent.
    await word.press('Enter');
    await page.getByText('This network needs a password.').waitFor();
    await word.fill('short');
    await word.press('Enter');
    await page.getByText('at least 8 characters').waitFor();
    // No is no. Escape too.
    await word.fill(typed);
    await word.press('Enter');
    await page.locator('dialog h2', {hasText: 'Connect to “Workshop”?'}).waitFor();
    assert.equal(await page.evaluate(() => document.activeElement.textContent), 'Cancel');
    await page.keyboard.press('Escape');
    await page.locator('dialog').waitFor({state: 'detached'});
    assert.deepEqual(seen.filter(r => r.text.startsWith('POST')), []);
    // With a wrong password the meter is gone for a minute and comes back.
    const connect = async () => { await word.press('Enter'); await button(page, 'Connect').click(); };
    // Leave after the meter accepts the change but before its answer arrives.
    // Go on only when this has seen the form go: the next page has one too.
    let left;
    const gone = new Promise(done => { left = done; });
    await page.route(origin + '/wifi', async route => {
      assert.equal((await replay(route)).status(), 202);
      assert.equal(await word.inputValue(), '');
      await page.click('nav a[href="#/"]');
      await page.locator('.to-form').waitFor({state: 'detached'});
      await route.abort('connectionreset');
      left();
    }, {times: 1});
    await connect();
    await gone;
    await page.goto(origin + home + 'wifi');
    await advance(page, () => news.filter({hasText: 'Not connected to “Workshop”. The meter went back to “HomeNet”'}).isVisible());
    const post = seen.filter(r => r.text.startsWith('POST'));
    assert.deepEqual(post.map(r => [r.text, [...new URLSearchParams(r.body)], r.marked]), [['POST /wifi', [['ssid', 'Workshop'], ['psk', typed]], true]]);
    const kept = await page.evaluate(() => JSON.stringify([{...localStorage}, {...sessionStorage}, location.href, document.documentElement.outerHTML, history.state]));
    assert.ok(!kept.includes(typed) && !seen.some(r => r.text.includes(typed)), 'the password stayed somewhere');
    // The right one.
    await open();
    await page.getByLabel('Network name', {exact: true}).fill('Workshop');
    await word.fill('right-password');
    await connect();
    await says(page, 'Trying “Workshop”');
    await advance(page, () => news.filter({hasText: 'Connected to “Workshop”'}).isVisible());
    await advance(page, async () => /Workshop/.test(await facts.innerText()));
    // A lost answer costs 15 s of the minute. At 66 s the old password works again.
    await open();
    await page.locator('.to-networks button', {hasText: 'Workshop'}).click();
    await word.fill(typed);
    await page.route(origin + '/wifi', async route => {
      await page.clock.fastForward(15000);
      await route.abort('connectionreset');
    }, {times: 1});
    await connect();
    await says(page, 'Trying “Workshop”');
    await page.route(origin + '/status?wifi', async route => {
      const {wifi} = await (await replay(route)).json();
      wifi.connecttime += 66;
      await route.fulfill({json: {wifi}});
    }, {times: 1});
    await page.clock.fastForward(51000);
    await button(page, 'Change network…').waitFor();
    assert.match(await news.first().innerText(), /over a minute.*old password/);
    // The next network gives it another address. Say where to look, and don't send again.
    await open();
    await page.locator('.to-networks button', {hasText: 'Attic'}).click();
    await word.fill('right-password');
    await connect();
    await says(page, 'Trying “Attic”');
    await advance(page, () => news.filter({hasText: 'No answer at this address'}).isVisible(), 120);
    assert.match(await news.first().innerText(), /Join that network and open http:\/\/iotw01\.local\//i);
    assert.ok(await button(page, 'Look here again').isVisible());
    assert.equal(seen.filter(r => r.text.startsWith('POST')).length, 4);
    await button(page, 'Look here again').click();
    await button(page, 'Forget Wi-Fi…').evaluate(b => { b.click(); b.click(); });
    await page.locator('dialog').first().waitFor();
    assert.equal(await page.locator('dialog').count(), 1);
    await page.locator('dialog').getByText(/meter’s name.*otherwise IotaWatt/).waitFor();
    await button(page, 'Forget Wi-Fi').click();
    await says(page, 'No answer.');
    assert.ok(!await news.filter({hasText: 'Trying'}).count());
  }));
  // The answer to the change gets lost: watch, don't repeat it.
  await preview(folder, 'mains-72', null, async origin => boardPage(browser, origin, async page => {
    const seen = record(page, origin);
    await page.clock.install();
    await page.route(origin + '/wifi', async route => { await replay(route); await route.abort('connectionreset'); });
    await page.goto(origin + home + 'wifi');
    await button(page, 'Change network…').click();
    await page.getByLabel('Network name', {exact: true}).fill('Garden guests');
    await advance(page, async () => /found/.test(await page.locator('.to-form .to-status').innerText()));
    await page.getByLabel('Password', {exact: true}).press('Enter');
    await page.locator('dialog').getByText('You entered no password').waitFor();
    await button(page, 'Connect').click();
    await advance(page, () => page.locator('.to-status', {hasText: 'Connected to “Garden guests”'}).isVisible());
    assert.equal(seen.filter(r => r.text.startsWith('POST')).length, 1);
    // Forgetting it needs a yes, and the way back stays on the page.
    // The meter restarted under a new name after Board opened.
    await page.route(origin + '/status?device', route => route.fulfill({json: {device: {name: 'Basement'}}}));
    await button(page, 'Forget Wi-Fi…').click();
    await page.locator('dialog').getByText('iota', {exact: true}).waitFor();
    assert.ok(await page.locator('dialog .to-steps').getByText('Basement', {exact: true}).isVisible());
    await button(page, 'Cancel').click();
    assert.ok(!seen.some(r => r.text.includes('disconnect')));
    await page.unroute(origin + '/status?device');
    await button(page, 'Forget Wi-Fi…').click();
    await button(page, 'Forget Wi-Fi').click();
    await says(page, 'The meter has left the network');
    assert.deepEqual(seen.filter(r => r.text.includes('/command')).map(r => [r.text, r.marked]), [['GET /command?disconnect', true]]);
    assert.match(await page.locator('.to-steps').innerText(), /Its password is IotaWatt\b[^]*192\.168\.4\.1/);
  }));
  console.log('C6 tools: scan, wrong password, new address, lost answer, forget');
}

async function backup(browser, preview, folder, boardPage) {
  await preview(folder, 'mains-72', null, async origin => boardPage(browser, origin, async page => {
    const seen = record(page, origin), posts = () => seen.filter(r => r.text.startsWith('POST'));
    const stored = async () => (await outside(page, origin + '/config.txt')).text();
    const choose = (text, name = 'backup.json') => page.getByLabel('Backup file').setInputFiles({name, mimeType: 'application/json', buffer: Buffer.from(text)});
    const before = await stored();
    await page.goto(origin + home + 'backup');
    await page.getByText('passwords and tokens of your upload services').waitFor();
    const [saved] = await Promise.all([page.waitForEvent('download'), button(page, 'Download the configuration').click()]);
    assert.match(saved.suggestedFilename(), /^iotawatt-config-Iotw01-\w+\.json$/);
    assert.equal(readFileSync(await saved.path(), 'utf8'), before);
    await choose('{"not": "it"}');
    await button(page, 'Restore…').click();
    await says(page, 'This isn’t an IoTaWatt configuration file');
    await choose(before);
    await button(page, 'Restore…').click();
    await says(page, 'already has exactly this configuration');
    const other = JSON.parse(before);
    other.device.name = 'Garage';
    other.inputs[1].name = 'Restored_CT';
    await choose(JSON.stringify(other));
    await button(page, 'Restore…').click();
    await page.locator('dialog').getByText('“Iotw01” will be called “Garage”').waitFor();
    await button(page, 'Cancel').click();
    await page.locator('dialog').waitFor({state: 'detached'});
    assert.deepEqual(posts(), []);
    // Someone saves while the question is open.
    await button(page, 'Restore…').click();
    await page.locator('dialog').waitFor();
    const reply = await outside(page, origin + '/config.txt'), theirs = {...await reply.json(), theirs: 1};
    for (let status = 429; status === 429; await delay(50)) {
      status = (await page.request.post(origin + '/edit', {headers: {'X-IotaWatt-Request': '1', 'X-configSHA256': reply.headers()['x-configsha256']},
        multipart: {file: {name: '/config+1.txt', mimeType: 'text/plain', buffer: Buffer.from(JSON.stringify(theirs))}}})).status();
    }
    await button(page, 'Restore').click();
    await says(page, 'Someone else changed the configuration');
    assert.deepEqual(JSON.parse(await stored()), theirs);
    await button(page, 'Restore…').click();
    // Coming back to Backup during the upload must still show its result.
    await page.route(origin + '/edit', async route => {
      await page.goto(origin + home + 'restart');
      await button(page, 'Restart…').waitFor();
      await page.goto(origin + home + 'backup');
      await button(page, 'Restore…').waitFor();
      await route.continue();
    }, {times: 1});
    await button(page, 'Restore').click();
    await says(page, 'Restored and checked');
    assert.equal(await stored(), JSON.stringify(other));
    assert.ok(posts().every(r => r.marked));
    assert.match(await page.locator('.to-status', {hasText: 'Restored'}).innerText(), /\/backup\/config-/);
    await page.goto(origin + '/themes/board/#/');
    // Names are read at once, after 8 s and then once a minute. A busy meter can refuse the first two.
    await page.locator('.pad b', {hasText: 'Restored_CT'}).waitFor({timeout: 75000});
    // Open Setup before the card accepts or refuses the restore's first upload.
    for (const ok of [false, true]) {
      await page.goto(origin + home + 'backup');
      await choose(before);
      await button(page, 'Restore…').click();
      await page.route(origin + '/edit', async route => {
        await page.goto(origin + '/themes/board/#/setup/inputs');
        await page.locator('.su h2', {hasText: 'Setup'}).waitFor();
        return ok ? route.continue() : route.fulfill({status: 400});
      }, {times: 1});
      await button(page, 'Restore').click();
      assert.equal(await page.locator('.su-inputs [data-k=row1] b').innerText(), ok ? theirs.inputs[1].name : 'Restored_CT');
    }
    // An unfinished number in Setup must not silently swallow Restore.
    await page.goto(origin + '/themes/board/#/setup/device');
    await page.getByLabel('Time zone', {exact: true}).selectOption('');
    await page.getByLabel('UTC offset, hours').fill('abc');
    await page.goto(origin + home + 'backup');
    await choose(JSON.stringify(other));
    await button(page, 'Restore…').click();
    await says(page, 'Correct or discard');
    assert.equal(await stored(), before);
    // Restart: asks, sends one marked request and sees the meter come back.
    await page.clock.install();
    await page.goto(origin + home + 'restart');
    await button(page, 'Restart…').click();
    await button(page, 'Restart').click();
    await says(page, 'This page says when');
    await page.goto(origin + home + 'backup');
    await button(page, 'Restore…').waitFor();
    await page.goto(origin + home + 'restart');
    await says(page, 'Restarting');
    await page.clock.setSystemTime(new Date(Date.now() + 3600000));
    await advance(page, () => page.locator('.to-status', {hasText: /back after \d{1,2} seconds/}).isVisible(), 10);
    assert.deepEqual(seen.filter(r => r.text.includes('/command')).map(r => [r.text, r.marked]), [['GET /command?restart', true]]);
  }));
  console.log('C6 tools: backup, restore with a conflict, restart');
}

async function refused(browser, preview, folder, boardPage, password) {
  // A viewer gets no prompt, and nothing that only an admin may see is asked for.
  const pages = ['messages', 'wifi', 'backup', 'restart'];
  await preview(folder, 'mains-72', null, async origin => {
    await boardPage(browser, origin, async page => {
      const seen = record(page, origin), denied = [];
      page.on('response', reply => { if (reply.status() === 401) denied.push(reply.url()); });
      for (const name of pages) {
        await page.goto(origin + home + name);
        await page.locator('#stage').getByText('only for admins').waitFor();
        assert.doesNotMatch(await page.innerText('main'), /HomeNet|192\.0\.2|02:00:5E/);
      }
      assert.deepEqual([denied, seen], [[], []]);
    });
    // Logging in comes back to the page. Then the login is refused in the middle.
    await boardPage(browser, origin, async page => {
      await page.goto(origin + home + 'wifi');
      await Promise.all([page.waitForEvent('load'), page.locator('#stage').getByRole('button', {name: 'Log in as admin'}).click()]);
      await page.locator('.to-facts', {hasText: 'HomeNet'}).waitFor();
      assert.ok(page.url().endsWith('#/tools/wifi'));
      await page.route(url => ['/wifi', '/wifi/scan', '/config.txt', '/command'].includes(url.pathname) || url.pathname.startsWith('/iotawatt/'), route => route.fulfill({status: 401, body: 'IoTaWatt-Login'}));
      await page.goto(origin + home + 'messages');
      await says(page, 'did not accept the login');
      await page.goto(origin + home + 'wifi');
      await button(page, 'Change network…').click();
      await says(page, 'No scan. The meter did not accept the login');
      await page.getByLabel('Network name', {exact: true}).fill('Workshop');
      await page.getByLabel('Password', {exact: true}).fill('right-password');
      await page.keyboard.press('Enter');
      await button(page, 'Connect').click();
      await says(page, 'Not changed. The meter did not accept the login');
      assert.equal(await page.getByLabel('Password', {exact: true}).inputValue(), '');
      await page.goto(origin + home + 'backup');
      await button(page, 'Download the configuration').click();
      await says(page, 'Not saved. The meter did not accept the login');
    }, {origin, username: 'admin', password});
  }, `admin:${password}`);
  // The card goes while Board is open. These are the firmware's answers then.
  await preview(folder, 'mains-72', null, async origin => boardPage(browser, origin, async page => {
    await page.goto(origin + home + 'restart');
    await button(page, 'Restart…').waitFor();
    await page.route(url => ['/wifi', '/wifi/scan', '/config.txt', '/command'].includes(url.pathname) || url.pathname.startsWith('/iotawatt/'),
      route => route.fulfill({status: 503, headers: {'Retry-After': '60'}, body: 'Unavailable during recovery'}));
    await page.route(origin + '/status?wifi', route => route.fulfill({json: {stats: {sd_ok: false}}}));
    await button(page, 'Restart…').click();
    await button(page, 'Restart').click();
    await says(page, 'SD card is missing or not ready');
    for (const [name, act] of [['messages'], ['wifi', 'Change network…'], ['backup', 'Download the configuration']]) {
      await page.goto(origin + home + name);
      if (act) await button(page, act).click();
      await says(page, 'SD card is missing or not ready');
    }
    await page.goto(origin + home + 'wifi');
    await page.locator('.to-facts', {hasText: 'Not reported'}).waitFor();
  }));
  console.log('C6 tools: viewer, login, refused login, no SD card');
}

export async function toolsTrip(browser, preview, folder, boardPage) {
  for (const part of [messages, wifi, backup, refused]) await part(browser, preview, folder, boardPage, randomUUID());
}
