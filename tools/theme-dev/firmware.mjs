// Tools / Firmware and Files in a real browser. firmware_mock.py plays the meter.
import assert from 'node:assert/strict';
import {replay} from './replay.mjs';
import {createHash, generateKeyPairSync, randomUUID} from 'node:crypto';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {gzipSync} from 'node:zlib';
import {make} from './firmware-image.mjs';

const home = '/themes/board/#/tools/', username = 'admin';
const button = (page, name) => page.getByRole('button', {name, exact: true});
const says = (page, text) => page.locator('.to-status', {hasText: text}).first().waitFor({timeout: 30000});
const bin = (options, name = 'fw.bin') => ({name, mimeType: 'application/octet-stream', buffer: make(options)});
// What the page sent that changes something.
function writes(page) {
  const seen = [];
  page.on('request', request => {
    const url = new URL(request.url());
    if (!['GET', 'HEAD'].includes(request.method()) || url.pathname === '/command') seen.push({path: request.method() + ' ' + url.pathname + url.search, body: request.postData() ?? ''});
  });
  return seen;
}
const yes = async (page, name) => { await page.locator('dialog').getByRole('button', {name, exact: true}).click(); };

async function firmware(browser, preview, folder, boardPage) {
  const [password] = [randomUUID()], digest = [username, password].join(':');
  const meter = visit => preview(folder, 'mains-72', null, origin => boardPage(browser, origin, async page => {
    const sent = writes(page);
    await page.goto(origin + '/recovery/login?to=' + encodeURIComponent(home + 'update'));
    await page.locator('.to-facts', {hasText: 'Runs now'}).waitFor();
    await visit(page, sent, origin);
  }, {origin, username, password}), digest, 'files');
  const input = page => page.getByLabel('Firmware file', {exact: true});

  await meter(async (page, sent, origin) => {
    const all = [];
    page.on('request', r => all.push(`${r.method()} ${r.url().slice(origin.length)}`));
    // Refused here, before a byte leaves this computer.
    const bad = make({signer: 'R'});
    bad[6000] ^= 1;
    for (const [file, why] of [[{...bin(), buffer: bad}, 'damaged'], [{...bin(), buffer: Buffer.from('PK')}, 'isn’t a firmware file'], [bin(), 'not signed'], [bin({stamp: false}), 'no build number']]) {
      await input(page).setInputFiles(file);
      await says(page, why);
      await button(page, 'Install…').click();
      assert.equal(await page.locator('dialog').count(), 0);
    }
    assert.deepEqual(sent, []);
    // Refused by the meter: an older build. Then again with the permission.
    await input(page).setInputFiles(bin({signer: 'R', build: 'older001', epoch: 1600000000}));
    await page.locator('.to-facts', {hasText: 'older001'}).waitFor();
    await button(page, 'Install…').click();
    assert.match(await page.locator('dialog').innerText(), /Install build older001[^]*If the power fails[^]*USB cable/);
    await yes(page, 'Cancel');
    assert.deepEqual(sent, []);
    await button(page, 'Install…').click();
    await yes(page, 'Install');
    await says(page, 'Not installed. It is older than the firmware that runs.');
    assert.deepEqual(sent.map(r => r.path), ['POST /update/upload']);
    await button(page, 'Close').click();
    await page.getByRole('checkbox', {name: /^Allow an older build/}).first().check();
    // While it runs nothing else can start: not here, not in another tab, not a restart.
    let go;
    const held = new Promise(done => { go = done; });
    await page.route(origin + '/update/upload?older=yes', async route => { await held; await route.continue(); });
    await button(page, 'Install…').click();
    await yes(page, 'Install');
    await page.getByRole('progressbar', {name: 'Upload'}).waitFor();
    assert.ok(await page.locator('.su-columns').evaluate(node => node.inert));
    await page.evaluate(() => { location.hash = '#/tools/restart'; });
    await page.getByText('The meter is being updated').waitFor();
    assert.equal(await button(page, 'Restart…').count(), 0);
    assert.ok(Number(await page.evaluate(() => localStorage.getItem('sf.install'))) > 0, 'other tabs are not told');
    await page.getByRole('link', {name: 'See how far it is'}).click();
    go();
    await says(page, 'Installed. The meter restarted and runs build older001, the one that was sent.');
    // The last thing before the file is a question that only an admin gets answered.
    assert.equal(all[all.findIndex(r => r.startsWith('POST /update/upload')) - 1], 'GET /status?passwords');
    assert.equal(await page.evaluate(() => localStorage.getItem('sf.install')), null);
    assert.equal(sent.length, 2);
  });

  // The file on the disk changes after it was checked. What was checked is sent.
  await meter(async page => {
    const temp = mkdtempSync(join(tmpdir(), 'image-')), path = join(temp, 'fw.bin');
    try {
      writeFileSync(path, make({signer: 'R', build: 'first001'}));
      await input(page).setInputFiles(path);
      await page.locator('.to-facts', {hasText: 'first001'}).waitFor();
      writeFileSync(path, make({signer: 'R', build: 'second02', size: 12288}));
      await button(page, 'Install…').click();
      await yes(page, 'Install');
      await says(page, 'Installed. The meter restarted and runs build first001');
    } finally { rmSync(temp, {recursive: true}); }
  });

  // Another tab of this browser is at it.
  await meter(async (page, sent) => {
    // An empty frame is another document of this browser, like a second tab.
    const set = age => page.evaluate(age => {
      const frame = document.querySelector('#second') ?? document.body.appendChild(Object.assign(document.createElement('iframe'), {id: 'second'})), store = frame.contentWindow.localStorage;
      if (age === null) store.removeItem('sf.install'); else store.setItem('sf.install', Date.now() - age);
    }, age);
    // A page that is open already, with a question on it.
    await input(page).setInputFiles(bin({signer: 'R', build: 'wait0001'}));
    await page.locator('.to-facts', {hasText: 'wait0001'}).waitFor();
    await button(page, 'Install…').click();
    await page.locator('dialog').waitFor();
    await set(0);
    await page.getByText('Another tab installs firmware').waitFor();
    await page.locator('dialog').waitFor({state: 'detached'}); // it goes a moment after it closes
    assert.ok(await page.locator('.to-stack > .su-columns').isHidden());
    await set(null);
    await button(page, 'Install…').waitFor();
    // The other tools wait too, also when they were open before.
    await page.evaluate(() => { location.hash = '#/tools/restart'; });
    await button(page, 'Restart…').waitFor();
    await set(0);
    await page.getByText('Another tab installs firmware, or waits').waitFor();
    assert.equal(await button(page, 'Restart…').count(), 0);
    await page.evaluate(() => { location.hash = '#/tools/files'; });
    await page.waitForTimeout(200);
    assert.equal(await page.locator('.to-files').count(), 0);
    // Setup too, and what was typed there stays.
    await set(null);
    const setup = hash => page.evaluate(to => { location.hash = '#/setup/' + to; }, hash), title = page.getByLabel('Name', {exact: true}), review = button(page, 'Review and save');
    await setup('inputs/0');
    await title.fill('Renamed');
    await review.click();
    await button(page, 'Save to the meter').waitFor();
    await set(0);
    await page.getByText('Another tab installs firmware, or waits').waitFor();
    assert.ok(!await button(page, 'Save to the meter').isVisible() && !await review.isVisible());
    await setup('passwords');
    await page.waitForTimeout(200);
    assert.equal(await page.locator('[data-pw]').count(), 0);
    await setup('inputs/0');
    await set(null);
    await review.waitFor();
    assert.equal(await title.inputValue(), 'Renamed');
    page.once('dialog', d => d.accept());
    await button(page, 'Discard').click();
    await review.waitFor({state: 'hidden'});
    // Opened only now, it waits and leaves the meter alone. Then it reads.
    const read = [];
    page.on('request', r => { if (r.url().endsWith('/tables.txt')) read.push(r.url()); });
    await page.evaluate(() => localStorage.setItem('sf.install', Date.now()));
    await page.reload();
    await page.getByText('Another tab installs firmware, or waits').waitFor();
    await page.waitForTimeout(700);
    assert.deepEqual(read, []);
    await set(null);
    await title.waitFor();
    assert.equal(read.length, 1);
    await page.evaluate(() => { location.hash = '#/tools/files'; });
    await page.locator('.to-files').waitFor();
    await set(0);
    await page.getByText('Another tab installs firmware, or waits').waitFor();
    // That tab was closed long ago.
    await set(95000);
    await page.locator('.to-files').waitFor();
    // It was closed before this page was opened, so nobody tells this one.
    for (const [place, shown, free] of [['files', 'Another tab installs firmware, or waits', '.to-files'], ['update', 'Another tab installs firmware', '.to-stack > .su-columns']]) {
      await page.evaluate(to => { location.hash = '#/tools/' + to; localStorage.setItem('sf.install', Date.now() - 86000); }, place);
      await page.reload();
      await page.getByText(shown).waitFor();
      await page.locator(free).waitFor();
    }
    assert.deepEqual(sent, []);
  });

  // The connection breaks. What the meter runs afterwards decides.
  // Playwright's own requests can't answer Digest, so an answer that gets lost is dropped in the page.
  const deaf = page => page.evaluate(() => {
    const {send} = XMLHttpRequest.prototype;
    XMLHttpRequest.prototype.send = function(body) { XMLHttpRequest.prototype.send = send; const {onerror} = this; this.onload = () => { window.dropped = true; onerror(); }; return send.call(this, body); };
  });
  const lose = (page, origin, arrives) => arrives ? deaf(page) : page.route(origin + '/update/upload', route => route.abort('connectionreset'), {times: 1});
  const start = async (page, options) => { await input(page).setInputFiles(bin({signer: 'R', ...options})); await page.locator('.to-facts', {hasText: 'Made on'}).filter({hasText: options.build}).waitFor(); await button(page, 'Install…').click(); await yes(page, 'Install'); };
  await meter(async (page, sent, origin) => {
    await lose(page, origin, false);
    await start(page, {build: 'lost0001'});
    await says(page, 'Waiting for the meter to restart');
    await says(page, 'Not installed. The connection broke on the way. The meter has not restarted');
    await button(page, 'Close').click();
    await lose(page, origin, true);
    await start(page, {build: 'lost0002'});
    await says(page, 'Installed. The meter restarted and runs build lost0002');
    assert.ok(await page.evaluate(() => window.dropped));
    assert.equal(sent.length, 2, 'nothing is sent twice by itself');
    // The same build again, and no answer: that it restarted does not say why.
    await page.reload();
    await deaf(page);
    await start(page, {build: 'lost0002'});
    await says(page, 'this page can’t tell whether it was installed again');
    assert.equal(await page.locator('.to-install .to-status').getAttribute('data-level'), 'warn');
    await button(page, 'Close').click();
  });
  // It never answers: not known, and no second install until it does.
  await meter(async (page, sent, origin) => {
    await page.clock.install();
    let gone = false;
    await page.route(origin + '/status?stats', async route => gone || await page.evaluate(() => window.dropped) ? (gone = true, route.abort('connectionrefused')) : route.continue());
    await deaf(page);
    await start(page, {build: 'dark0001'});
    const unknown = page.locator('.to-status', {hasText: 'It is not known whether the firmware was installed.'});
    for (let i = 0; i < 90 && !await unknown.count(); i++) { await page.clock.fastForward(4000); await new Promise(done => setTimeout(done, 60)); }
    await unknown.waitFor();
    assert.doesNotMatch(await page.locator('.to-install').innerText(), /Not installed|Installed\./);
    assert.ok(await button(page, 'Install…').isDisabled());
    // Nothing else that changes the meter until that is settled. The messages may help.
    const go = hash => page.evaluate(to => { location.hash = '#/tools/' + to; }, hash);
    for (const name of ['restart', 'files', 'wifi', 'backup']) { await go(name); await page.getByText('The last update is not settled').waitFor(); }
    for (const name of ['inputs/0', 'passwords']) {
      await page.evaluate(to => { location.hash = '#/setup/' + to; }, name);
      await page.getByText('The last update is not settled').waitFor();
      assert.equal(await page.locator('.su input').count(), 0);
    }
    await page.unrouteAll({behavior: 'wait'});
    await go('messages');
    await page.getByRole('searchbox').waitFor();
    // Loading the page again, long after its last sign of life, does not lose it.
    await page.clock.fastForward(200000);
    await go('restart');
    await page.reload();
    await page.getByText('The last update is not settled').waitFor();
    assert.equal(await button(page, 'Restart…').count(), 0);
    await page.getByRole('link', {name: 'See how far it is'}).click();
    await says(page, 'It is not known how the last update ended.');
    assert.ok(await button(page, 'Install…').isDisabled());
    await button(page, 'Look again').click();
    for (let i = 0; i < 20 && !await page.locator('.to-status', {hasText: 'runs build dark0001'}).count(); i++) { await page.clock.fastForward(4000); await new Promise(done => setTimeout(done, 100)); }
    await says(page, 'Installed. The meter restarted and runs build dark0001');
    assert.equal(await page.evaluate(() => localStorage.length && (localStorage.getItem('sf.install') ?? localStorage.getItem('sf.install.open'))), null);
    assert.equal(sent.length, 1);
    await go('restart');
    await button(page, 'Restart…').waitFor();
  });

  // An answer that never says how it ended must not lock Setup and Tools for good.
  await meter(async (page, sent, origin) => {
    const open = {name: 'fw.bin', before: 'mock', was: 1583, mark: '2a', wanted: 'other001', installed: true};
    let stats;
    await page.route(origin + '/status?stats', route => stats ? route.fulfill({json: {stats}}) : route.abort('connectionrefused'));
    const again = async () => {
      await page.evaluate(open => { location.hash = '#/tools/update'; localStorage.setItem('sf.install.open', JSON.stringify(open)); }, open);
      await page.clock.resume();
      await page.reload();
      await says(page, 'It is not known how the last update ended.');
    };
    const look = async text => {
      await button(page, 'Look again').click();
      for (let i = 0; i < 90 && !await page.locator('.to-status', {hasText: text}).count(); i++) { await page.clock.fastForward(4000); await new Promise(done => setTimeout(done, 60)); }
      await says(page, text);
    };
    const free = async () => {
      assert.equal(await page.evaluate(() => localStorage.getItem('sf.install.open')), null);
      await page.evaluate(() => { location.hash = '#/tools/restart'; });
      await button(page, 'Restart…').waitFor();
    };
    await page.clock.install();
    stats = {runseconds: 5000, version: '02_08_02'};
    await again();
    await look('Its firmware does not report its build, only the version 02_08_02');
    await free();
    stats = {pressure_degraded: 1};
    await again();
    await look('it is short of memory and does not say which build');
    await free();
    // Nothing answers at all, but the reader sees that it works.
    stats = undefined;
    await again();
    await look('The meter has not answered for three minutes');
    const end = button(page, 'The meter runs again, end this…');
    await end.click();
    assert.match(await page.locator('dialog').innerText(), /not known whether fw\.bin was installed, or which firmware runs now/);
    await yes(page, 'Cancel');
    assert.ok(await button(page, 'Install…').isDisabled());
    await end.click();
    await yes(page, 'End it');
    await page.locator('.to-install').waitFor({state: 'hidden'});
    await free();
    assert.deepEqual(sent, []);
  });

  // From the card, by its path and from the Files page.
  await meter(async (page, sent, origin) => {
    const place = page.getByLabel('File on the card', {exact: true});
    await place.fill('/none.bin');
    await button(page, 'Install from the card…').click();
    await says(page, 'There is no such file on the card.');
    await place.fill('/iotawatt/auth.bin');
    await button(page, 'Install from the card…').click();
    await says(page, 'Enter the path of a .bin file');
    await place.fill('/data/raw.bin');
    await button(page, 'Install from the card…').click();
    await says(page, 'can’t be firmware');
    await page.goto(origin + home + 'files');
    await page.getByLabel('File to upload').setInputFiles(bin({signer: 'R', build: 'card0001'}, 'New.bin'));
    await says(page, '/new.bin is on the card');
    await button(page, 'Install new.bin').click();
    assert.equal(await place.inputValue(), '/new.bin');
    await button(page, 'Install from the card…').click();
    assert.match(await page.locator('dialog').innerText(), /can’t look into a file on the card/);
    await yes(page, 'Install');
    await says(page, 'Installed. The meter restarted and runs build card0001, the one that was sent.');
    assert.deepEqual(sent.map(r => r.path), ['POST /edit', 'POST /update/sd']);
    assert.equal(sent[1].body, 'path=%2Fnew.bin');
    // The same file again, and the answer gets lost. Nobody can tell, but it is over.
    await page.reload();
    await place.fill('/new.bin');
    await deaf(page);
    await button(page, 'Install from the card…').click();
    await yes(page, 'Install');
    await says(page, 'It is not known whether the firmware was installed. The connection broke, and the meter restarted with build card0001');
    assert.doesNotMatch(await page.locator('.to-install').innerText(), /Not installed/);
    assert.equal(await page.evaluate(() => localStorage.getItem('sf.install')), null);
    await button(page, 'Close').click();
    assert.ok(await button(page, 'Install from the card…').isEnabled());
  });

  // The rule. A private key never leaves this computer.
  await meter(async (page, sent) => {
    const {publicKey, privateKey} = generateKeyPairSync('rsa', {modulusLength: 2048}), pem = publicKey.export({type: 'spki', format: 'pem'}), print = createHash('sha256').update(publicKey.export({type: 'spki', format: 'der'})).digest('hex');
    const file = (text, name = 'own.pem') => ({name, mimeType: 'text/plain', buffer: Buffer.from(text)}), rule = name => page.getByRole('radio', {name}), change = button(page, 'Change the rule…'), box = page.getByLabel('Public key', {exact: true});
    await page.getByText('Only firmware signed by this project.').waitFor();
    await rule(/^Only signed with my key/).check();
    for (const type of ['pkcs8', 'pkcs1']) {
      await box.setInputFiles(file(privateKey.export({type, format: 'pem'})));
      await says(page, 'This looks like a private key. It was not sent.');
      assert.equal(await box.evaluate(node => node.files.length), 0);
      await change.click();
      await says(page, 'Choose your public key first.');
    }
    assert.deepEqual(sent, []);
    await box.setInputFiles(file(pem));
    await page.locator('.to-print', {hasText: print}).waitFor();
    await page.getByRole('checkbox', {name: /^Also accept/}).check();
    await change.click();
    assert.ok((await page.locator('dialog').innerText()).includes(print));
    await yes(page, 'Change the rule');
    await says(page, 'Changed. Only firmware signed with your key or by this project.');
    assert.equal(new URLSearchParams(sent[0].body).get('pem'), pem.trim());
    await page.getByText(`SHA-256 ${print}`).waitFor();
    // 15 minutes, with one question. A click on another rule while the meter
    // answers must not turn it into the lasting one.
    await rule(/^Any firmware, for 15 minutes/).check();
    let answer;
    const held = new Promise(done => { answer = done; });
    await page.route('**/update/mode', async route => { await held; await route.continue(); }, {times: 1});
    await change.click();
    await yes(page, 'Change the rule');
    await says(page, 'Changing the rule…');
    assert.ok(await rule(/^Any firmware, for good/).evaluate(node => Boolean(node.closest('[inert]'))), 'the rules can be changed meanwhile');
    await rule(/^Any firmware, for good/).evaluate(node => { node.checked = true; node.dispatchEvent(new Event('change')); });
    answer();
    await says(page, 'Changed. Any firmware, for at most 15 minutes');
    assert.ok(!sent.some(r => r.body.includes('persistent')), 'for good, without the second question');
    // Once more: the time starts again, so it has to be sent.
    let before = sent.length;
    await rule(/^Any firmware, for 15 minutes/).check();
    await change.click();
    await yes(page, 'Change the rule');
    await page.waitForFunction(() => !document.querySelector('.to-stack').hasAttribute('aria-busy'));
    assert.equal(sent.length, before + 1, 'said to be changed, but nothing was sent');
    // Meanwhile they are over, and this page doesn't know.
    await page.evaluate(() => fetch('/update/mode', {method: 'POST', headers: {'X-IotaWatt-Update': '1', 'X-IotaWatt-Request': '1'}, body: new URLSearchParams({mode: 'signed'})}));
    // For good, with a second one. No to that sends nothing.
    before = sent.length;
    await rule(/^Any firmware, for good/).check();
    await change.click();
    await yes(page, 'Change the rule');
    await page.getByText('Really for good?').waitFor();
    await yes(page, 'Cancel');
    await page.locator('.to-stack:not([aria-busy])').waitFor();
    assert.equal(sent.length, before);
    await change.click();
    await yes(page, 'Change the rule');
    await yes(page, 'Never check again');
    await says(page, 'Changed. Any firmware, also after a restart.');
    assert.equal(await rule(/^Any firmware, for 15 minutes/).count(), 0, 'it would be refused now');
    assert.match(sent.at(-1).body, /persistent=yes&confirm=unsigned/);
    await rule(/^Only from this project/).check();
    await change.click();
    await yes(page, 'Change the rule');
    await says(page, 'Changed. Only firmware signed by this project.');
    // A lost answer: the rule that is in force says what happened.
    await page.evaluate(() => {
      const real = window.fetch;
      window.fetch = async (...given) => { const reply = await real(...given); if (!String(given[0]).endsWith('/update/mode')) return reply; window.fetch = real; throw new TypeError('network'); };
    });
    await rule(/^Any firmware, for 15 minutes/).check();
    await change.click();
    await yes(page, 'Change the rule');
    await says(page, 'Changed. Any firmware, for at most 15 minutes');
  });

  // Opening the page costs the meter no statistics, also not with older firmware.
  await meter(async page => {
    const heavy = [];
    page.on('request', request => { if (/[?&]stats/.test(request.url())) heavy.push(request.url()); });
    const open = async () => { for (const [hash, ready] of [['restart', button(page, 'Restart…')], ['update', page.locator('.to-facts', {hasText: 'Runs now'})]]) { await page.evaluate(to => { location.hash = '#/tools/' + to; }, hash); await ready.waitFor(); } };
    await open();
    assert.deepEqual(heavy, []);
    await page.route('**/api/v1/info', route => route.fulfill({status: 404, body: 'Not found'}));
    await open();
    await page.locator('.to-facts', {hasText: 'Older firmware'}).waitFor();
    assert.deepEqual(heavy, []);
  });

  // A missing card and damaged files both read "locked". Only one of them needs advice about files.
  await meter(async (page, sent) => {
    for (const card of [false, true]) {
      await page.route('**/status?update&passwords', async route => route.fulfill({json: {...!card && {stats: {sd_ok: false}}, update_mode: 'locked', passwords: {admin: true}}}), {times: 1});
      await page.evaluate(() => { location.hash = '#/tools/restart'; });
      await button(page, 'Restart…').waitFor();
      await page.evaluate(() => { location.hash = '#/tools/update'; });
      await page.getByText(card ? 'on the SD card are missing or damaged' : 'the SD card is missing or not ready').waitFor();
      assert.equal(await page.getByText('Copy trust.a and trust.b').count(), Number(card));
      assert.ok(await button(page, 'Install…').isDisabled());
    }
    assert.deepEqual(sent, []);
  });

  // Without an admin password there is only a reason and a way out.
  await preview(folder, 'mains-72', null, origin => boardPage(browser, origin, async page => {
    const sent = writes(page);
    await page.goto(origin + home + 'update');
    await page.getByText('Set an admin password first').waitFor();
    assert.ok(await page.locator('.to-stack > .su-columns').isHidden());
    await page.getByRole('link', {name: 'Set a password'}).click();
    await button(page, 'Set the passwords').waitFor();
    assert.deepEqual(sent, []);
  }), null, 'files');
  console.log('C7 firmware: checked before it is sent, one at a time, proved by the build that comes back, no private key sent');
}

