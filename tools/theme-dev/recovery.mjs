// Recovery and its client library in a real browser, against the fixture server.
import assert from 'node:assert/strict';
import {createHash, randomUUID} from 'node:crypto';
import {readFileSync, readdirSync, mkdtempSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {deflateRawSync} from 'node:zlib';
import {replay} from './replay.mjs';

const sha256 = data => createHash('sha256').update(data).digest('hex');
const note = (page, text) => page.locator('#note').filter({hasText: text}).waitFor().catch(async error => {
  throw new Error(`expected "${text}", read "${await page.innerText('#note')}"`, {cause: error});
});
const setSHA = async (origin, page) => (await page.request.get(origin + '/config.txt')).headers()['x-configsha256'];
const put = (origin, page, name, buffer, headers = {}) => page.request.post(origin + '/edit', {
  headers: {'X-IotaWatt-Request': '1', ...headers}, multipart: {file: {name, mimeType: 'text/plain', buffer: Buffer.from(buffer)}}});

const removal = request => /^(?:DELETE|POST \/api\/v1\/remove)/.test(request);

// The page may only talk to the documented routes. Anything else, above all a
// page asset that a card could supply, fails.
const routes = /^\/(?:recovery(?:\/login)?|login|api\/v1\/(?:info|remove)|status|list|edit|config\.txt|command|update\/(?:mode|upload)|iotawatt\/iotamsgs\.txt)$/;
async function open(browser, origin, visit, {path = '/recovery', any = false, settle = true, ...options} = {}) {
  const context = await browser.newContext({serviceWorkers: 'block', ...options});
  try {
    const page = await context.newPage();
    const failures = [], requests = [], asked = [], answer = {accept: true};
    page.setDefaultTimeout(15000);
    page.on('pageerror', error => failures.push(`page error: ${error.message}`));
    // Failed statuses are expected below. A blocked script, style or fetch isn't.
    page.on('console', msg => { if (msg.type() === 'error' && !/^Failed to load resource/.test(msg.text())) failures.push(msg.text()); });
    page.on('dialog', dialog => { asked.push(dialog.message()); return dialog[answer.accept ? 'accept' : 'dismiss']().catch(() => {}); });
    page.on('request', request => {
      const url = new URL(request.url());
      if (url.protocol === 'data:' || url.protocol === 'blob:') return;
      requests.push(`${request.method()} ${url.pathname}${url.search}`);
      const stored = /^\/(?:themes|backup)\//.test(url.pathname) && url.search === '?download=true';
      if (url.origin !== origin || (!any && !routes.test(url.pathname) && !stored)) failures.push(`request ${url.pathname}`);
      if (/^(?:POST|DELETE)$/.test(request.method()) && request.headers()['x-iotawatt-request'] !== '1') failures.push('unconfirmed write');
    });
    if (typeof settle === 'function') await settle(page); // routes for the start-up reads
    const reply = await page.goto(origin + path);
    if (path === '/recovery' && settle === true) {
      assert.equal(reply.request().redirectedFrom(), null);
      await page.locator('#health dt').first().waitFor();
      await page.waitForLoadState('networkidle');
    }
    await visit(page, {requests, asked, answer, reply});
    assert.deepEqual(failures, []);
  } finally { await context.close(); }
}

// Every named control, once. Labels, ids and focus must work without a mouse.
async function semantics(page) {
  const problems = await page.evaluate(() => {
    const out = [], ids = new Set(), names = new Set();
    for (const node of document.querySelectorAll('[id]')) ids.has(node.id) ? out.push('duplicate id ' + node.id) : ids.add(node.id);
    for (const node of document.querySelectorAll('button, a, input, select, textarea')) {
      if (!node.checkVisibility()) continue;
      const name = node.getAttribute('aria-label') ?? (node.labels?.length ? node.labels[0].innerText : node.innerText);
      if (!name?.trim()) out.push('unnamed ' + node.outerHTML);
      if (node.tagName === 'BUTTON' && names.has(name)) out.push('repeated button ' + name);
      if (node.tagName === 'BUTTON') names.add(name);
      if (node.innerText && node.getAttribute('aria-label') && !name.startsWith(node.innerText)) out.push('label hides text ' + name);
    }
    for (const node of document.querySelectorAll('[aria-labelledby]')) {
      if (!document.getElementById(node.getAttribute('aria-labelledby'))) out.push('broken aria-labelledby');
    }
    if (document.documentElement.lang !== 'en' || document.querySelectorAll('h1').length !== 1) out.push('document outline');
    if (document.querySelector('#note').getAttribute('role') !== 'status') out.push('no live region');
    if (document.documentElement.scrollWidth > innerWidth) out.push(`overflow ${document.documentElement.scrollWidth}`);
    return out;
  });
  assert.deepEqual(problems, []);
}

const luminance = rgb => rgb.map(v => v / 255).map(v => v <= .03928 ? v / 12.92 : ((v + .055) / 1.055) ** 2.4)
  .reduce((sum, v, i) => sum + v * [.2126, .7152, .0722][i], 0);
async function contrast(page) {
  const pairs = await page.evaluate(() => [['body', 'body'], ['a', 'body'], ['button', 'button'], ['#why', '#why'], ['#note', '#note']].map(([ink, paper]) =>
    [getComputedStyle(document.querySelector(ink)).color, getComputedStyle(document.querySelector(paper)).backgroundColor]
      .map(c => c.match(/[\d.]+/g).slice(0, 3).map(Number))));
  for (const [ink, paper] of pairs) {
    const [a, b] = [luminance(ink), luminance(paper)].sort((x, y) => y - x);
    assert.ok((a + .05) / (b + .05) >= 4.5, `contrast ${ink} on ${paper}`);
  }
}

async function states(browser, preview, theme, shots) {
  for (const [scenario, fault, look] of [
    ['no-sd', null, async page => {
      assert.ok(await page.isHidden('#repairs'));
      assert.match(await page.innerText('#why'), /SD card is missing/);
      assert.match(await page.innerText('#health'), /Missing or not ready/);
    }],
    ['fresh', null, async page => {
      await page.click('#open');
      await note(page, 'There is no stored configuration');
      assert.equal(await page.inputValue('#text'), '');
    }],
    ['mains-72', 'corrupt-theme', async page => {
      const rows = await page.locator('#installed li').allInnerTexts();
      assert.match(rows.find(r => r.startsWith('torn')), /Not usable. theme.json: not readable/);
      assert.match(rows.find(r => r.startsWith('hostile')), /<img src=x onerror=alert\(1\)> 'Official' 1/);
      assert.match(rows.find(r => r.startsWith('Bad"Name')), /Not a theme name/);
      assert.match(await page.innerText('#health'), /Energy history\s+Damaged file set aside/);
      assert.equal(await page.locator('img, #installed script').count(), 0);
      await page.getByRole('button', {name: 'Verify: hostile'}).click();
      await note(page, 'index.htm is damaged');
    }],
    ['mains-72', 'broken-sdwebui', async page => {
      assert.ok(await page.isVisible('#builtin'));
      assert.doesNotMatch(await page.innerText('#health'), /Energy history/);
      for (const path of ['/recovery/', '/recovery/index.htm', '/login/']) {
        const folder = await page.request.get(new URL(path, page.url()).href);
        assert.match(folder.headers()['content-security-policy'], /^default-src 'none'/);
        assert.match(await folder.text(), /<title>Recovery<\/title>/);
      }
      for (const path of ['/recovery.gz', '/Login.gz', '/steadfast-api.v1.js.gz', '/steadfast-api.v1.js.src', '/steadfast-api.v1.js/', '/recovery.src']) {
        assert.equal((await page.request.get(new URL(path, page.url()).href)).status(), 404, path);
      }
      assert.equal(await (await page.request.get(new URL('/iotanav.js', page.url()).href)).text(), 'throw new Error("SD asset")');
    }],
    ['restricted', null, async page => {
      assert.match(await page.innerText('#why'), /safe mode/);
      assert.ok(await page.isVisible('#normal') && await page.isVisible('#repairs'));
      await page.click('#normal');
      await note(page, 'Leaving safe mode');
    }],
  ]) {
    await preview(theme, scenario, null, async origin => {
      for (const width of [1440, 320]) for (const colorScheme of ['light', 'dark']) {
        if (scenario === 'restricted' && (width !== 1440 || colorScheme !== 'light')) continue; // the first visit leaves it
        await open(browser, origin, async (page, {asked}) => {
          await semantics(page);
          await contrast(page);
          if (shots) await page.screenshot({path: join(shots, `recovery-${fault || scenario}-${width}-${colorScheme}.png`), fullPage: true});
          await look(page);
          await semantics(page);
          assert.equal(asked.filter(q => /onerror|^1$/.test(q)).length, 0);
        }, {viewport: {width, height: 800}, colorScheme});
      }
    }, null, fault);
    console.log(`C9 recovery: ${fault || scenario}`);
  }
}

async function access(browser, preview, theme, password) {
  await preview(theme, 'mains-72', null, async origin => {
    const denied = [];
    await open(browser, origin, async (page, {requests}) => {
      page.on('response', r => { if (r.status() === 401) denied.push(r.url()); });
      assert.ok(await page.isVisible('#viewer') && await page.isHidden('#repairs'));
      assert.equal(await page.locator('input[type=password]').count(), 0);
      await page.reload();
      await page.locator('#health dt').first().waitFor();
      await page.waitForLoadState('networkidle');
      assert.deepEqual(denied, [], 'a viewer must not be challenged');
      // Health fails: still no request that only an admin may make.
      await page.route('**/status?stats', route => route.fulfill({status: 503, body: 'Unavailable'}));
      const before = requests.length;
      await page.reload();
      await note(page, 'Health unavailable: Unavailable.');
      await page.waitForLoadState('networkidle');
      assert.deepEqual(requests.slice(before), ['GET /recovery', 'GET /api/v1/info', 'GET /status?stats']);
      assert.equal(await page.innerText('#note'), 'Health unavailable: Unavailable.');
      assert.deepEqual(denied, []);
      await page.unroute('**/status?stats');
      await page.click('text=Log in as admin');
      // The message log is read last. An action before that cancels a read, and
      // the preview server refuses a request that overlaps the cancelled one.
      await page.locator('#messages').waitFor();
      assert.equal(page.url(), origin + '/recovery');
      assert.ok(await page.isHidden('#viewer') && await page.isVisible('#firmware'));
      await page.selectOption('#mode', 'unsigned');
      await page.click('#apply');
      await note(page, 'Signature check changed');
      assert.match(await page.innerText('#policy'), /unsigned/);
      // The change is made. That it can't be read back is no failure.
      await page.route('**/status?update', route => route.fulfill({status: 503, body: 'Unavailable'}));
      await page.selectOption('#mode', 'signed');
      await page.click('#apply');
      await note(page, /^Signature check changed\. Signature check unavailable: Unavailable\.$/);
      assert.equal(await page.innerText('#policy'), 'Active signature check: signed');
      await page.unroute('**/status?update');
      await page.setInputFiles('#image', {name: 'x.bin', mimeType: 'application/octet-stream', buffer: Buffer.from('x')});
      await page.click('#flash');
      await note(page, 'Failed: Image rejected');
      for (const [to, end] of [['//evil.example/', '/recovery'], ['/command?restart', '/recovery'], ['/themes/template/', '/themes/template/']]) {
        await page.locator('#messages').waitFor(); // as above
        const landed = page.waitForResponse(r => r.url() === origin + end && r.ok());
        await page.goto(`${origin}/recovery/login?to=${encodeURIComponent(to)}`);
        await landed;
        assert.equal(new URL(page.url()).pathname, end);
      }
    }, {httpCredentials: {origin, username: 'admin', password}, any: true});
  }, `admin:${password}`);
  console.log('C9 recovery: viewer without a prompt, Digest login, signature mode, rejected image');
}

async function configuration(browser, preview, theme, themes) {
  const temp = mkdtempSync(join(tmpdir(), 'recovery-'));
  try {
    await preview(theme, 'mains-72', join(temp, 'writes.jsonl'), async origin => {
      await open(browser, origin, async (page, {requests, asked}) => {
        const read = async () => (await page.request.get(origin + '/config.txt')).text();
        const first = await read();
        await page.click('#open');
        await note(page, 'Loaded config.txt');
        assert.equal(await page.inputValue('#text'), first);
        await page.fill('#text', '{"device":');
        await page.click('#save');
        await note(page, 'Not valid JSON');
        assert.equal(await page.evaluate(() => document.activeElement.id), 'text');
        assert.ok(!requests.some(r => r.startsWith('POST')) && !asked.length);

        // Raw text is stored exactly: here a key can be removed on purpose.
        const next = JSON.parse(first);
        assert.ok(next.inputs[1].model);
        delete next.inputs[1].model;
        await page.fill('#text', JSON.stringify(next));
        await page.click('#save');
        await note(page, 'Saved. Previous copy: /backup/config-');
        assert.equal(await read(), JSON.stringify(next));
        const copy = (await page.innerText('#note')).match(/\/backup\/config-\d{14}-[\da-f]{8}\.txt/)[0];
        assert.equal(await (await page.request.get(origin + copy)).text(), first);
        await page.click('#reload');
        await note(page, 'Copy loaded');
        assert.equal(await page.inputValue('#text'), first);

        // Someone else saves. The stale editor must not win.
        const other = JSON.stringify({...next, other: true});
        assert.ok((await put(origin, page, '/config+1.txt', other, {'X-configSHA256': await setSHA(origin, page)})).ok());
        await page.click('#save');
        await note(page, 'The configuration changed');
        assert.equal(await read(), other);

        // The structured change keeps unknown keys and leaves five copies. A
        // browser clock behind the old copies must not cost the newest one.
        for (let i = 0; i < 6; i++) await put(origin, page, `/backup/config-2099010100000${i}-00000000.txt`, 'old');
        const own = ['before-config-20200101000000-deadbeef.txt', 'config-20200101000000-deadbeef.txt.old', 'keep.txt'];
        for (const name of own) await put(origin, page, '/backup/' + name, 'mine');
        await put(origin, page, '/backup/config-20200101000000-deadbeef.txt/mine.txt', 'mine'); // a folder
        const before = JSON.parse(await read());
        await page.getByRole('button', {name: 'Make default: board'}).click();
        await note(page, 'board is now the default theme');
        assert.ok(!asked.some(q => /incomplete/.test(q)), asked.join('|'));
        assert.match(await page.locator('#installed li', {hasText: 'board'}).innerText(), /Some pages are only in the built-in UI/);
        before.device.theme = 'board';
        assert.deepEqual(JSON.parse(await read()), before);
        const sentinels = JSON.stringify(JSON.parse(readFileSync(join(themes, '_fixtures/config-sentinels.json'))));
        assert.ok(sentinels.includes('future') && (await read()).includes('future'));
        const list = await (await page.request.get(origin + '/list?dir=/backup')).json();
        const copies = list.filter(f => f.type === 'file').map(f => f.name).filter(n => /^config-.*txt$/.test(n));
        assert.equal(copies.length, 5);
        assert.equal(copies.filter(n => !n.startsWith('config-2099')).length, 1);
        assert.ok(own.every(name => list.some(f => f.name === name)), 'pruned a file of the user');
        assert.deepEqual(await (await page.request.get(origin + '/list?dir=/backup/config-20200101000000-deadbeef.txt')).json(), [{type: 'file', name: 'mine.txt'}]);
        assert.equal(await page.evaluate(() => localStorage.length + sessionStorage.length), 0);

        await page.click('#builtin');
        await note(page, 'no longer uses files from the SD card');

        // A save that worked says so, even if the list of copies can't be read.
        await page.click('#open');
        await note(page, 'Loaded config.txt');
        await page.route('**/list?dir=%2Fbackup', route => route.fulfill({status: 503, body: 'Unavailable'}));
        for (const text of [JSON.stringify({...next, first: 1}), JSON.stringify({...next, second: 2})]) {
          await page.fill('#text', text);
          await page.click('#save');
          await note(page, /^Saved\. Previous copy: \S+\.txt Copies unavailable: Unavailable\.$/);
          assert.equal(await read(), text);
        }
        assert.equal(await page.evaluate(() => dispatchEvent(new Event('beforeunload', {cancelable: true}))), true, 'nothing is unsaved');
        await page.unroute('**/list?dir=%2Fbackup');

        // A failed backup asks before going on.
        await page.route('**/edit', route => /backup/.test(route.request().postData()) ? route.fulfill({status: 500, body: 'Upload write failed'}) : route.continue());
        await page.fill('#text', other);
        await page.click('#save');
        await note(page, /^Saved\.$/);
        assert.match(asked.at(-1), /backup failed: Upload write failed/i);
        await page.unroute('**/edit');
        await page.click('#restart');
        await note(page, 'Restarting');
        await page.waitForEvent('load', {timeout: 20000});
      }, {viewport: {width: 1000, height: 800}});
    });
  } finally { rmSync(temp, {recursive: true, force: true}); }
  console.log('C9 recovery: config edit, conflict, backups, unknown keys, restart');
}

// A small ZIP writer: alternate stored and deflated members.
function pack(entries) {
  const parts = [], central = [];
  let at = 0;
  entries.forEach(([name, data], i) => {
    const method = i % 2 || data.length > 100000 ? 8 : 0, body = method ? deflateRawSync(data) : Buffer.from(data), path = Buffer.from(name);
    const local = Buffer.alloc(30), dir = Buffer.alloc(46);
    local.writeUInt32LE(0x04034b50); local.writeUInt16LE(method, 8); local.writeUInt16LE(path.length, 26);
    dir.writeUInt32LE(0x02014b50); dir.writeUInt16LE(method, 10); dir.writeUInt32LE(body.length, 20);
    dir.writeUInt32LE(data.length, 24); dir.writeUInt16LE(path.length, 28); dir.writeUInt32LE(at, 42);
    parts.push(local, path, body); central.push(dir, path);
    at += 30 + path.length + body.length;
  });
  const end = Buffer.alloc(22), dirs = Buffer.concat(central);
  end.writeUInt32LE(0x06054b50); end.writeUInt16LE(entries.length, 10); end.writeUInt32LE(dirs.length, 12); end.writeUInt32LE(at, 16);
  return Buffer.concat([...parts, dirs, end]);
}

async function packages(browser, preview, theme, themes) {
  const dist = join(themes, 'board/dist');
  // Lengths around the SHA-256 padding boundary, next to Board's own files.
  const assets = Object.fromEntries([...[1, 55, 56, 63, 64, 119, 120].map(n => [`pad${n}.txt`, Buffer.alloc(n, n)]),
    ...readdirSync(dist).filter(n => n !== 'theme.json').map(n => [n, readFileSync(join(dist, n))])]);
  const build = (change = m => m, swap = {}) => {
    const manifest = change({...JSON.parse(readFileSync(join(dist, 'theme.json'))), id: 'bench', files: Object.entries(assets).map(([name, data]) =>
      ({path: name.replace(/\.gz$/, ''), gz: name.endsWith('.gz'), size: data.length, sha256: sha256(data)}))});
    return pack(Object.entries({'theme.json': Buffer.from(JSON.stringify(manifest)), ...assets, ...swap}));
  };
  const give = (page, buffer) => page.setInputFiles('#zip', {name: 'theme.zip', mimeType: 'application/zip', buffer});
  await preview(theme, 'mains-72', null, async origin => {
    await open(browser, origin, async (page, {requests, asked}) => {
      for (const [zip, message] of [
        [Buffer.from('not a zip'), 'Not a usable theme package'],
        [build().subarray(0, 4000), 'Not a usable theme package'],
        [build(m => m, {'../config.txt': Buffer.from('{}')}), 'Not a usable theme package'],
        [build(m => m, {'zeros.bin': Buffer.alloc(262145)}), 'Not a usable theme package'],
        [build(m => m, {'a.bin': Buffer.alloc(200000), 'b.bin': Buffer.alloc(200000), 'c.bin': Buffer.alloc(200000)}), 'Not a usable theme package'],
        [build(m => m, {'a.bin': Buffer.alloc(180000), 'b.bin': Buffer.alloc(180000)}), 'does not match its file list'], // within limits, next to a theme of 150 KB
        [Buffer.alloc((1 << 20) + 1), 'The package is too large'],
        [build(m => m, {'extra.js': Buffer.from('x')}), 'does not match its file list'],
        [build(m => m, {'pad55.txt': Buffer.alloc(55)}), 'does not match its file list'],
        [build(m => ({...m, id: 'recovery'})), 'unknown schema or id'],
        [build(m => ({...m, api: {min: 2, max: 3}})), 'made for another API version'],
        ...[undefined, null, true, ['board']].map(id => [build(m => ({...m, id})), 'unknown schema or id']),
        ...[{min: null, max: 1}, {min: 1, max: '1'}, {min: '', max: [1]}].map(api => [build(m => ({...m, api})), 'made for another API version']),
        ...[{path: ['pad1.txt']}, {sha256: [sha256(assets['pad1.txt'])]}, {size: null}, {size: '1'}, {size: -1}, {size: .5}, {size: 262145}].map(wrong =>
          [build(m => ({...m, files: m.files.map(f => f.path === 'pad1.txt' ? {...f, ...wrong} : f)})), 'bad file list']),
        [build(m => ({...m, files: m.files.map(f => f.gz ? {...f, gz: 'yes'} : f)})), 'does not match its file list'],
        [build(m => ({...m, requires_caps: ['teleport']})), 'needs newer firmware (teleport)'],
        [build(m => ({...m, files: m.files.filter(f => f.path !== 'index.htm')})), 'no index.htm'],
      ]) {
        await give(page, zip);
        await page.click('#install');
        await note(page, message);
      }
      assert.ok(!asked.length && !requests.some(r => /^(?:POST|DELETE)/.test(r)), 'a bad package must not reach the device');

      await put(origin, page, '/themes/bench/old-12345678.js', 'stale');
      await put(origin, page, '/themes/bench/sub/old.js', 'stale');
      const uploads = [];
      await page.route('**/edit', route => { // only an intercepted request exposes a multipart body
        uploads.push(/filename="([^"]+)"/.exec(route.request().postDataBuffer().toString('latin1'))[1]);
        return route.continue();
      });
      await give(page, build(m => ({...m, name: 'Bench"\nIt is signed. ' + 'x'.repeat(100)})));
      await page.locator('#install').focus();
      await page.keyboard.press('Enter');
      await note(page, 'Installed bench');
      assert.match(asked.at(-1), /^This theme is not signed\..* Install "Bench' It is signed\. x{0,60} [\d.]+" by "[^"]+" as bench\?$/);
      assert.deepEqual(uploads.slice(-2), ['/themes/bench/theme.json', '/themes/bench/index.htm.gz']);
      assert.equal(uploads.length, Object.keys(assets).length + 1);
      const listed = async dir => (await page.request.get(`${origin}/list?dir=${dir}`)).json();
      assert.deepEqual((await listed('/themes/bench')).map(f => f.name).sort(), ['theme.json', ...Object.keys(assets)].sort());

      await page.getByRole('button', {name: 'Verify: bench'}).click();
      await note(page, `all ${Object.keys(assets).length} files are intact`);
      await put(origin, page, '/themes/bench/app.js.gz', 'damaged');
      await page.getByRole('button', {name: 'Verify: bench'}).click();
      await note(page, 'app.js.gz is damaged');

      // The card returns other bytes than it was sent: stop before the entry page.
      await page.route('**/themes/bench/pad56.txt?download=true', route => route.fulfill({body: 'worn out'}));
      uploads.length = 0;
      await give(page, build());
      await page.click('#install');
      await note(page, /pad56\.txt: the card returned different data\. bench may be incomplete/);
      assert.ok(uploads.includes('/themes/bench/pad56.txt') && !uploads.some(path => /index|theme\.json/.test(path)));
      await page.unroute('**/themes/bench/pad56.txt?download=true');

      // Plain pages replace compressed ones. The old copy would win in every
      // browser, so it goes first, even if the final cleanup then fails.
      const plain = {'index.htm': Buffer.from('<h1>Version 2'), 'sub': Buffer.from('a file now'), 'kit/new.js': Buffer.from('new')};
      const second = () => pack(Object.entries({'theme.json': Buffer.from(JSON.stringify({...JSON.parse(readFileSync(join(dist, 'theme.json'))), id: 'bench',
        files: Object.entries(plain).map(([path, data]) => ({path, gz: false, size: data.length, sha256: sha256(data)}))})), ...plain}));
      for (const [name, text] of [['0-first.txt', 'stale'], ['sub/old.js', 'stale'], ['kit/old.js', 'stale'], ['kit/new.js/x', 'stale'], ['empty/x', 'stale']]) {
        assert.ok((await put(origin, page, '/themes/bench/' + name, text)).ok());
      }
      await page.request.delete(origin + '/edit?path=/themes/bench/empty/x', {headers: {'X-IotaWatt-Request': '1'}});
      assert.deepEqual(await listed('/themes/bench/empty'), [], 'the preview keeps empty folders, like FAT');
      await page.unroute('**/edit');
      await page.route('**/api/v1/remove?path=*0-first.txt', route => route.fulfill({status: 409, body: 'Unsafe SD delete'}));
      await give(page, second());
      await page.click('#install');
      await note(page, '0-first.txt: Unsafe SD delete. bench may be incomplete');
      assert.equal(await (await page.request.get(origin + '/themes/bench/')).text(), '<h1>Version 2');
      await page.unroute('**/api/v1/remove?path=*0-first.txt');
      await give(page, second());
      await page.click('#install');
      await note(page, 'Installed bench');
      assert.deepEqual((await listed('/themes/bench')).map(f => `${f.type} ${f.name}`).sort(), ['dir kit', 'file index.htm', 'file sub', 'file theme.json']);
      assert.deepEqual(await listed('/themes/bench/kit'), [{type: 'file', name: 'new.js'}]);
      // The same package again: nothing it ships is deleted on the way.
      const removed = requests.filter(removal).length;
      await give(page, second());
      await page.click('#install');
      await page.locator('#note').filter({hasText: 'Installing'}).waitFor();
      await note(page, 'Installed bench');
      assert.equal(requests.filter(removal).length, removed);
      // Back again: a folder where a file is.
      plain['sub/deep.js'] = plain.sub;
      delete plain.sub;
      await give(page, second());
      await page.click('#install');
      await page.locator('#note').filter({hasText: 'Installing'}).waitFor();
      await note(page, 'Installed bench');
      assert.deepEqual(await listed('/themes/bench/sub'), [{type: 'file', name: 'deep.js'}]);

      const drop = page.getByRole('button', {name: 'Delete: bench'});
      await drop.focus();
      await page.keyboard.press('Space');
      await note(page, 'Deleted bench');
      assert.equal(await drop.count(), 0);
      assert.equal(await page.evaluate(() => document.activeElement.id), 'themes');

      // Files: open a folder, upload, delete, all from the keyboard.
      await page.locator('#browse').press('Enter');
      await page.getByRole('heading', {name: 'Folder /', exact: true}).waitFor();
      await page.getByRole('button', {name: 'Open: /themes', exact: true}).press('Enter');
      await page.getByRole('heading', {name: 'Folder /themes'}).waitFor();
      assert.equal(await page.evaluate(() => document.activeElement.id), 'dir');
      for (const text of ['first', 'second']) {
        await page.setInputFiles('#file', {name: 'Note.TXT', mimeType: 'text/plain', buffer: Buffer.from(text)});
        await page.click('#put');
        await note(page, 'Uploaded /themes/note.txt');
      }
      assert.equal(asked.at(-1), 'Replace /themes/note.txt?');
      const saving = page.waitForEvent('download');
      await page.getByRole('link', {name: 'Download: /themes/note.txt'}).click();
      assert.equal(readFileSync(await (await saving).path(), 'utf8'), 'second');
      await page.getByRole('button', {name: 'Delete: /themes/note.txt'}).press('Enter');
      await note(page, 'Deleted /themes/note.txt');
      assert.equal(await page.evaluate(() => document.activeElement.id), 'dir');
      await semantics(page);

      // The write worked and the new list didn't come: that is no failure. The
      // list is read again by itself, here with success the second time.
      const refuse = times => page.route('**/list?dir=%2Fthemes', route => route.fulfill({status: 503, body: 'Unavailable'}), {times});
      const upload = async () => {
        await page.setInputFiles('#file', {name: 'late.txt', mimeType: 'text/plain', buffer: Buffer.from('late')});
        await page.click('#put');
      };
      const row = page.getByRole('button', {name: 'Delete: /themes/late.txt'});
      await refuse(1);
      await upload();
      await row.waitFor();
      assert.equal(await page.innerText('#note'), 'Uploaded /themes/late.txt.');
      await refuse(1);
      await row.click();
      await row.waitFor({state: 'detached'});
      assert.equal(await page.innerText('#note'), 'Deleted /themes/late.txt.');
      assert.equal(await page.evaluate(() => document.activeElement.id), 'dir');
      await refuse(2);
      await upload();
      await note(page, /^Uploaded \/themes\/late\.txt\. File list unavailable: Unavailable\.$/);
      await page.click('#browse');
      await row.waitFor();
      await refuse(2);
      await row.click();
      await note(page, /^Deleted \/themes\/late\.txt\. File list unavailable: Unavailable\.$/);
    }, {viewport: {width: 1000, height: 800}});
  });
  console.log('C9 recovery: package checks, ordered install, read-back, prune, verify, delete, files');
}

