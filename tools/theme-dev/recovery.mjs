// Recovery and its client library in a real browser, against the fixture server.
import assert from 'node:assert/strict';
import {createHash, randomUUID} from 'node:crypto';
import {readFileSync, readdirSync, mkdtempSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {deflateRawSync} from 'node:zlib';

const sha256 = data => createHash('sha256').update(data).digest('hex');
const note = (page, text) => page.locator('#note').filter({hasText: text}).waitFor().catch(async error => {
  throw new Error(`expected "${text}", read "${await page.innerText('#note')}"`, {cause: error});
});
const setSHA = async (origin, page) => (await page.request.get(origin + '/config.txt')).headers()['x-configsha256'];
const put = (origin, page, name, buffer, headers = {}) => page.request.post(origin + '/edit', {
  headers: {'X-IotaWatt-Request': '1', ...headers}, multipart: {file: {name, mimeType: 'text/plain', buffer: Buffer.from(buffer)}}});

// The page may only talk to the documented routes. Anything else, above all a
// page asset that a card could supply, fails.
const routes = /^\/(?:recovery(?:\/login)?|login|api\/v1\/info|status|list|edit|config\.txt|command|update\/(?:mode|upload)|iotawatt\/iotamsgs\.txt)$/;
async function open(browser, origin, visit, {path = '/recovery', any = false, ...options} = {}) {
  const context = await browser.newContext({serviceWorkers: 'block', ...options});
  try {
    const page = await context.newPage();
    const failures = [], requests = [], asked = [];
    page.setDefaultTimeout(8000);
    page.on('pageerror', error => failures.push(`page error: ${error.message}`));
    // Failed statuses are expected below. A blocked script, style or fetch isn't.
    page.on('console', msg => { if (msg.type() === 'error' && !/^Failed to load resource/.test(msg.text())) failures.push(msg.text()); });
    page.on('dialog', dialog => { asked.push(dialog.message()); return dialog.accept().catch(() => {}); });
    page.on('request', request => {
      const url = new URL(request.url());
      if (url.protocol === 'data:' || url.protocol === 'blob:') return;
      requests.push(`${request.method()} ${url.pathname}${url.search}`);
      const stored = /^\/(?:themes|backup)\//.test(url.pathname) && url.search === '?download=true';
      if (url.origin !== origin || (!any && !routes.test(url.pathname) && !stored)) failures.push(`request ${url.pathname}`);
      if (/^(?:POST|DELETE)$/.test(request.method()) && request.headers()['x-iotawatt-request'] !== '1') failures.push('unconfirmed write');
    });
    const reply = await page.goto(origin + path);
    if (path === '/recovery') {
      assert.equal(reply.request().redirectedFrom(), null);
      await page.locator('#health dt').first().waitFor();
      await page.waitForLoadState('networkidle');
    }
    await visit(page, {requests, asked, reply});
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
      assert.equal(await page.locator('img, #installed script').count(), 0);
      await page.getByRole('button', {name: 'Verify: hostile'}).click();
      await note(page, 'index.htm is damaged');
    }],
    ['mains-72', 'broken-sdwebui', async page => {
      assert.ok(await page.isVisible('#builtin'));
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
    await open(browser, origin, async page => {
      page.on('response', r => { if (r.status() === 401) denied.push(r.url()); });
      assert.ok(await page.isVisible('#viewer') && await page.isHidden('#repairs'));
      assert.equal(await page.locator('input[type=password]').count(), 0);
      await page.reload();
      await page.locator('#health dt').first().waitFor();
      await page.waitForLoadState('networkidle');
      assert.deepEqual(denied, [], 'a viewer must not be challenged');
      await page.click('text=Log in as admin');
      await page.locator('#repairs').waitFor();
      assert.equal(page.url(), origin + '/recovery');
      assert.ok(await page.isHidden('#viewer') && await page.isVisible('#firmware'));
      await page.selectOption('#mode', 'unsigned');
      await page.click('#apply');
      await note(page, 'Signature check changed');
      assert.match(await page.innerText('#policy'), /unsigned/);
      await page.setInputFiles('#image', {name: 'x.bin', mimeType: 'application/octet-stream', buffer: Buffer.from('x')});
      await page.click('#flash');
      await note(page, 'Failed: Image rejected');
      for (const [to, end] of [['//evil.example/', '/recovery'], ['/command?restart', '/recovery'], ['/themes/template/', '/themes/template/']]) {
        const landed = page.waitForResponse(r => r.url() === origin + end && r.ok());
        await page.goto(`${origin}/recovery/login?to=${encodeURIComponent(to)}`);
        await landed;
        assert.equal(new URL(page.url()).pathname, end);
        if (end === '/recovery') await page.waitForLoadState('networkidle');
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
        await put(origin, page, '/backup/keep.txt', 'mine');
        const before = JSON.parse(await read());
        await page.getByRole('button', {name: 'Make default: board'}).click();
        await note(page, 'board is now the default theme');
        before.device.theme = 'board';
        assert.deepEqual(JSON.parse(await read()), before);
        const sentinels = JSON.stringify(JSON.parse(readFileSync(join(themes, '_fixtures/config-sentinels.json'))));
        assert.ok(sentinels.includes('future') && (await read()).includes('future'));
        const list = await (await page.request.get(origin + '/list?dir=/backup')).json();
        const copies = list.map(f => f.name).filter(n => n.startsWith('config-'));
        assert.equal(copies.length, 5);
        assert.equal(copies.filter(n => !n.startsWith('config-2099')).length, 1);
        assert.ok(list.some(f => f.name === 'keep.txt'));
        assert.equal(await page.evaluate(() => localStorage.length + sessionStorage.length), 0);

        await page.click('#builtin');
        await note(page, 'no longer uses files from the SD card');

        // A failed backup asks before going on.
        await page.click('#open');
        await note(page, 'Loaded config.txt');
        await page.route('**/edit', route => /backup/.test(route.request().postData()) ? route.fulfill({status: 500, body: 'Upload write failed'}) : route.continue());
        await page.fill('#text', other);
        await page.click('#save');
        await note(page, /^Saved\.$/);
        assert.match(asked.at(-1), /backup failed: Upload write failed/i);
        await page.unroute('**/edit');
        await page.click('#restart');
        await note(page, 'Restarting');
        await page.waitForEvent('load', {timeout: 12000});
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
        [build(m => m, {'a.bin': Buffer.alloc(200000), 'b.bin': Buffer.alloc(200000)}), 'does not match its file list'], // within limits
        [Buffer.alloc((1 << 20) + 1), 'The package is too large'],
        [build(m => m, {'extra.js': Buffer.from('x')}), 'does not match its file list'],
        [build(m => m, {'pad55.txt': Buffer.alloc(55)}), 'does not match its file list'],
        [build(m => ({...m, id: 'recovery'})), 'unknown schema or id'],
        [build(m => ({...m, api: {min: 2, max: 3}})), 'made for another API version'],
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
        const both = await Promise.all([api.info(), api.get('/status?device')]); // the server rejects overlap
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

export async function recovery(browser, preview, themes, shots) {
  const theme = join(themes, '_template');
  await states(browser, preview, theme, shots);
  await access(browser, preview, theme, randomUUID());
  await configuration(browser, preview, theme, themes);
  await packages(browser, preview, theme, themes);
  await keyboard(browser, preview, theme);
  await library(browser, preview, theme);
}