async function files(browser, preview, folder, boardPage) {
  await preview(folder, 'mains-72', null, origin => boardPage(browser, origin, async page => {
    const sent = writes(page), asked = [];
    // A size is a download that stops after its start. Nothing here may use HEAD:
    // the meter refuses every login for it.
    const times = [];
    page.on('request', request => {
      assert.notEqual(request.method(), 'HEAD');
      if (request.method() !== 'GET' || !request.url().endsWith('?download=true')) return;
      asked.push(decodeURIComponent(new URL(request.url()).pathname));
      times.push(Date.now());
    });
    const row = name => page.locator('.to-files li').filter({has: page.locator('.to-name', {hasText: new RegExp(`^${name.replaceAll('.', '\\.')}$`)})});
    const area = page.getByRole('textbox', {name: /^\//}), enter = async name => { await button(page, name).click(); await page.locator('.to-crumbs [aria-current]', {hasText: name}).waitFor(); };
    const other = (path, body) => page.evaluate(async ([path, body]) => { // someone else, past the page's queue
      for (;;) {
        const form = new FormData();
        form.append('file', new Blob([body]), path);
        const reply = body === null ? await fetch('/api/v1/remove?path=' + path, {method: 'POST', headers: {'X-IotaWatt-Request': '1'}}) : await fetch('/edit', {method: 'POST', body: form, headers: {'X-IotaWatt-Request': '1'}});
        if (reply.status !== 429) return reply.status;
        await new Promise(done => setTimeout(done, 40));
      }
    }, [path, body]);
    await page.goto(origin + home + 'files');
    // Sizes come one by one. Names are text, and what the meter needs is locked.
    await row('notes.txt').getByText('25 B').waitFor();
    await page.getByText('<b>odd name.txt', {exact: true}).waitFor();
    await row('tables.txt').getByText(/KB$/).waitFor();
    assert.ok(asked.length > 2 && times.every((t, i) => !i || t - times[i - 1] >= 240), 'no pause for the meter between the sizes');
    for (const name of ['iotawatt', 'themes', 'esp_spiffs']) { await row(name).getByText('Locked').waitFor(); assert.equal(await row(name).getByRole('button', {name: /^Delete/}).count(), 0); }
    // The meter checks the whole folder before it deletes anything.
    await button(page, 'Delete many').click();
    await yes(page, 'Delete');
    await says(page, /^Nothing deleted: over 100 files.*use a card reader\.$/);
    await enter('many');
    assert.equal(await page.locator('.to-files li').count(), 101);
    await button(page, 'SD card').click();
    await enter('iotawatt');
    await row('iotalog.log').getByText('4.9 KB').waitFor();
    assert.ok(!asked.includes('/iotawatt/auth.a'), 'a file nobody may read');
    assert.deepEqual(await page.getByRole('button', {name: /^Delete/}).evaluateAll(bs => bs.map(b => b.getAttribute('aria-label'))),
      ['Delete histlog.log.damaged-1797000001', 'Delete iotalog.log.damaged-1797000000']);
    assert.ok(await button(page, 'New folder…').isDisabled());

    // Only the admin's Status visit reads the saved logs. No other sizes.
    const lists = [];
    page.on('request', req => { const url = new URL(req.url()); if (url.pathname === '/list') lists.push(url.searchParams.get('dir')); });
    await page.goto(origin + '/themes/board/');
    await page.locator('#state.live').waitFor();
    assert.deepEqual(lists, []);
    asked.length = 0;
    await page.locator('.strip a[href="#/status"]').click();
    await page.locator('#page li', {hasText: '3 set-aside logs'}).filter({hasText: '1.5 MB'}).waitFor();
    assert.deepEqual(lists, ['/iotawatt', '/iotawatt/integrations']);
    assert.deepEqual(asked.sort(), ['/iotawatt/histlog.log.damaged-1797000001', '/iotawatt/integrations/Net.log.damaged-1797000002', '/iotawatt/iotalog.log.damaged-1797000000']);
    await page.locator('#page a[href="#/tools/files/iotawatt/integrations"]').click();
    const discard = button(page, 'Delete Net.log.damaged-1797000002');
    await discard.click();
    await yes(page, 'Cancel');
    assert.equal(sent.filter(r => r.path.includes('Net.log')).length, 0);
    await discard.click();
    await yes(page, 'Delete');
    await says(page, 'Net.log.damaged-1797000002 is deleted.');
    await row('Net.log').getByText('Locked').waitFor();

    // Edit: only what was typed changes, also the line ends stay.
    await button(page, 'SD card').click();
    await button(page, 'notes.txt').click();
    await area.waitFor();
    assert.equal(await area.inputValue(), 'first line\nsecond line\n');
    assert.ok(await button(page, 'Save').isDisabled());
    await area.fill('first line\nchanged\n');
    await button(page, 'Save').click();
    await says(page, 'Saved. The meter returned exactly what was sent.');
    const stored = path => page.evaluate(async path => { for (;;) { const reply = await fetch(path + '?download=true'); if (reply.status !== 429) return reply.ok ? reply.text() : null; await new Promise(done => setTimeout(done, 40)); } }, path);
    assert.equal(await stored('/notes.txt'), 'first line\r\nchanged\r\n');
    await row('notes.txt').getByText('21 B', {exact: true}).waitFor();
    // Someone else changed it since. Ask, and keep both versions until then.
    await area.fill('mine\n');
    assert.equal(await other('/notes.txt', 'theirs'), 200);
    await button(page, 'Save').evaluate(node => { node.click(); node.click(); });
    await page.getByText('Someone else changed this file').waitFor();
    await yes(page, 'Cancel');
    await says(page, 'Not saved. Your text is still here.');
    await page.waitForTimeout(600);
    assert.equal(await page.locator('dialog').count(), 0, 'the second click asks again after a no');
    assert.equal(await stored('/notes.txt'), 'theirs');
    await button(page, 'Read again').click();
    await row('notes.txt').getByText('6 B', {exact: true}).waitFor();
    // A visit to another page does not lose it.
    await page.evaluate(() => { location.hash = '#/tools/restart'; });
    await button(page, 'Restart…').waitFor();
    await page.evaluate(() => { location.hash = '#/tools/files'; });
    assert.equal(await area.inputValue(), 'mine\n');
    // The answer gets lost, but the card has it.
    await page.route(origin + '/edit', async route => { await replay(route); await route.abort('connectionreset'); }, {times: 1});
    await button(page, 'Save').click();
    await yes(page, 'Replace it with mine');
    await says(page, 'Saved. The meter returned exactly what was sent.');
    // It never arrived.
    await area.fill('mine again\n');
    await page.route(origin + '/edit', route => route.abort('connectionreset'), {times: 1});
    await button(page, 'Save').click();
    await says(page, 'Not saved. The connection broke, and the card has the old version.');
    assert.equal(await area.inputValue(), 'mine again\n');
    // Close waits for a save that is under way, and then has nothing to discard.
    let release;
    const saving = new Promise(done => { release = done; });
    await page.route(origin + '/edit', async route => { await saving; await route.continue(); }, {times: 1});
    const upload = page.waitForRequest(origin + '/edit');
    await button(page, 'Save').click();
    await upload;
    await button(page, 'Close').click();
    await page.waitForTimeout(200);
    assert.equal(await page.locator('dialog').count(), 0, 'Close offers to discard what is being saved');
    release();
    await area.waitFor({state: 'detached'});
    assert.equal(await stored('/notes.txt'), 'mine again\r\n');

    // JSON, a large file from its end, and something that is no text.
    await enter('data');
    await button(page, 'settings.json').click();
    await area.fill('{"a": }');
    await button(page, 'Save').click();
    await page.getByText('Save it all the same?').waitFor();
    await yes(page, 'Cancel');
    await button(page, 'Undo all changes').click();
    await row('big.csv').getByText(/KB$/).waitFor();
    await button(page, 'big.csv').click();
    await page.getByText(/^Only the end is shown/).waitFor();
    assert.match(await area.inputValue(), /8999,80982001\n$/);
    assert.ok(await area.evaluate(node => node.readOnly) && (await area.inputValue()).length <= 10000);
    assert.equal(await button(page, 'Save').count(), 0);
    assert.equal(await button(page, 'raw.bin').count(), 0, 'no editor for it');
    const [saved] = await Promise.all([page.waitForEvent('download'), button(page, 'Download raw.bin').click()]);
    assert.deepEqual(readFileSync(await saved.path()), Buffer.from(Array.from({length: 2048}, (_, i) => i & 255)));

    // New folder, new file, upload, delete.
    await button(page, 'New folder…').click();
    const make_ = page.locator('.to-new'), name = make_.getByRole('textbox');
    await name.fill('a.b');
    await button(page, 'Make the folder').click();
    await make_.getByText('A folder name can’t have a point.').waitFor();
    await name.fill('Sub');
    await name.press('Enter');
    await says(page, '/data/sub is there.');
    await enter('sub');
    await page.getByText('This folder is empty.').waitFor();
    await button(page, 'New text file…').click();
    await name.fill('note.txt');
    await name.press('Enter');
    await area.fill('hello');
    await button(page, 'Save').click();
    await row('note.txt').getByText('5 B').waitFor();
    await page.getByLabel('File to upload').setInputFiles({name: 'Note.TXT', mimeType: 'text/plain', buffer: Buffer.from('uploaded')});
    await page.getByText('Replace /data/sub/note.txt?').waitFor();
    await yes(page, 'Replace');
    await says(page, '/data/sub/note.txt is on the card, 8 B, and reads back the same.');
    // Too large to read back. Only a new version on the card counts, not the size.
    const large = (name, fill) => ({name, mimeType: 'application/octet-stream', buffer: Buffer.alloc(200000, fill)}), chooser = page.getByLabel('File to upload');
    await chooser.setInputFiles(large('two.bin', 1));
    await says(page, '/data/sub/two.bin is on the card, 195 KB.');
    asked.length = 0;
    await page.route(origin + '/edit', route => route.abort('connectionreset'), {times: 1});
    await chooser.setInputFiles(large('two.bin', 2));
    await yes(page, 'Replace');
    await says(page, '/data/sub/two.bin is not what was sent. Upload it again.');
    await row('two.bin').getByText('195 KB').waitFor();
    assert.deepEqual(asked, ['/data/sub/two.bin'], 'sizes that were known are asked again');
    await chooser.setInputFiles(large('two.bin', 2));
    await yes(page, 'Replace');
    await says(page, '/data/sub/two.bin is on the card, 195 KB.');
    // With a packed file next to it the meter shows that one, so nothing is proved.
    await chooser.setInputFiles({name: 'two.bin.gz', mimeType: 'application/gzip', buffer: gzipSync('x')});
    await says(page, '/data/sub/two.bin.gz is on the card');
    await chooser.setInputFiles(large('two.bin', 3));
    await yes(page, 'Replace');
    await says(page, 'This page couldn’t check whether it is stored as it was sent.');
    await chooser.setInputFiles({name: 'large.bin', mimeType: 'application/octet-stream', buffer: Buffer.alloc(1048577)});
    await says(page, 'the meter takes at most 1 MB');
    await button(page, 'data').click();
    await row('sub').getByRole('button', {name: 'Delete sub'}).click();
    assert.match(await page.locator('dialog').innerText(), /Everything in this folder goes with it/);
    // The answer gets lost. The card says that it is gone.
    await page.route('**/api/v1/remove*', async route => { await replay(route); await route.abort('connectionreset'); }, {times: 1});
    await yes(page, 'Delete');
    await says(page, '/data/sub is deleted.');
    assert.deepEqual([...new Set(sent.map(r => r.path.replace(/\?.*/, '')))].sort(), ['POST /api/v1/remove', 'POST /edit', 'PUT /edit']);
    // Setup is open with a change. New sensor models reach it, and the change stays.
    const go = hash => page.evaluate(to => { location.hash = to; }, hash), model = page.getByLabel('Model', {exact: true}), title = page.getByLabel('Name', {exact: true});
    await go('#/setup/inputs/0');
    await title.fill('Renamed');
    const tables = add => { const all = JSON.parse(readFileSync(new URL('../../SD/tables.txt', import.meta.url), 'utf8')); all.VT.push({model: add, cal: 12.34, phase: 1}); return JSON.stringify(all); };
    for (const [name, act] of [
      ['Edited-1', async () => { await button(page, 'tables.txt').click(); await area.fill(tables('Edited-1')); await button(page, 'Save').click(); await says(page, 'Saved. The meter returned exactly what was sent. The meter uses it'); await button(page, 'Close').click(); }],
      ['Uploaded-1', async () => { await page.getByLabel('File to upload').setInputFiles({name: 'tables.txt', mimeType: 'text/plain', buffer: Buffer.from(tables('Uploaded-1'))}); await yes(page, 'Replace'); await says(page, '/tables.txt is on the card'); }]]) {
      await go('#/tools/files');
      await page.locator('.to-crumbs').waitFor();
      if (await button(page, 'SD card').count()) await button(page, 'SD card').click();
      await row('tables.txt').waitFor();
      assert.equal(await row('tables.txt').getByRole('button', {name: /^Delete/}).count(), 0);
      await act();
      await go('#/setup/inputs/0');
      await model.waitFor();
      assert.ok((await model.locator('option').allInnerTexts()).some(text => text.includes(name)), `${name} is not offered`);
      assert.equal(await title.inputValue(), 'Renamed', 'the change in Setup is lost');
    }
    await go('#/tools/files');
    await page.locator('.to-crumbs').waitFor();
    await page.getByLabel('File to upload').setInputFiles({name: 'tables.txt', mimeType: 'text/plain', buffer: Buffer.from('{"VT": [')});
    await says(page, 'Not uploaded. The meter could not read its sensor models then.');
    await enter('data');

    // Gone before the list has come: nothing goes on behind the next page.
    let list;
    const slow = new Promise(done => { list = done; });
    await page.route('**/list?dir=*', async route => { await slow; await route.continue().catch(() => {}); }, {times: 1});
    await button(page, 'SD card').click();
    await says(page, 'Reading the folder…');
    asked.length = 0;
    await go('#/tools/restart');
    await button(page, 'Restart…').waitFor();
    list();
    await page.waitForTimeout(1500);
    assert.deepEqual(asked, []);
    await go('#/tools/files');
    await row('raw.bin').getByText('2.0 KB').waitFor();

    // The meter refuses: this page's list still has it.
    await page.route('**/api/v1/remove*', route => route.fulfill({status: 409, body: 'Unsafe SD delete'}), {times: 1});
    await row('raw.bin').getByRole('button', {name: 'Delete raw.bin'}).click();
    await yes(page, 'Delete');
    await says(page, /^Not deleted\. Unsafe SD delete\.$/);
    await row('raw.bin').waitFor();
  }), null, 'files');
  console.log('C7 files: sizes, locked files, line ends kept, conflicts, lost answers, the end of a large file');
}

// `smoke.mjs firmware files` runs one part alone.
export async function firmwareTrip(...args) {
  const only = process.argv[2] === 'firmware' && process.argv[3];
  if (only !== 'files') await firmware(...args);
  if (only !== 'install') await files(...args);
}