async function keyboard(browser, preview, theme) {
  await preview(theme, 'mains-72', null, async origin => {
    await open(browser, origin, async page => {
      const stops = [];
      for (let i = 0; i < 60; i++) {
        await page.keyboard.press('Tab');
        const stop = await page.evaluate(() => {
          const node = document.activeElement;
          if (node === document.body) return null;
          const box = node.getBoundingClientRect(), bar = document.querySelector('#note').getBoundingClientRect();
          return {at: node.id || node.getAttribute('aria-label') || node.innerText, ring: getComputedStyle(node).outlineStyle !== 'none',
            seen: box.top >= 0 && box.bottom <= innerHeight - bar.height};
        });
        if (!stop) break;
        assert.ok(stop.ring && stop.seen, `focus not visible on ${stop.at}`);
        stops.push(stop.at);
      }
      for (const id of ['zip', 'install', 'open', 'browse', 'restart', 'hotspot']) assert.ok(stops.includes(id), `cannot tab to ${id}`);
    }, {viewport: {width: 320, height: 640}});
    // A bookmark of a deleted theme.
    await open(browser, origin, async (page, {reply}) => {
      assert.equal(reply.status(), 404);
      assert.equal(await page.locator('a').count(), 2);
      await page.click('text=Recovery');
      await page.locator('#health dt').first().waitFor();
    }, {path: '/themes/gone/', any: true});
  });
  console.log('C9 recovery: keyboard order at 320 px, stale bookmark');
}

