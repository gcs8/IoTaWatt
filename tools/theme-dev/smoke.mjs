// C6 and C7. All browser traffic stays on the ephemeral fixture origin.
import {chromium} from 'playwright';
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {once} from 'node:events';
import {createServer} from 'node:http';
import {createHash, randomUUID} from 'node:crypto';
import {existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';
import {createInterface} from 'node:readline';
import {setTimeout as delay} from 'node:timers/promises';
import {isDeepStrictEqual} from 'node:util';
import {access} from './access.mjs';
import {integrators} from './integrators.mjs';
import {recovery} from './recovery.mjs';
import {deviceTrip, measureTrip} from './setup_more.mjs';
import {toolsTrip} from './tools.mjs';
import {firmwareTrip} from './firmware.mjs';
import {replay} from './replay.mjs';

const themes = resolve(import.meta.dirname, '../../themes');
const scenarios = ['mains-72', 'main-73', 'fresh', 'busy', 'restricted', 'legacy-fw', 'single', 'three-wye'];
const shots = process.env.THEME_SCREENSHOTS;
if (shots) mkdirSync(shots, {recursive: true});
const read = path => readFileSync(path, 'utf8');
const load = path => JSON.parse(read(path));
// New readings after the clock was moved by 6 s or more. The age counts from their
// arrival, but Board may read /config.txt before it shows them. On a busy runner
// that takes a second. Then '0s' never appears, and the next poll is 5 s away.
const fresh = /Received [0-4]s ago/;
// Moving the clock also fires the page's own request timeout. A request it cuts off
// is still busy in the server, so the next one overlaps it and gets 'Busy'. So does
// a request the test sends itself. Wait until the page has none open.
const inFlight = new WeakMap();
async function idle(page) {
  for (let quiet = 0; quiet < 3; await delay(20)) quiet = inFlight.get(page).size ? 0 : quiet + 1;
}
async function forward(page, ms) {
  await idle(page);
  await page.clock.fastForward(ms);
}

async function preview(folder, scenario, record, visit, digest, fault) {
  const args = ['-B', join(import.meta.dirname, 'serve.py'), folder, '--port', '0',
    '--scenario', scenario, '--fast', '--smoke'];
  if (digest) args.push('--digest', digest);
  if (fault) args.push('--fault', fault);
  if (record) args.push('--sentinels', '--record', record);
  const server = spawn('python3', args, {stdio: ['ignore', 'pipe', 'inherit']});
  const closed = once(server, 'close');
  const output = createInterface({input: server.stdout});
  try {
    const address = await Promise.race([once(output, 'line'), closed]);
    assert.match(address[0], /^http:\/\/127\.0\.0\.1:\d+\/$/);
    await visit(new URL(address[0]).origin);
  } finally {
    server.kill();
    await closed;
  }
}

function expected(scenario, url, status) {
  return (scenario === 'fresh' && url.pathname === '/query' && url.search === '?show=series' && status === 503) ||
    (scenario === 'restricted' && url.pathname === '/query' && url.searchParams.has('select') && status === 503) ||
    (scenario === 'legacy-fw' && url.pathname === '/api/v1/info' && status === 404) ||
    (scenario === 'busy' && url.pathname === '/api/v1/live' && status === 503);
}

async function visit(browser, origin, scenario, manifest, route, width, colorScheme, edit) {
  const context = await browser.newContext({viewport: {width, height: width === 390 ? 844 : 900},
    colorScheme, serviceWorkers: 'block'});
  context.setDefaultTimeout(5000);
  const failures = [], queries = [];
  let lastStats = -Infinity;
  let freshConfig;
  try {
    await context.route('**/*', intercept => {
      const url = new URL(intercept.request().url());
      if (url.origin !== origin) {
        failures.push('external request');
        return intercept.abort();
      }
      if (url.pathname === '/status' && url.searchParams.has('stats')) {
        if (performance.now() - lastStats < 60000) failures.push('stats repeated within 60 seconds');
        lastStats = performance.now();
      }
      return intercept.continue();
    });
    await context.routeWebSocket('**/*', socket => { failures.push('websocket'); socket.close(); });
    const page = await context.newPage();
    page.on('pageerror', error => failures.push('uncaught page error: ' + error.stack));
    page.on('console', msg => {
      if (msg.type() !== 'error') return;
      const match = /^Failed to load resource: the server responded with a status of (\d+)/.exec(msg.text());
      if (!match || !expected(scenario, new URL(msg.location().url, origin), Number(match[1]))) {
        failures.push('console error');
      }
    });
    page.on('requestfailed', () => failures.push('failed request'));
    page.on('response', response => {
      const url = new URL(response.url());
      if (response.status() >= 400 && !expected(scenario, url, response.status())) {
        failures.push(`unexpected HTTP ${response.status()}`);
      }
      if (scenario === 'fresh' && url.pathname === '/config.txt') {
        freshConfig = response;
        if (response.status() !== 200) failures.push('fresh config must return 200');
      }
      if (url.pathname === '/query' && response.ok()) {
        queries.push(response.json().then(data => {
          const rows = Array.isArray(data) ? data : data.data ?? data.series;
          if (!Array.isArray(rows) || rows.length > 300) failures.push('query shape or row limit');
        }).catch(() => failures.push('invalid query response')));
      }
    });
    // These start dark whatever the browser prefers.
    const own = ['board', 'instrument'].includes(manifest.id);
    if (own) {
      await page.addInitScript(([id, scheme]) => localStorage.setItem(`sf.${id}.appearance`, scheme), [manifest.id, colorScheme]);
    }
    await page.addInitScript(() => {
      window.sf = {ready() { window.readyAt ??= performance.now(); }};
    });
    await page.goto(`${origin}/themes/${manifest.id}/${route}`);
    await page.waitForFunction(() => window.readyAt !== undefined);
    const state = await page.evaluate(() => ({
      hash: location.hash, ready: window.readyAt,
      overflow: document.documentElement.scrollWidth > innerWidth,
      heading: document.querySelector('main h1')?.innerText,
    }));
    assert.equal(state.hash, route);
    assert.ok(state.ready <= 5000, 'late sf.ready()');
    assert.ok(!state.overflow, 'horizontal overflow');
    assert.ok(await page.locator('a[href="/recovery"]').first().isVisible(), 'missing recovery link');
    if (own) {
      assert.equal(await page.locator('html').getAttribute('data-theme'), colorScheme);
    }
    if (manifest.id === 'template') {
      const headings = {'#/': 'Live readings', '#/graphs': 'Last ten minutes',
        '#/setup/inputs': 'Setup', '#/tools': 'Tools'};
      assert.ok(headings[route] && headings[route] === state.heading, 'wrong route rendered');
      if (scenario === 'fresh' && route === '#/setup/inputs') {
        assert.ok(freshConfig, 'missing fresh config request');
        assert.equal((await freshConfig.body()).length, 0);
        const emptySHA = createHash('sha256').digest('base64').replaceAll('+', '-').replaceAll('/', '_');
        assert.equal(freshConfig.headers()['x-configsha256'], emptySHA);
        assert.ok(await page.locator('main a[href="/?ui=classic"]').isVisible(), 'missing blank-card setup');
        assert.equal(await page.locator('main textarea').count(), 0);
      }
      if (route === '#/graphs' && ['fresh', 'restricted'].includes(scenario)) {
        assert.ok(await page.getByText('History temporarily unavailable.', {exact: true}).isVisible());
      }
    }
    // Let a second poll run, including the busy scenario's third-poll 503.
    if (route === '#/' && manifest.id === 'template' && scenario === 'busy' && width === 1440 && colorScheme === 'light') {
      await page.waitForResponse(response => new URL(response.url()).pathname === '/api/v1/live' && response.status() === 503);
    }
    if (edit) await edit(page);
    else if (shots) {
      const file = `${manifest.id}-${scenario}-${route.slice(2).replaceAll('/', '-') || 'dashboard'}-${width}-${colorScheme}.png`;
      const image = await page.screenshot({path: join(shots, file)});
      const baseline = join(themes, manifest.id === 'template' ? '_template' : manifest.id, 'screenshots', file);
      if (existsSync(baseline) && !image.equals(readFileSync(baseline))) console.log(`Screenshot changed: ${file}`);
    }
    await Promise.all(queries);
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
}

async function boardPage(browser, origin, visit, httpCredentials) {
  const page = await browser.newPage({httpCredentials, serviceWorkers: 'block'});
  try {
    const failures = [], requests = new Set();
    inFlight.set(page, requests);
    page.on('request', request => requests.add(request));
    for (const end of ['requestfinished', 'requestfailed']) page.on(end, request => requests.delete(request));
    page.setDefaultTimeout(5000);
    page.on('pageerror', error => failures.push('uncaught page error: ' + error.stack));
    await page.route('**/*', route => {
      if (new URL(route.request().url()).origin === origin) return route.continue();
      failures.push('external request');
      return route.abort();
    });
    await page.routeWebSocket('**/*', socket => { failures.push('websocket'); socket.close(); });
    await visit(page);
    assert.deepEqual(failures, []);
  } finally {
    await page.close();
  }
}

// Exercise the browser's Digest challenge and subsequent discovery on reload.
async function boardLogin(browser, folder, password) {
  await preview(folder, 'legacy-fw', null, async origin => {
    // No credentials, even on challenge. Discovery must fall back and keep polling.
    await boardPage(browser, origin, async page => {
      await page.clock.install();
      await page.addInitScript(() => {
        new MutationObserver(() => {
          if (document.querySelector('#state')?.textContent.includes('Locked')) window.sawLocked = true;
        }).observe(document, {subtree: true, childList: true, characterData: true});
      });
      const info = page.waitForResponse(origin + '/api/v1/info');
      await page.goto(origin + '/themes/board/');
      assert.equal((await info).status(), 404);
      await page.locator('#state.live').waitFor();
      assert.equal(await page.innerText('#access'), 'Viewer · read only');
      assert.ok(await page.isVisible('#login'));
      await Promise.all([page.waitForResponse(origin + '/status?inputs&outputs'), forward(page, 6000)]);
      await page.locator('#age').filter({hasText: fresh}).waitFor();
      assert.equal(await page.textContent('#state'), 'Live');
      assert.equal(await page.evaluate(() => Boolean(window.sawLocked)), false);
      assert.ok(await page.isVisible('#dashboard'));
      await idle(page);
      assert.equal((await page.request.get(origin + '/api/v1/other')).status(), 401);
    });
    await boardPage(browser, origin, async page => {
      const configs = [];
      page.on('response', response => {
        if (response.url() === origin + '/config.txt') configs.push(response.status());
      });
      await page.goto(origin + '/themes/board/');
      await page.locator('#state.live').waitFor();
      assert.match(await page.innerText('#access'), /Viewer/);
      assert.deepEqual(configs, []);
      await Promise.all([page.waitForEvent('load'), page.click('#login')]);
      await page.locator('#state.live').waitFor();
      assert.equal(await page.innerText('#access'), 'Admin');
      assert.ok(await page.isHidden('#login'));
      assert.deepEqual(configs, [200]);
    }, {origin, username: 'admin', password});
  }, `admin:${password}`);
  console.log('C6 board: legacy Digest viewer to admin, config read after login');
}

// Force the legacy path on a blank card, then test name recovery with real
// inputs. A route cooldown must not stall stats, first paint or live polls.
async function boardRecovery(browser, folder) {
  for (const scenario of ['fresh', 'legacy-fw']) {
    await preview(folder, scenario, null, async origin => {
      await boardPage(browser, origin, async page => {
        const series = [], polls = [];
        await page.clock.install();
        if (scenario === 'fresh') {
          await page.route(origin + '/api/v1/info', route => route.fulfill({status: 404}));
        } else {
          await page.route(origin + '/query?show=series', route => route.fulfill({status: 503,
            headers: {'Retry-After': '60'}, body: 'Unavailable during recovery'}), {times: 1});
        }
        page.on('response', response => {
          if (response.url() === origin + '/query?show=series') series.push(response.status());
          if (response.url() === origin + '/status?inputs&outputs') polls.push(response.status());
        });
        await page.goto(origin + '/themes/board/');
        await page.locator('#state.live').waitFor();
        assert.deepEqual(series, [503]);
        assert.equal(await page.inputValue('#cadence'), '5');
        assert.deepEqual(await page.locator('#cadence option').evaluateAll(opts => opts.map(o => o.value)), ['5', '10']);
        if (scenario === 'fresh') {
          assert.ok(await page.getByText(/No inputs configured/).isVisible());
        } else {
          const name = page.locator('a[href="#/graphs/1"] b');
          assert.equal(await name.innerText(), 'Input 1');
          await Promise.all([page.waitForResponse(origin + '/status?inputs&outputs'), forward(page, 11000)]);
          await page.locator('#age').filter({hasText: fresh}).waitFor();
          assert.deepEqual(polls, [200, 200]);
          assert.deepEqual(series, [503]);
          await forward(page, 60000);
          await name.filter({hasText: 'Main_Phase_1'}).waitFor();
          assert.deepEqual(series, [503, 200]);
          await page.locator('#bank small').filter({hasText: 'Main_Phase_1'}).first().waitFor();
        }
      });
    });
  }
  console.log('C6 board: legacy blank card and route-local series recovery');
}

async function boardWiring(browser, folder) {
  await preview(folder, 'legacy-fw', null, async origin => {
    await boardPage(browser, origin, async page => {
      await page.clock.install();
      let attempts = 0;
      await page.route(origin + '/config.txt', async route => {
        if (++attempts === 1) return route.fulfill({status: 503,
          headers: {'Retry-After': '60'}, body: 'Unavailable during recovery'});
        const config = await (await replay(route)).json();
        config.inputs[1].role = 'grid';
        await route.fulfill({json: config});
      });
      await page.goto(origin + '/themes/board/');
      const scope = page.locator('#energy p');
      await scope.filter({hasText: 'CT sum'}).waitFor();
      await Promise.all([page.waitForResponse(origin + '/status?inputs&outputs'), forward(page, 11000)]);
      await page.locator('#age').filter({hasText: fresh}).waitFor();
      assert.equal(attempts, 1);
      await forward(page, 60000);
      await scope.filter({hasText: 'Grid mains'}).waitFor();
      assert.equal(attempts, 2);
    });
  });
  console.log('C6 board: legacy grid wiring recovered after config cooldown');
  await preview(folder, 'legacy-fw', null, async origin => {
    await boardPage(browser, origin, async page => {
      await page.clock.install();
      let attempts = 0;
      await page.route(origin + '/config.txt', route => ++attempts === 1
        ? route.fulfill({status: 503, headers: {'Retry-After': '60'}, body: 'Unavailable during recovery'})
        : route.abort('connectionreset'));
      await page.goto(origin + '/themes/board/');
      await page.locator('#state.live').waitFor();
      // A premature attempt during cooldown spends a try even without a network request.
      // Two offline reads must still reach the wire after cooldown, but never a fourth read.
      for (const [ms, count] of [[11000, 1], [60000, 2], [31000, 3], [31000, 3]]) {
        await Promise.all([page.waitForResponse(origin + '/status?inputs&outputs'), forward(page, ms)]);
        await page.locator('#age').filter({hasText: fresh}).waitFor();
        assert.equal(attempts, count, `wiring attempts after advancing ${ms} ms`);
      }
    });
  });
  console.log('C6 board: cooldown preserves both offline retries and wiring stops at three reads');
  await preview(folder, 'legacy-fw', null, async origin => {
    await boardPage(browser, origin, async page => {
      await page.clock.install();
      await page.route(origin + '/status?device&passwords', route => route.abort('connectionreset'), {times: 1});
      await page.route(origin + '/config.txt', async route => {
        const config = await (await replay(route)).json();
        config.inputs[1].role = 'grid';
        await route.fulfill({json: config});
      });
      await page.goto(origin + '/themes/board/');
      await page.locator('#state').filter({hasText: /Live|Retry/}).waitFor();
      await forward(page, 31000);
      await page.locator('#state.live').waitFor();
      assert.equal(await page.innerText('#access'), 'Admin');
      await page.locator('#energy p').filter({hasText: 'Grid mains'}).waitFor();
    });
  });
  console.log('C6 board: Admin and grid wiring recovered after dropped access request');
}

// A pad opens its own graph. A busy meter is asked again after the time it
// names, not before, and leaving the page ends the questions.
async function boardGraphs(browser, folder) {
  await preview(folder, 'mains-72', null, async origin => {
    await boardPage(browser, origin, async page => {
      const queries = [];
      await page.clock.install();
      await page.goto(origin + '/themes/board/');
      await page.locator('#state.live').waitFor();
      page.on('request', request => { if (request.url().startsWith(origin + '/query')) queries.push(new URL(request.url()).searchParams); });
      let refuse = true;
      await page.route(origin + '/query?*', route => refuse
        ? route.fulfill({status: 503, headers: {'Retry-After': '30'}, body: 'Unavailable'}) : route.continue());
      await page.click('a[href="#/graphs/5"]');
      const note = page.locator('.graphs .note');
      const advance = async ms => { await page.clock.fastForward(ms); await delay(50); };
      for (let i = 0; i < 20 && !/Trying again/.test(await note.textContent().catch(() => '')); i++) await advance(500);
      assert.match(await note.textContent(), /busy\. Trying again in 30 s/);
      refuse = false;
      const refused = queries.length;
      await advance(20000);
      assert.equal(queries.length, refused, 'asked again too early');
      for (let i = 0; i < 40 && !/kWh/.test(await page.innerText('.graphs tbody')); i++) await advance(1000);
      assert.match(await page.innerText('.graphs tbody'), /HVAC_Compresser[^]* W[^]* kWh/);
      const asked = queries.slice(refused);
      assert.ok(asked.length <= 3, `${asked.length} queries for one day`);
      assert.ok(asked.every(q => q.get('select').split(',').length <= 8 && Number(q.get('limit') || 1) <= 144));
      await page.click('nav a[href="#/setup"]');
      const left = queries.length;
      await advance(600000);
      assert.equal(queries.length, left, 'history was read for a page nobody sees');
    });
  });
  console.log('C6 board: a pad opens a bounded graph, waits out a 503 and stops when left');
}

// Another tab of this browser hears of a save at once, another browser with
// its next look at the names. A fault says what is wrong. Zero is on the axis.
async function boardOthers(browser, folder) {
  await preview(folder, 'legacy-fw', null, async origin => {
    const context = await browser.newContext({serviceWorkers: 'block'});
    try {
      const [first, second] = [await context.newPage(), await context.newPage()];
      for (const page of [first, second]) {
        page.setDefaultTimeout(10000);
        await page.goto(origin + '/themes/board/');
        await page.locator('.pad b', {hasText: 'Main_Phase_1'}).waitFor();
      }
      const button = name => first.getByRole('button', {name, exact: true});
      await first.goto(origin + '/themes/board/#/setup/device');
      const price = first.getByLabel('Price per kWh');
      await price.fill('1,250');
      await first.locator('.su-error', {hasText: 'Write a decimal point: 1.250. Or write 1250 if you mean that.'}).waitFor();
      assert.equal(await price.getAttribute('aria-invalid'), 'true');
      assert.ok(await button('Review and save').isDisabled());
      await price.fill('');
      await first.goto(origin + '/themes/board/#/setup/inputs/1');
      await first.getByLabel('Name', {exact: true}).fill('Service_L1');
      await button('Review and save').click();
      await button('Save to the meter').click();
      await first.locator('dialog h2').filter({hasText: 'Saved and verified'}).waitFor();
      // Two tabs can overlap. The preview answers that with 429, and a page then pauses for 10 s.
      await second.locator('.pad b', {hasText: 'Service_L1'}).waitFor({timeout: 25000});
      assert.equal(await second.locator('.pad b', {hasText: 'Main_Phase_1'}).count(), 0);
    } finally { await context.close(); }
    for (const outage of [false, true]) await boardPage(browser, origin, async page => {
      await page.route(origin + '/status?inputs&outputs', async route => {
        const reply = await replay(route), body = await reply.json();
        body.inputs[2].sample_fault = 2;
        await route.fulfill({response: reply, json: body});
      });
      await page.route(origin + '/query?*volts*', async route => {
        const reply = await replay(route), body = await reply.json();
        if (outage) (body.data ?? body).forEach((row, at) => { if (at % 2 && row[2] !== null) row[2] = 0; });
        await route.fulfill({response: reply, json: body});
      });
      await page.goto(origin + '/themes/board/');
      await page.locator('.pad', {hasText: 'no reference voltage'}).waitFor();
      assert.match(await page.innerText('#alerts'), /CH02 fault/);
      await page.goto(origin + '/themes/board/#/status');
      await page.locator('#page li', {hasText: 'no reference voltage'}).waitFor();
      assert.match(await page.innerText('#page'), /Older firmware/);
      await page.goto(origin + '/themes/board/#/tools');
      await page.locator('#stage a[href="/recovery#themes"]').waitFor();
      const note = async () => {
        await page.locator('.graphs .plot svg .line').first().waitFor();
        await page.locator('.graphs .note', {hasNotText: 'Reading the logs'}).waitFor();
        return page.innerText('.graphs .note');
      };
      await page.goto(origin + '/themes/board/#/graphs/0');
      assert.equal(/V axis does not start at zero/.test(await note()), !outage);
    });
  });
  await preview(folder, 'single', null, async origin => { // discovery, but no live route
    await boardPage(browser, origin, async page => {
      await page.goto(origin + '/themes/board/');
      await page.locator('#state.live').waitFor();
      assert.doesNotMatch(await page.innerText('#alerts'), /firmware/i);
    });
  });
  console.log('C6 board: a save reaches another tab, faults are named, only old firmware is called old');
}

// Uploads: seen, changed, and read the same way by the built-in UI.
async function boardUploads(browser, folder) {
  const home = '/themes/board/', page$ = '#/setup/uploaders', button = (page, name) => page.getByRole('button', {name, exact: true}), field = (page, name) => page.getByLabel(name, {exact: true});
  // Two changes of the address in a row can reach the page as one. Then it never leaves.
  const open = async (page, kind, name) => {
    await page.goto(new URL(home + page$ + '/' + kind, page.url()).href);
    await page.locator('.su-editor h3').first().getByText(name, {exact: true}).waitFor();
  };
  const stored = async page => { for (;;) { const reply = await page.request.get(new URL('/config.txt', page.url()).href); if (reply.status() !== 429) return reply.json(); await delay(50); } };
  const save = async page => {
    await button(page, 'Review and save').click();
    const text = await page.locator('dialog').innerText();
    await button(page, 'Save to the meter').click();
    await page.locator('dialog h2').filter({hasText: 'Saved and verified'}).waitFor();
    await button(page, 'Done').click();
    return text;
  };
  await preview(folder, 'legacy-fw', null, async origin => {
    await boardPage(browser, origin, async page => {
      await page.goto(origin + home);
      const row = name => page.locator('#uploads li').filter({hasText: name});
      await row('InfluxDB 1').getByText('Stopped by the meter').waitFor();
      await row('InfluxDB 2').getByText('Refused').waitFor();
      // Text of the remote server stays text.
      await row('Emoncms').getByText('<b>Invalid API key</b>').waitFor();
      await row('PVOutput').getByText('The server has a fault.').waitFor();
      for (const flag of ['InfluxDB 1: stopped by the meter', 'InfluxDB 2: refused', 'Emoncms: not sending']) assert.ok((await page.innerText('#alerts')).includes(flag), flag);
      await row('InfluxDB 1').getByRole('link').click();
      await button(page, 'Start it again').click();
      assert.match(await save(page), /Start it again/);
      assert.equal((await stored(page)).influxdb.revision, 8);
      await page.goto(origin + home);
      await row('InfluxDB 1').getByText('Sending', {exact: true}).waitFor({timeout: 25000});
    });
  }, null, 'uploaders-bad');
  await preview(folder, 'legacy-fw', null, async origin => {
    await boardPage(browser, origin, async page => {
      // Secrets are not in the page, whatever is opened, and looking changes nothing.
      const before = await (await page.request.get(origin + '/config.txt')).text();
      for (const kind of ['influxdb', 'influxdb/0', 'influxdb2', 'emoncms', 'emoncms/1', 'pvoutput', 'prometheus', 'syslog', 'proxy']) {
        await page.goto(origin + home + page$ + '/' + kind);
        await page.locator('.su-editor').waitFor();
        assert.equal(await page.locator('input[type=password]').count(), 0, kind);
        const values = await page.locator('.su input:not([type=checkbox])').evaluateAll(all => all.map(x => [x.labels?.[0]?.textContent, x.value]));
        assert.deepEqual(values.filter(([name, value]) => value === '<redacted>' && !['User name', 'Organization ID'].includes(name)), [], kind);
        assert.ok(!(await page.content()).includes('redacted'), kind);
        assert.ok(await page.getByRole('region', {name: 'Changes'}).isHidden(), kind);
      }
      assert.equal(await (await page.request.get(origin + '/config.txt')).text(), before);
      await page.goto(origin + home + page$ + '/influxdb');
      await button(page, 'Clear: Password').click();
      await page.locator('.su-error', {hasText: 'Enter the password too'}).waitFor();
      await button(page, 'Keep the old one').click();
      await page.getByText('Set, unchanged').waitFor();
      await page.getByRole('region', {name: 'Changes'}).waitFor({state: 'hidden'});
      const typed = randomUUID();
      await button(page, 'Replace: Password').click();
      await page.locator('input[type=password]').fill(typed);
      // Gone from the page once another part was open, but not from the draft.
      await open(page, 'emoncms', 'Emoncms');
      await open(page, 'influxdb', 'InfluxDB 1');
      await page.getByText('New value entered').waitFor();
      const review = await save(page);
      assert.match(review, /Password\s+replaced/);
      assert.ok(!review.includes(typed));
      assert.ok(!page.url().includes(typed) && !(await page.content()).includes(typed));
      assert.ok(!(await page.evaluate(() => JSON.stringify([{...localStorage}, {...sessionStorage}]))).includes(typed));
      const was = JSON.parse(before), next = await stored(page);
      const {pwd, revision} = next.influxdb;
      assert.deepEqual([pwd, revision], [typed, 8]);
      for (const name of ['pwd', 'revision']) next.influxdb[name] = was.influxdb[name];
      assert.deepEqual(next, was, 'something else changed');
      // PVOutput has Reload on. Any change would send the history again.
      await page.goto(origin + home + page$ + '/pvoutput');
      await field(page, 'System ID').fill('54321');
      await button(page, 'Review and save').click();
      await page.locator('dialog', {hasText: 'Reload is still on'}).waitFor();
      await button(page, 'Turn Reload off').click();
      await page.locator('dialog', {hasNotText: 'Reload is still on'}).getByText('Reload history').waitFor();
      await button(page, 'Save to the meter').click();
      await page.locator('dialog h2').filter({hasText: 'Saved and verified'}).waitFor();
      await button(page, 'Done').click();
      assert.equal('reload' in (await stored(page)).pvoutput, false);
      // A login in an address: half-typed text does not cost it, removing it is final.
      await page.goto(origin + home + page$ + '/emoncms');
      const server = field(page, 'Server address'), name = ['me', 'made-up'].join(':');
      await server.fill('http://' + name + '@emon.lan');
      await open(page, 'influxdb', 'InfluxDB 1');
      await open(page, 'emoncms', 'Emoncms');
      assert.equal(await server.inputValue(), 'http://emon.lan');
      const about = page.locator('.su-login');
      await about.getByText('It is kept.').waitFor();
      await server.press('End');
      await server.press('Backspace');
      await about.getByText('another server').waitFor();
      await server.press('n');
      await about.getByText('It is kept.').waitFor();
      await button(page, 'Remove the login').click();
      await about.waitFor({state: 'hidden'});
      await server.fill('');
      await server.fill('http://emon.lan');
      assert.ok(await about.isHidden());
      await button(page, 'Undo changes here').click();
      // A new tag is ready to be typed.
      await page.goto(origin + home + page$ + '/influxdb');
      await button(page, 'Add a tag').click();
      assert.equal(await page.evaluate(() => document.activeElement.getAttribute('aria-label')), 'Tag 2, key');
      await button(page, 'Undo changes here').click();
      // Prometheus and syslog.
      await page.goto(origin + home + page$ + '/prometheus');
      assert.equal(await field(page, 'Address').inputValue(), origin + '/metrics');
      await page.getByRole('radio', {name: /^Open for anyone/}).check();
      await page.goto(origin + home + page$ + '/syslog');
      await page.getByRole('checkbox').check();
      await field(page, 'Address').fill('192.0.2.40');
      assert.match(await save(page), /Anyone who reaches the meter/);
      const after = await stored(page);
      assert.deepEqual([after.metrics, after.syslog], ['open', {host: '192.0.2.40', port: 514}]);
    });
  }, null, 'uploaders');

  // What Prometheus needs follows the Passwords page at once.
  const phrase = randomUUID();
  await preview(folder, 'mains-72', null, async origin => {
    await boardPage(browser, origin, async page => {
      await page.goto(origin + '/recovery/login?to=' + home);
      await open(page, 'prometheus', 'Prometheus');
      await page.locator('.su-editor').getByText('No login needed at the moment').waitFor();
      page.on('dialog', dialog => dialog.accept());
      await page.getByRole('link', {name: 'Open Passwords'}).click();
      await page.getByLabel('Current admin password').fill(phrase);
      await page.locator('.su-access input[type=radio][value=login]').check();
      await button(page, 'Save who may read').click();
      await page.getByText('Now reading works like this').waitFor();
      await open(page, 'prometheus', 'Prometheus');
      await page.locator('.su-editor').getByText('Prometheus needs the metrics token').waitFor();
    }, {username: 'admin', ['pass' + 'word']: phrase});
  }, 'admin:' + phrase, 'uploaders');

  // ---- The same four uploaders, made here and in the built-in UI ----

  const hex = n => createHash('sha512').update('made up').digest('hex').slice(0, n), sample = createHash('sha512').update('x').digest('hex').slice(0, 86) + '==';
  const parts = config => Object.fromEntries(['influxdb', 'influxdb2', 'emoncms', 'pvoutput'].map(kind => [kind, config[kind]]));
  let ours;
  await preview(folder, 'single', null, async origin => {
    await boardPage(browser, origin, async page => {
      page.on('dialog', dialog => dialog.accept());
      const add = async (kind, name) => { await page.goto(origin + home + page$ + '/' + kind); await button(page, 'Add ' + name).click(); };
      const value = async (kind, name, input) => {
        await button(page, 'Add a value').click();
        const box = field(page, 'Name');
        if (kind === 'pvoutput') await box.selectOption(name); else await box.fill(name);
        await page.getByRole('button', {name: new RegExp('^@' + input + '\\b')}).click();
        await page.getByRole('link', {name: 'Done'}).click();
      };
      await add('influxdb', 'InfluxDB 1');
      assert.ok(await button(page, 'Review and save').isDisabled());
      await field(page, 'Server address').fill('http://192.0.2.20:8086');
      await field(page, 'User name').fill('meter');
      await field(page, 'Password').fill('pass1');
      await field(page, 'Start date').fill('2026-07-15');
      await button(page, 'Add a tag').click();
      await page.getByLabel('Tag 1, key').fill('device');
      await page.getByLabel('Tag 1, value').fill('$device');
      await value('influxdb', 'Main', 1);
      await add('influxdb2', 'InfluxDB 2');
      await field(page, 'Server address').fill('http://192.0.2.21:8086');
      await field(page, 'Organization ID').fill(hex(16));
      await field(page, 'Token').fill(sample);
      await value('influxdb2', 'Main', 1);
      await add('emoncms', 'Emoncms');
      await field(page, 'API key').fill(hex(32));
      await add('pvoutput', 'PVOutput');
      await field(page, 'API key').fill(hex(40));
      await field(page, 'System ID').fill('12345');
      await field(page, 'Start date').fill('2026-07-15');
      await value('pvoutput', 'consumption', 1);
      await save(page);
      ours = await stored(page);
    });
  });
  const sd = resolve(themes, '../SD'), kinds = {'.js': 'application/javascript', '.css': 'text/css', '.htm': 'text/html'};
  let inner;
  const front = createServer(async (request, response) => { // the built-in UI from SD/, everything else from the preview
    const path = new URL(request.url, 'http://x').pathname, file = join(sd, path === '/' ? 'index.htm' : path);
    if (request.method === 'GET' && !path.includes('..') && !path.endsWith('.txt') && existsSync(file)) { response.setHeader('Content-Type', kinds[/\.\w+$/.exec(file)?.[0]] ?? 'text/plain'); return response.end(readFileSync(file)); }
    const body = [];
    for await (const chunk of request) body.push(chunk);
    const headers = Object.fromEntries(['content-type', 'x-configsha256', 'x-iotawatt-request'].filter(name => request.headers[name]).map(name => [name, request.headers[name]]));
    let reply;
    do { if (reply) await delay(30); reply = await fetch(inner + request.url, {method: request.method, headers, body: body.length ? Buffer.concat(body) : undefined}); } while (reply.status === 429);
    response.statusCode = reply.status;
    for (const name of ['content-type', 'x-configsha256']) if (reply.headers.get(name)) response.setHeader(name, reply.headers.get(name));
    response.end(Buffer.from(await reply.arrayBuffer()));
  });
  front.listen(0, '127.0.0.1');
  await once(front, 'listening');
  const outer = `http://127.0.0.1:${front.address().port}`;
  try {
    await preview(folder, 'single', null, async origin => {
      inner = origin;
      const context = await browser.newContext({serviceWorkers: 'block'}), page = await context.newPage();
      page.setDefaultTimeout(10000);
      try {
        const load = async () => { await page.goto(outer + '/?ui=classic'); await page.waitForFunction(() => typeof config === 'object' && config?.device?.name === 'single' && config.inputs?.[1]); await delay(500); };
        const edit = async kind => { await page.evaluate(() => buildWebServer()); await page.selectOption('#serverType', kind); };
        const done = async () => {
          const reply = page.waitForResponse(r => r.url().endsWith('/edit') && r.request().method() === 'POST');
          await page.click('#serverSave');
          assert.equal((await reply).status(), 200);
          await delay(500); // it draws its start page again
        };
        const value = async (name, select) => {
          await page.locator('#serverOutputs button', {hasText: 'add'}).click();
          if (select) await page.selectOption('#calcName', name); else { await page.fill('#calcName', name); await page.locator('#calcName').blur(); }
          await page.evaluate(() => keyInput([...document.querySelectorAll('.calcInputDropdown-content p')].find(p => p.value === '@1')));
          await page.click('#calcSave');
        };
        await load();
        await edit('InfluxDB_v1');
        await page.fill('#serverURL', 'http://192.0.2.20:8086');
        await page.fill('#serverUser', 'meter');
        await page.fill('#serverPwd', 'pass1');
        await page.fill('#serverBegd', '2026-07-15');
        await page.locator('#influxTagSet button').click();
        await page.fill('#influxTagKey', 'device');
        await page.fill('#influxTagValue', '$device');
        await page.click('#influxTagSave');
        await value('Main');
        await done();
        await edit('influxDB_v2');
        await page.fill('#serverURL', 'http://192.0.2.21:8086');
        await page.fill('#serverOrgID', hex(16));
        await page.fill('#serverAuthToken', sample);
        await value('Main');
        await done();
        await edit('Emoncms');
        await page.fill('#serverKey', hex(32));
        await page.locator('#serverKey').blur();
        await done();
        await edit('PVoutput');
        await page.fill('#apiKey', hex(40));
        await page.fill('#systemId', '12345');
        await page.fill('#serverBegd', '2026-07-15');
        await value('consumption', true);
        await done();
        const theirs = parts(await (await page.request.get(outer + '/config.txt')).json());
        // What the firmware does not read: empty names, and a unit "" that means Watts.
        const same = (a, extra) => { a = structuredClone(a); for (const name of extra) { assert.equal(a[name], ''); delete a[name]; } a.outputs.forEach(o => { o.units ||= 'Watts'; }); return a; };
        assert.deepEqual(same(theirs.influxdb, []), ours.influxdb);
        assert.deepEqual(same(theirs.influxdb2, ['token']), ours.influxdb2);
        assert.deepEqual(same(theirs.emoncms, ['user', 'pwd']), ours.emoncms);
        assert.deepEqual(same(theirs.pvoutput, []), ours.pvoutput);
        // The built-in UI opens and saves ours without a loss.
        const {headers} = await fetch(origin + '/config.txt').then(async r => (await r.text(), r)), form = new FormData();
        form.append('file', new Blob([JSON.stringify(ours)]), '/config+1.txt');
        assert.equal((await fetch(origin + '/edit', {method: 'POST', body: form, headers: {'X-IotaWatt-Request': '1', 'X-configSHA256': headers.get('X-configSHA256')}})).status, 200);
        await load();
        for (const kind of ['InfluxDB_v1', 'influxDB_v2', 'Emoncms', 'PVoutput']) { await edit(kind); await done(); }
        const again = parts(await (await page.request.get(outer + '/config.txt')).json());
        for (const [kind, section] of Object.entries(again)) assert.deepEqual(section, {...ours[kind], revision: 1}, kind);
      } finally { await context.close(); }
      // And here nothing is wrong with what it wrote.
      await boardPage(browser, origin, async page => {
        for (const kind of ['influxdb', 'influxdb2', 'emoncms', 'pvoutput']) {
          await page.goto(origin + home + page$ + '/' + kind);
          await page.locator('.su-editor h3').first().waitFor();
          assert.equal(await page.locator('.su [aria-invalid=true]').count(), 0, kind);
          assert.ok(await page.getByRole('region', {name: 'Changes'}).isHidden(), kind);
        }
        assert.equal(await field(page, 'Start date').inputValue(), '2026-07-15');
      });
    });
  } finally { front.close(); front.closeAllConnections(); }
  console.log('C7 board: uploads are seen, changed without showing a secret, and equal to those of the built-in UI');
}

// Status: what needs someone, with what to do. Only an admin sees names and addresses.
async function boardStatus(browser, folder) {
  await preview(folder, 'legacy-fw', null, async origin => {
    await boardPage(browser, origin, async page => {
      const asked = [];
      page.on('request', request => { const url = new URL(request.url()); if (/^\/status$/.test(url.pathname) && !url.search.includes('outputs') && !url.search.includes('uploaders')) asked.push(url.search); });
      await page.clock.install();
      await page.goto(origin + '/themes/board/');
      await page.locator('#state.live').waitFor();
      // Calm at first: a clamp is not called reversed after one reading.
      const alerts = page.locator('#alerts a');
      assert.deepEqual(await alerts.allInnerTexts(), ['Wi-Fi weak', 'Clock battery low', 'Unsigned updates allowed', 'No admin password']);
      for (let i = 0; i < 5; i++) {
        await Promise.all([page.waitForResponse(origin + '/status?inputs&outputs'), forward(page, 31000)]);
        await page.locator('#age').filter({hasText: fresh}).waitFor();
      }
      await alerts.filter({hasText: 'CH03 may be reversed'}).waitFor();
      assert.equal(await page.locator('.pad.turned').count(), 1);
      assert.deepEqual(asked.filter(search => search.includes('stats')).length, 1, 'statistics again within five minutes');
      await alerts.first().click();
      const item = name => page.locator('#page li').filter({hasText: name});
      await page.locator('#alerts').waitFor({state: 'hidden'});
      assert.equal(await item('CH03 may be reversed').getByRole('link').getAttribute('href'), '#/setup/inputs/3');
      assert.equal(await item('Unsigned updates allowed').getByRole('link').getAttribute('href'), '/recovery');
      assert.equal(await item('No admin password').getByRole('link').getAttribute('href'), '#/setup/passwords');
      const text = await page.innerText('.status');
      for (const part of ['HomeNet', '192.0.2.72', '02:00:5E:00:00:72', 'Samples per AC cycle', 'to now']) assert.ok(text.includes(part), part);
      // A selection survives new readings.
      await page.locator('.status dd', {hasText: '192.0.2.72'}).evaluate(node => getSelection().selectAllChildren(node));
      await Promise.all([page.waitForResponse(origin + '/status?inputs&outputs'), forward(page, 6000)]);
      await page.locator('#age').filter({hasText: fresh}).waitFor();
      assert.equal(await page.evaluate(() => String(getSelection())), '192.0.2.72');
      assert.match(await page.innerText('footer'), /© 2017–2021 IoTaWatt, Inc\..*GPL-3\.0, no warranty\. Not affiliated/);
      await Promise.all([page.waitForResponse(origin + '/status?stats'), forward(page, 301000)]);
    });
  }, null, 'attention');
  const phrase = randomUUID();
  await preview(folder, 'legacy-fw', null, async origin => {
    await boardPage(browser, origin, async page => {
      await page.goto(origin + '/themes/board/#/status');
      await page.locator('.status').waitFor();
      const text = await page.innerText('main');
      for (const part of ['HomeNet', '192.0.2.72', '02:00:5E', 'password', 'reversed']) assert.ok(!text.includes(part), part);
      assert.match(text, /Only an admin sees/);
    });
  }, `admin:${phrase}`);
  console.log('C6 board: Status names what needs someone, and keeps the network to admins');
}

function verifyMarkers(config, overlay) {
  if (overlay === null) return;
  if (typeof overlay !== 'object') {
    assert.ok(config === overlay, 'C7: missing config sentinel');
    return;
  }
  for (const [field, value] of Object.entries(overlay)) verifyMarkers(config?.[field], value);
}

async function roundTrip(browser, folder, manifest) {
  if (manifest.id !== 'template') return setupTrip(browser, folder, manifest);
  const temp = mkdtempSync(join(tmpdir(), 'roundtrip-'));
  const record = join(temp, 'writes.jsonl');
  try {
    await preview(folder, 'mains-72', record, async origin => {
      // The starter's raw JSON editor is also its only output editor. Save
      // twice from separate loads; do not replace a UI save with a test POST.
      const route = manifest.routes.find(path => path.startsWith('#/setup/inputs'));
      assert.ok(route, 'provide a C7 editor adapter for this setup theme');
      let expectedConfig;
      for (const attempt of [1, 2]) {
        await visit(browser, origin, 'mains-72', manifest, route, 1440, 'light', async page => {
          await page.locator('summary').filter({hasText: 'Raw configuration'}).click();
          const raw = page.getByLabel('JSON', {exact: true});
          const stored = await page.request.get(origin + '/config.txt');
          const initial = await stored.json();
          assert.ok(isDeepStrictEqual(JSON.parse(await raw.inputValue()), initial), 'editor lost config fields');
          if (attempt === 1) {
            expectedConfig = structuredClone(initial);
            expectedConfig.inputs[1].name = 'Renamed_CT';
            // Simulate an old editor omitting unknown fields from its draft.
            await raw.fill(JSON.stringify(expectedConfig, (name, value) => name === 'future' ? undefined : value));
          } else {
            assert.ok(isDeepStrictEqual(initial, expectedConfig), 'incorrect read-back');
            assert.ok(initial.outputs[0].script);
            await raw.evaluate((element, script) => {
              const index = element.value.indexOf(JSON.stringify(script));
              if (index < 0) throw new Error('output script not found');
              element.focus();
              element.setSelectionRange(index, index + JSON.stringify(script).length);
            }, initial.outputs[0].script);
          }
          page.once('dialog', dialog => dialog.accept());
          await page.getByRole('button', {name: 'Save configuration'}).click();
          await page.getByText('Saved and verified.', {exact: true}).waitFor();
          const writes = read(record).trim().split('\n').map(JSON.parse);
          assert.equal(writes.length, attempt);
          const saved = writes.at(-1);
          assert.equal(saved.target, '/config+1.txt');
          assert.ok(saved.headers['X-configSHA256'] &&
            saved.headers['X-configSHA256'] === stored.headers()['x-configsha256'], 'missing or stale precondition');
          verifyMarkers(saved.body, load(join(themes, '_fixtures/config-sentinels.json')));
          assert.ok(saved.body.outputs.every((o, i) => o.script === initial.outputs[i].script), 'VO script changed');
          assert.ok(isDeepStrictEqual(saved.body, expectedConfig), 'C7: lost sentinel or changed unrelated field');
        });
      }
    });
    console.log(`C7 ${manifest.id}: renamed input 1 and saved unchanged outputs`);
  } finally {
    rmSync(temp, {recursive: true, force: true});
  }
}

// The shared Setup pages, in whichever theme ships them. Real edits only: every
// write comes from a button. The meter's file has to match key by key.
async function setupTrip(browser, folder, manifest) {
  const temp = mkdtempSync(join(tmpdir(), 'setup-')), record = join(temp, 'writes.jsonl');
  const home = `/themes/${manifest.id}/`;
  const button = (page, name) => page.getByRole('button', {name, exact: true});
  const ending = (page, title) => page.locator('dialog h2').filter({hasText: title}).waitFor();
  // A changed address is not a drawn page yet. Wait, or the next step would
  // edit what the previous address showed.
  const open = async (page, origin, route, title) => {
    await page.goto(origin + home + route);
    await page.locator('.su h3').filter({hasText: title}).first().waitFor();
  };
  const save = async (page, title = 'Saved and verified') => {
    await button(page, 'Review and save').click();
    await button(page, 'Save to the meter').click();
    await ending(page, title);
  };
  try {
    await preview(folder, 'mains-72', record, async origin => {
      // The preview refuses overlapping requests with 429. The meter queues them.
      const outside = async send => {
        for (;;) {
          const reply = await send();
          if (reply.status() !== 429) return reply;
          await delay(50);
        }
      };
      const stored = async page => (await outside(() => page.request.get(origin + '/config.txt'))).text();
      const writes = () => existsSync(record) ? read(record).trim().split('\n').filter(Boolean).map(JSON.parse).filter(w => w.target === '/config+1.txt') : [];
      let want;
      await boardPage(browser, origin, async page => {
        page.on('dialog', dialog => dialog.accept());
        const before = await stored(page), start = JSON.parse(before);
        want = structuredClone(start);
        await open(page, origin, '#/setup/inputs/1', start.inputs[1].name);
        // Opening pages and changing something back writes nothing.
        const name = page.getByLabel('Name', {exact: true});
        await name.fill('Renamed_CT');
        await name.fill(start.inputs[1].name);
        await page.getByLabel(/^Reverse/).check();
        await page.getByLabel(/^Reverse/).uncheck();
        await page.getByRole('region', {name: 'Changes'}).waitFor({state: 'hidden'});
        // An input: rename, options and a phase.
        await name.fill('Renamed_CT');
        await page.getByLabel(/^Allow negative/).check();
        await open(page, origin, '#/setup/inputs/6', start.inputs[6].name);
        await page.getByLabel('Phase it measures', {exact: true}).selectOption('B');
        await button(page, 'Use a 180° shift').click();
        Object.assign(want.inputs[1], {name: 'Renamed_CT', signed: true});
        Object.assign(want.inputs[6], {phase_tag: 'B', vphase: 180});
        // Outputs: order, one calculation by keyboard and keypad, one new.
        await open(page, origin, '#/setup/outputs/7', start.outputs[7].name);
        await page.getByRole('textbox', {name: 'Calculation'}).click();
        await page.keyboard.type('*0.5>0');
        want.outputs[7].script += '*#0.5>#0';
        await button(page, `Move ${want.outputs[0].name} down`).click();
        want.outputs.splice(0, 2, want.outputs[1], want.outputs[0]);
        await button(page, 'Add an output').click();
        await name.fill('Rack_and_L3');
        await page.getByRole('button', {name: /^@3/}).click();
        await page.getByRole('button', {name: /^@6/}).click();
        want.outputs.push({name: 'Rack_and_L3', units: 'Watts', script: '@3+@6'});
        // The device.
        await open(page, origin, '#/setup/device', 'Electrical service');
        await page.getByLabel('Time zone', {exact: true}).selectOption('America/Phoenix');
        want.device.tz = 'America/Phoenix';
        want.timezone = -7;
        delete want.dstrule;
        await button(page, 'Review and save').click();
        await page.locator('dialog').getByText(/sensor.main_phase_1 and sensor.main_phase_1_wh keep working/).waitFor();
        await button(page, 'Save to the meter').click();
        await ending(page, 'Saved and verified');
        const [write, ...more] = writes();
        assert.deepEqual(more, []);
        assert.ok(write.headers['X-configSHA256'], 'C7: missing precondition');
        assert.deepEqual(write.body, want, 'C7: a key was lost or an unrelated field changed');
        // The markers go by position, so undo the move first.
        const [second, first, ...rest] = write.body.outputs;
        verifyMarkers({...write.body, outputs: [first, second, ...rest]}, load(join(themes, '_fixtures/config-sentinels.json')));
        assert.deepEqual(write.body.outputs.slice(0, 7).map(o => o.script), [1, 0, 2, 3, 4, 5, 6].map(i => start.outputs[i].script), 'VO script changed');
        assert.deepEqual(JSON.parse(await stored(page)), want);
        await button(page, 'Done').click();
        await page.getByRole('region', {name: 'Changes'}).waitFor({state: 'hidden'});
        // No credential and no configuration in the page or the browser.
        assert.ok(!(await page.content()).includes('iotawatt_tn'), 'uploader settings in the page');
        const kept = await page.evaluate(() => JSON.stringify([{...localStorage}, {...sessionStorage}]));
        assert.ok(!/iotawatt_tn|script|influx|burden/.test(kept), 'configuration in browser storage');
      });
      // Someone else saves while the editor is open.
      await boardPage(browser, origin, async page => {
        page.on('dialog', dialog => dialog.accept());
        await page.goto(origin + home + '#/setup/inputs/1');
        await page.getByLabel('Name', {exact: true}).fill('Mine');
        const reply = await outside(() => page.request.get(origin + '/config.txt')), theirs = await reply.json();
        theirs.inputs[1].name = 'Theirs';
        await outside(() => page.request.post(origin + '/edit', {headers: {'X-IotaWatt-Request': '1', 'X-configSHA256': reply.headers()['x-configsha256']},
          multipart: {file: {name: '/config+1.txt', mimeType: 'text/plain', buffer: Buffer.from(JSON.stringify(theirs))}}}));
        const count = writes().length;
        await save(page, 'Someone else changed the configuration');
        assert.equal(writes().length, count);
        await button(page, 'Load what the meter has now').click();
        await page.waitForFunction(() => document.querySelector('.su-head h3')?.textContent === 'Theirs');
      });
      // The upload arrives but its answer does not, and the meter goes quiet.
      await boardPage(browser, origin, async page => {
        page.on('dialog', dialog => dialog.accept());
        await page.goto(origin + home + '#/setup/inputs/1');
        await page.getByLabel('Name', {exact: true}).fill('Lost_answer');
        let quiet = false;
        await page.route(origin + '/config.txt', route => quiet ? route.abort('connectionreset') : route.continue());
        await page.route(origin + '/edit', async route => {
          await replay(route);
          if (!route.request().postData()?.includes('config+1')) return route.fulfill({body: 'OK'});
          quiet = true;
          await route.abort('connectionreset');
        });
        const count = writes().length;
        page.setDefaultTimeout(30000);
        await button(page, 'Review and save').click();
        await button(page, 'Save to the meter').click();
        // Leave while it runs, come back before and after the outcome.
        const leave = async () => { await page.goto(origin + home + '#/'); await page.locator('.su').waitFor({state: 'detached'}); };
        await leave();
        await page.goto(origin + home + '#/setup/inputs/1');
        await ending(page, 'Saving');
        await leave();
        await delay(15000); // longer than the page keeps asking
        await page.goto(origin + home + '#/setup/inputs/1');
        await ending(page, 'The meter does not answer');
        await button(page, 'Close').click();
        assert.equal(await button(page, 'Review and save').count(), 0);
        await leave();
        await page.goto(origin + home + '#/setup/inputs/1');
        await button(page, 'Check the last save').click();
        quiet = false;
        await button(page, 'Check again').click();
        await ending(page, 'Saved and verified');
        assert.equal(writes().length, count + 1, 'an uncertain upload was repeated');
        assert.equal(JSON.parse(await stored(page)).inputs[1].name, 'Lost_answer');
      });
    });
    // Today's firmware does not say that its configuration changed. The other
    // pages must drop the old names anyway, also from what they ask the log.
    if (manifest.id === 'board') await preview(folder, 'legacy-fw', null, async origin => {
      await boardPage(browser, origin, async page => {
        const asked = [];
        const config = await (await page.request.get(origin + '/config.txt')).text();
        page.on('request', request => { if (request.url().includes('/query?select')) asked.push(decodeURIComponent(request.url())); });
        await page.goto(origin + home);
        await page.locator('.pad b', {hasText: 'Main_Phase_1'}).waitFor();
        await page.goto(origin + home + '#/setup/inputs/1');
        await page.getByLabel('Name', {exact: true}).fill('Service_L1');
        await page.getByLabel('Role', {exact: true}).selectOption('grid');
        await save(page);
        await button(page, 'Done').click();
        const before = asked.length;
        await page.goto(origin + home + '#/');
        await page.locator('.pad b', {hasText: 'Service_L1'}).waitFor();
        await page.locator('#chip small', {hasText: 'Grid mains'}).waitFor();
        for (let i = 0; i < 40 && !asked.slice(before).some(q => q.includes('Service_L1.wh')); i++) await delay(250);
        await page.goto(origin + home + '#/graphs/1');
        await page.locator('.graphs tbody', {hasText: 'Service_L1'}).waitFor();
        assert.ok(asked.slice(before).some(q => q.includes('Service_L1.wh')), 'no history under the new name');
        assert.deepEqual(asked.slice(before).filter(q => q.includes('Main_Phase_1')), [], 'asked the log for the old name');
        assert.equal(await page.getByText('Main_Phase_1', {exact: true}).count(), 0);
        // A new input and output need a place on the board before they are
        // drawn, whoever asks for readings first: the poll, Setup or Graphs.
        const broken = [];
        page.on('pageerror', error => broken.push(error.message));
        const free = [...Array(15).keys()].filter(ch => !JSON.parse(config).inputs[ch]);
        for (const [i, next] of ['#/graphs', '#/'].entries()) {
          await page.goto(origin + home + '#/setup/inputs/' + free[i]);
          await button(page, 'Add a CT').click();
          await page.getByLabel('Name', {exact: true}).fill('Extra_' + i);
          await page.getByLabel('Turns', {exact: true}).fill('2000');
          await page.goto(origin + home + '#/setup/outputs');
          await button(page, 'Add an output').click();
          await page.getByLabel('Name', {exact: true}).fill('More_' + i);
          await page.getByLabel('Script as stored').fill('@1*#2');
          await button(page, 'Review and save').click();
          // Leave in the same moment in which the save ends.
          await page.evaluate(next => new MutationObserver((_, watch) => {
            if (!/Saved and verified/.test(document.querySelector('dialog h2')?.textContent)) return;
            watch.disconnect();
            location.hash = next;
            if (next !== '#/') setTimeout(() => { location.hash = '#/'; }, 30);
          }).observe(document.querySelector('dialog'), {subtree: true, childList: true}), next);
          await button(page, 'Save to the meter').click();
          await page.locator('.pad b', {hasText: 'Extra_' + i}).waitFor();
          await page.locator('#outputs', {hasText: 'More_' + i}).waitFor();
          assert.equal(await page.locator('#state').textContent(), 'Live');
          await page.goto(origin + home + '#/graphs');
          await page.locator('.graphs', {hasText: 'Extra_' + i}).waitFor();
          await page.goto(origin + home + '#/');
        }
        assert.deepEqual(broken, []);
      });
    });
    if (manifest.id === 'board') for (const trip of [deviceTrip, measureTrip]) await trip(browser, {preview, boardPage, folder, home});
    // A viewer sees readings, is never asked to log in and has nothing to save with.
    await preview(folder, 'mains-72', null, async origin => {
      await boardPage(browser, origin, async page => {
        const denied = [];
        page.on('response', reply => { if (reply.status() === 401) denied.push(reply.url()); });
        for (const route of ['#/setup/inputs/1', '#/setup/outputs/0', '#/setup/device']) {
          await page.goto(origin + home + route);
          await page.getByText('View only').waitFor();
          assert.equal(await page.locator('.su input, .su select').count(), 0);
        }
        assert.equal(await button(page, 'Review and save').count(), 0);
        assert.deepEqual(denied, []);
      });
    }, 'admin:' + randomUUID());
    console.log(`C7 ${manifest.id}: edits, conflict, lost answer and viewer through the Setup pages`);
  } finally {
    rmSync(temp, {recursive: true, force: true});
  }
}

const browser = await chromium.launch({executablePath: process.env.CHROMIUM_PATH});
try {
  // node smoke.mjs setup [theme]: only the Setup editors of one theme.
  if (process.argv[2] === 'setup') {
    const folder = join(themes, process.argv[3] ?? 'board');
    await setupTrip(browser, folder, load(join(folder, 'theme.json')));
  } else if (process.argv[2] === 'access') await access(browser, preview, join(themes, 'board'));
  else if (process.argv[2] === 'integrators') await integrators(browser, preview, join(themes, 'board'));
  else if (process.argv[2] === 'firmware') {
    await firmwareTrip(browser, preview, join(themes, 'board'), boardPage);
  } else if (process.argv[2] === 'tools') { // the Tools pages alone
    await toolsTrip(browser, preview, join(themes, 'board'), boardPage);
  } else await recovery(browser, preview, themes, shots, process.argv[3]);
  // node smoke.mjs recovery [group]: skip the slower theme matrix.
  const folders = process.argv[2] ? [] : readdirSync(themes).map(name => join(themes, name)).filter(p => existsSync(join(p, 'theme.json')));
  assert.ok(folders.length || process.argv[2]);
  for (const folder of folders) {
    const manifest = load(join(folder, 'theme.json'));
    if (manifest.id === 'board') {
      await boardLogin(browser, folder, randomUUID());
      await boardRecovery(browser, folder);
      await boardWiring(browser, folder);
      await boardGraphs(browser, folder);
      await boardOthers(browser, folder);
      await boardUploads(browser, folder);
      await access(browser, preview, folder);
      await boardStatus(browser, folder);
      await toolsTrip(browser, preview, folder, boardPage);
      await integrators(browser, preview, folder);
      await firmwareTrip(browser, preview, folder, boardPage);
    }
    if (manifest.features.some(f => f.startsWith('setup.'))) await roundTrip(browser, folder, manifest);
    for (const scenario of scenarios) {
      await preview(folder, scenario, null, async origin => {
        for (const width of [1440, 390]) for (const mode of ['light', 'dark']) {
          for (const route of manifest.routes) {
            try { await visit(browser, origin, scenario, manifest, route, width, mode); }
            catch (error) { throw new Error(`${manifest.id} ${scenario} ${width} ${mode} ${route}`, {cause: error}); }
          }
        }
      });
      console.log(`C6 ${manifest.id} ${scenario}: ${manifest.routes.length} routes × 2 widths × 2 schemes`);
    }
  }
} finally {
  await browser.close();
}