// A command is sent once and at once. A read is repeated, however it is asked for.
async function commands(page) {
  const seen = [];
  const busy = times => async route => {
    seen.push(route.request().url());
    return seen.length > times ? route.fulfill({body: '{}'}) : route.fulfill({status: 503, body: 'Busy, try again shortly', headers: {'Retry-After': '1'}});
  };
  const send = (url, init) => page.evaluate(async ([url, init]) => {
    const api = await import('/steadfast-api.v1.js'), start = Date.now();
    return api.send(url, init).then(() => 'ok', error => `${error.kind} ${error.retryAfter}`).then(end => [end, Date.now() - start]);
  }, [url, init]);
  // Before any guard is up: stopped on the way, not in the queue.
  await page.route('**/status?device', () => {}, {times: 1});
  assert.equal(await page.evaluate(async () => {
    const api = await import('/steadfast-api.v1.js'), stop = new AbortController();
    setTimeout(() => stop.abort(), 300);
    return api.send('/status?device', {signal: stop.signal}).catch(error => error.kind);
  }), 'cancelled');
  await page.route('**/command?*', busy(9));
  for (const init of [{}, {method: 'GET'}]) assert.equal((await send('/command?rotatelogs', init))[0], 'busy 1');
  assert.equal(seen.length, 2, 'a command must not be repeated');
  await page.unroute('**/command?*');
  for (const method of [undefined, 'GET', 'get']) {
    seen.length = 0;
    await page.route('**/status?wifi', busy(1));
    assert.equal((await send('/status?wifi', {method}))[0], 'ok');
    assert.equal(seen.length, 2, `a read with method ${method}`);
    await page.unroute('**/status?wifi');
  }
  // A guard that refused a read doesn't hold up a command.
  await page.route('**/status?wifi', route => route.fulfill({status: 503, body: 'Busy, try again shortly', headers: {'Retry-After': '60'}}));
  await page.route('**/command?*', route => route.fulfill({body: 'ok'}));
  const [first, second] = await page.evaluate(async () => {
    const api = await import('/steadfast-api.v1.js'), stop = new AbortController(), start = Date.now();
    setTimeout(() => stop.abort(), 700);
    const read = await api.send('/status?wifi', {signal: stop.signal}).catch(error => error.kind);
    await api.send('/command?rotatelogs');
    return [read, Date.now() - start];
  });
  assert.equal(first, 'cancelled');
  assert.ok(second < 3000, `the command waited ${second} ms`);
}

// Unknown keys follow their own item. They never land on another one.
async function pairing(page) {
  const saved = await page.evaluate(async () => {
    const api = await import('/steadfast-api.v1.js');
    const save = async (patch, sha) => api.saveConfig(patch, {prevSha: sha, backup: false});
    const {sha} = await api.loadConfig();
    let last = await save({outputs: [{name: 'A', units: 'W', extra: 'a'}, {name: 'B', units: 'W', extra: 'b'}, {name: 'C', units: 'W', extra: 'c'}],
      pairs: [{channel: 1, name: 'X', extra: 1}, {channel: 2, name: 'X', extra: 2}, {name: 'X', extra: 3}, null]}, sha);
    last = await save({outputs: [{name: 'B'}, {name: 'A2', units: 'W'}, {name: 'C2'}], pairs: [{name: 'X'}, {channel: 1, name: 'X'}, null, {name: 'X'}]}, last.sha);
    return last.json;
  });
  assert.deepEqual(saved.outputs, [{name: 'B', units: 'W', extra: 'b'}, {name: 'A2', units: 'W'}, {name: 'C2', units: 'W', extra: 'c'}]);
  assert.deepEqual(saved.pairs, [{channel: 2, name: 'X', extra: 2}, {channel: 1, name: 'X', extra: 1}, null, {name: 'X', extra: 3}]);
}

// What a theme can expect from /steadfast-api.v1.js.
async function library(browser, preview, theme) {
  for (const scenario of ['mains-72', 'single', 'busy']) await preview(theme, scenario, null, async origin => {
    await open(browser, origin, async page => {
      const result = await page.evaluate(async () => {
        const api = await import('/steadfast-api.v1.js');
        const kind = async job => { try { await job(); return 'ok'; } catch (error) { return `${error.kind} ${error.status}`; } };
        const readings = [];
        await new Promise((done, fail) => {
          const stop = api.poll(() => api.live(), 50, data => { readings.push(data); if (readings.length === 3) { stop(); done(); } });
          setTimeout(fail, 7000);
        });
        const both = await Promise.all([api.info(true), api.get('/status?device')]); // the server rejects overlap
        let config = await api.loadConfig();
        config.json.outputs?.forEach((o, i) => { o.mark = i; }); // a key this theme doesn't know
        config = await api.saveConfig(config.json, {prevSha: config.sha});
        const next = structuredClone(config.json), old = structuredClone(config.json);
        const extra = next.outputs?.length > 1;
        if (extra) next.outputs.shift();
        next.outputs?.forEach(o => delete o.mark);
        next.inputs[1] = {channel: 1, name: 'Renamed'};
        next.device = {name: old.device.name, sdwebui: undefined};
        const saved = await api.saveConfig(next, {prevSha: config.sha});
        return {both: both[0].api, level: await api.auth(), saved: saved.json, old, extra, backup: saved.backup, readings,
          kinds: [await kind(() => api.send('http://127.0.0.1:1/')), await kind(() => api.upload('/config.txt', '')),
            await kind(() => api.upload('/themes/../x', '')), await kind(() => api.remove('/iotawatt/x')), await kind(() => api.get('/status?nothing')),
            await kind(() => api.saveConfig({}, {prevSha: config.sha})), await kind(() => api.saveConfig('x'.repeat(17000), {prevSha: saved.sha}))]};
      });
      if (scenario === 'single') await commands(page);
      if (scenario === 'mains-72') await pairing(page);
      assert.equal(result.both, 1);
      assert.equal(result.level, 'admin');
      assert.match(result.backup, /^\/backup\//);
      assert.deepEqual(result.kinds, ['forbidden 0', 'forbidden 0', 'forbidden 0', 'forbidden 0', 'http 404', 'conflict 0', 'too_large 0'],
        'local refusals have no status');
      const {readings: [frame], saved, old} = result;
      assert.equal(frame.in.length, frame.meta.in.length);
      assert.ok(frame.meta.in.every(i => i.n && 'VP'.includes(i.t)) && frame.in.every(row => Number.isFinite(row[1])));
      assert.equal(Boolean(frame.legacy), scenario === 'single');
      if (result.extra) assert.deepEqual(saved.outputs, old.outputs.slice(1), 'a deleted output must not come back or shift keys');
      assert.deepEqual(saved.inputs[1], {...old.inputs[1], name: 'Renamed'});
      const {sdwebui, ...rest} = old.device;
      assert.deepEqual(saved.device, rest);
    }, {path: '/themes/gone/', any: true});
  });
  await preview(theme, 'mains-72', null, async origin => {
    for (const starts of [true, false]) await open(browser, origin, async page => {
      await page.clock.install();
      await page.evaluate(async ok => {
        await import('/steadfast-api.v1.js?watchdog');
        if (ok) window.sf.ready();
      }, starts);
      await page.clock.fastForward(11000);
      assert.equal(await page.getByRole('alert').filter({hasText: 'failed to start'}).count(), starts ? 0 : 1);
    }, {path: '/themes/gone/', any: true});
  });
  console.log('C9 library: live and legacy readings, merge, conflict, path guard, start watchdog');
}

// When the meter gets this request, in ms after the click.
async function restartsWithin(page, limit) {
  const start = Date.now(), command = page.waitForRequest('**/command?restart', {timeout: limit + 1000});
  await page.click('#restart');
  await command.catch(() => { throw new Error('Restart sent no command'); });
  assert.ok(Date.now() - start <= limit, `Restart waited ${Date.now() - start} ms`);
  await note(page, 'Restarting');
}

async function lowMemory(browser, preview, theme) {
  await preview(theme, 'mains-72', null, async origin => {
    await open(browser, origin, async (page, {asked, requests}) => {
      await page.locator('#health dt').first().waitFor();
      assert.equal(await (await page.request.get(origin + '/status?stats')).text(), '{"stats":{"pressure_degraded":1}}');
      const text = await page.innerText('#health');
      assert.match(text, /^Memory\s+Low\. /);
      assert.doesNotMatch(text, /NaN|undefined|Code|SD card/);
      assert.ok(await page.isVisible('#repairs') && await page.isVisible('#restart'));
      await semantics(page);
      // The theme list is refused with Retry-After now. Restart doesn't wait for it.
      await restartsWithin(page, 3000);
      assert.deepEqual(asked, ['Restart the device? Recording pauses for a few seconds.']);
      await page.waitForEvent('load', {timeout: 15000});
      await page.locator('#health').filter({hasText: 'Normal'}).waitFor();
      const reload = requests.lastIndexOf('GET /recovery');
      assert.match(requests[reload - 1], /status\?stats$/, 'nothing else runs into the reload');
      assert.equal(requests[reload + 1], 'GET /api/v1/info');
    }, {settle: false});
  }, null, 'low-memory');
  await preview(theme, 'restricted', null, async origin => {
    await open(browser, origin, async page => {
      await page.locator('#health').filter({hasText: 'Low.'}).waitFor();
      assert.ok(await page.isVisible('#normal'), 'the boot tier is known without the readings');
    }, {settle: false});
  }, null, 'low-memory');
  await preview(theme, 'no-sd', null, async origin => {
    await open(browser, origin, async page => {
      await page.locator('#health').filter({hasText: 'Low.'}).waitFor();
      assert.ok(await page.isHidden('#repairs'), 'the missing card is known without the readings');
    }, {settle: false});
  }, null, 'low-memory');
  console.log('C9 recovery: low memory shows one line and keeps Restart');
}

async function restarts(browser, preview, theme, themes) {
  const hang = () => {}; // a request without an answer
  const tiny = id => pack(Object.entries({'index.htm': Buffer.from('x'), 'theme.json': Buffer.from(JSON.stringify({
    ...JSON.parse(readFileSync(join(themes, 'board/dist/theme.json'))), id, files: [{path: 'index.htm', gz: false, size: 1, sha256: sha256('x')}]}))}));
  await preview(theme, 'mains-72', null, async origin => {
    // Stuck start-up read: Restart goes first and keeps the last word.
    await open(browser, origin, async (page, {requests}) => {
      await page.locator('#repairs').waitFor();
      await restartsWithin(page, 3000);
      const count = requests.length;
      await page.waitForTimeout(1000);
      assert.equal(requests.length, count, 'start-up reads went on');
      assert.match(await page.innerText('#note'), /^Restarting/);
    }, {settle: page => page.route('**/status?stats', hang, {times: 1})});
    // Another action stops the read too. The rest of the page still loads.
    await open(browser, origin, async page => {
      await page.locator('#repairs').waitFor();
      const start = Date.now();
      await page.click('#open');
      await note(page, 'Loaded config.txt');
      assert.ok(Date.now() - start < 3000);
      await page.locator('#messages').waitFor();
      assert.match(await page.innerText('#health'), /Uptime/);
      assert.ok(await page.locator('#installed li').count() > 1);
      assert.equal(await page.innerText('#note'), 'Loaded config.txt.');
    }, {settle: page => page.route('**/status?stats', hang, {times: 1})});

    // Stopped halfway through the themes: none of them may look broken.
    await open(browser, origin, async page => {
      await page.waitForRequest('**/themes/board/theme.json?download=true');
      await page.click('#open');
      await page.getByRole('button', {name: 'Verify: board'}).waitFor();
      assert.doesNotMatch(await page.innerText('#installed'), /Not usable/);
    }, {settle: page => page.route('**/themes/board/theme.json?download=true', hang, {times: 1})});
    // Where reading needs a login, the answer to a poll without one is a 401.
    await open(browser, origin, async page => {
      await page.route('**/status?stats', route => route.fulfill({status: 401, body: 'IoTaWatt-Login'}));
      await restartsWithin(page, 3000);
      await page.waitForEvent('load', {timeout: 20000});
    });
    // Unpacking is no request. Restart stops it all the same.
    await open(browser, origin, async (page, {asked, requests}) => {
      await page.evaluate(() => {
        const {arrayBuffer} = File.prototype.__proto__;
        File.prototype.arrayBuffer = async function () { await new Promise(done => setTimeout(done, 700)); return arrayBuffer.call(this); };
      });
      await page.setInputFiles('#zip', {name: 'x.zip', mimeType: 'application/zip', buffer: tiny('late')});
      await page.click('#install');
      await restartsWithin(page, 3000);
      await page.waitForTimeout(1000);
      assert.equal(asked.length, 1, asked.join('|'));
      assert.ok(!requests.some(r => r.startsWith('POST')));
    });

    await open(browser, origin, async (page, {requests, asked, answer}) => {
      const stored = async () => (await page.request.get(origin + '/config.txt')).text();
      const commands = () => requests.filter(r => r.includes('/command')).length;
      const before = await stored();
      // Hold the first write until told. No is no: the save goes on.
      const hold = async () => {
        let release;
        const held = new Promise(done => { release = done; });
        const reached = new Promise(done => page.route('**/edit', async route => { done(); await held; return route.continue().catch(() => {}); }, {times: 1}));
        return {release, reached};
      };
      await page.click('#open');
      await note(page, 'Loaded config.txt');
      const text = JSON.stringify({...JSON.parse(before), saved: 1});
      await page.fill('#text', text);
      let write = await hold();
      await page.click('#save');
      await write.reached;
      answer.accept = false;
      await page.click('#restart');
      assert.equal(asked.at(-1), '"Save" is still running. The new configuration may not be saved. Stop it and restart the device?');
      write.release();
      await note(page, 'Saved. Previous copy');
      assert.equal(await stored(), text);
      assert.equal(commands(), 0);

      write = await hold();
      await page.setInputFiles('#zip', {name: 'x.zip', mimeType: 'application/zip', buffer: tiny('tiny')});
      answer.accept = true;
      await page.click('#install');
      await write.reached;
      answer.accept = false;
      await page.click('#restart');
      assert.equal(asked.at(-1), '"Install" is still running. The theme may stay incomplete. Stop it and restart the device?');
      write.release();
      await note(page, 'Installed tiny');

      // Yes stops it, asks nothing else and changes nothing more.
      write = await hold();
      answer.accept = true;
      await page.fill('#text', JSON.stringify({...JSON.parse(before), saved: 2}));
      await page.click('#save');
      await write.reached;
      const questions = asked.length;
      await restartsWithin(page, 3000);
      assert.equal(asked.length, questions + 1);
      write.release();
      await page.waitForTimeout(500);
      assert.equal(await stored(), text);
      assert.equal(requests.at(-1), 'GET /command?restart');
    });
    // An ordinary action that hangs.
    await open(browser, origin, async (page, {asked}) => {
      await page.click('#browse');
      await page.getByRole('heading', {name: 'Folder /', exact: true}).waitFor();
      await page.route('**/edit', hang, {times: 1});
      await page.setInputFiles('#file', {name: 'x.txt', mimeType: 'text/plain', buffer: Buffer.from('x')});
      await page.click('#put');
      await note(page, 'Uploading /x.txt');
      await restartsWithin(page, 3000);
      assert.equal(asked.at(-1), '"Upload" is still running. It may stay half done. Stop it and restart the device?');
    });
  });
  console.log('C9 recovery: Restart before stuck reads, asks before it stops an action');
}

async function firmware(browser, preview, theme, password) {
  const temp = mkdtempSync(join(tmpdir(), 'recovery-'));
  try { await preview(theme, 'mains-72', null, async origin => {
    await open(browser, origin, async (page, {asked}) => {
      const ready = async () => {
        await page.locator('#firmware').waitFor();
        await page.waitForLoadState('networkidle');
      };
      const image = join(temp, 'x.bin');
      const flash = async buffer => {
        writeFileSync(image, buffer); // by path: a large buffer would cross the debug connection
        await page.setInputFiles('#image', image);
        await page.click('#flash');
      };
      const heard = [];
      await page.exposeFunction('heard', text => heard.push(text));
      await page.addInitScript(() => addEventListener('DOMContentLoaded', () => new MutationObserver(() =>
        window.heard(document.querySelector('#note').textContent)).observe(document.querySelector('#note'), {childList: true})));
      await page.addInitScript(() => {
        const {send} = XMLHttpRequest.prototype;
        XMLHttpRequest.prototype.send = function (body) { window.allowed = this.timeout; return send.call(this, body); };
      });
      await page.goto(origin + '/recovery/login');
      await ready();
      for (const reply of ['installed', 'installed, reply lost']) {
        heard.length = 0;
        const loaded = page.waitForEvent('load', {timeout: 20000});
        await flash(Buffer.from('MOCK ' + reply));
        await note(page, 'Restarting');
        const allowed = await page.evaluate(() => window.allowed);
        assert.ok(allowed > 600000 && allowed < 700000, `upload allowed ${allowed} ms`);
        await loaded;
        await ready();
        assert.ok(!heard.some(text => /Failed/.test(text)), heard.join('|'));
      }
      // The connection breaks on the way: nothing can have been installed.
      await flash(Buffer.alloc(24 << 20));
      await note(page, 'Failed: The connection broke before the whole image was sent. Nothing was installed');
      // The meter answers again but never restarted.
      await flash(Buffer.from('MOCK refused, reply lost'));
      await page.locator('#note').filter({hasText: 'Failed: The device answers but has not restarted'}).waitFor({timeout: 30000});
      // Restart may stop an upload that hangs, by name.
      await page.route('**/update/upload', () => {}, {times: 1});
      await flash(Buffer.from('x'));
      await note(page, 'Uploading and checking');
      await restartsWithin(page, 3000);
      assert.equal(asked.at(-1), '"Upload and install" is still running. The firmware may not be installed. Stop it and restart the device?');
    }, {httpCredentials: {origin, username: 'admin', password}, any: true, path: '/themes/gone/'});
  }, `admin:${password}`); } finally { rmSync(temp, {recursive: true, force: true}); }
  console.log('C9 recovery: firmware upload, lost reply, broken connection, no restart');
}

async function refused(browser, preview, theme) {
  await preview(theme, 'mains-72', null, async origin => {
    for (const [reply, who, text, login] of [
      [{status: 401, body: 'IoTaWatt-Login'}, 'Not logged in', 'This device needs a login.', true],
      [null, 'No connection', 'No connection: No answer from the device. Reload to try again.', false],
    ]) {
      await open(browser, origin, async page => {
        await note(page, text);
        assert.equal(await page.innerText('#who'), who);
        assert.equal(await page.isVisible('#viewer'), login);
        assert.ok(await page.isHidden('#repairs'));
      }, {settle: page => page.route('**/api/v1/info', route => reply ? route.fulfill(reply) : route.abort())});
    }
    // The card is there from the start, or ready between the first two answers.
    // The repairs come with everything behind them, once.
    for (const late of [false, true]) await open(browser, origin, async (page, {requests}) => {
      await page.locator('#messages').waitFor();
      assert.ok(await page.isVisible('#repairs') && await page.locator('#installed li').count() > 1);
      assert.ok(await page.isHidden('#why'), 'the page still says the card is missing');
      await page.waitForLoadState('networkidle');
      for (const path of ['/list?dir=%2Fthemes', '/status?passwords']) assert.equal(requests.filter(r => r === 'GET ' + path).length, 1, path);
    }, {settle: page => late && page.route('**/api/v1/info', async route => {
      const reply = await replay(route), info = await reply.json();
      return route.fulfill({response: reply, json: {...info, theme: {...info.theme, reason: 'no_sd'}}});
    })});
    // An action in the middle of Health's second read: it is read again after it.
    let held;
    await open(browser, origin, async page => {
      while (!held) await page.waitForTimeout(20);
      await page.click('#browse');
      await page.locator('#health').filter({hasText: /-?\d+ dBm/}).waitFor({timeout: 10000});
    }, {settle: page => page.route('**/status?wifi', route => held ? route.fulfill({json: {wifi: {RSSI: -61}}}) : void (held = route))});
    // And the other way round: the card is gone.
    await open(browser, origin, async (page, {requests}) => {
      await page.locator('#health').filter({hasText: 'Missing or not ready'}).waitFor();
      await page.waitForLoadState('networkidle');
      assert.ok(await page.isHidden('#repairs'));
      assert.deepEqual(requests, ['GET /recovery', 'GET /api/v1/info', 'GET /status?stats']);
    }, {settle: page => page.route('**/status?stats', async route => {
      const reply = await replay(route), status = await reply.json();
      return route.fulfill({response: reply, json: {...status, stats: {...status.stats, sd_ok: false}}});
    })});
  });
  await preview(theme, 'no-sd', null, async origin => {
    await open(browser, origin, async (page, {requests}) => {
      await note(page, 'Health unavailable: Unavailable.');
      await page.waitForLoadState('networkidle');
      assert.ok(await page.isHidden('#repairs'));
      assert.deepEqual(requests, ['GET /recovery', 'GET /api/v1/info', 'GET /status?stats']);
    }, {settle: page => page.route('**/status?stats', route => route.fulfill({status: 503, body: 'Unavailable'}))});
  });
  console.log('C9 recovery: cancelled login, no connection, card that comes or goes');
}

export async function recovery(browser, preview, themes, shots, only) {
  const theme = join(themes, '_template');
  for (const [name, check] of Object.entries({
    states: () => states(browser, preview, theme, shots),
    access: () => access(browser, preview, theme, randomUUID()),
    configuration: () => configuration(browser, preview, theme, themes),
    packages: () => packages(browser, preview, theme, themes),
    keyboard: () => keyboard(browser, preview, theme),
    library: () => library(browser, preview, theme),
    memory: () => lowMemory(browser, preview, theme),
    restarts: () => restarts(browser, preview, theme, themes),
    firmware: () => firmware(browser, preview, theme, randomUUID()),
    refused: () => refused(browser, preview, theme),
  })) if (!only || only === name) await check();
}
