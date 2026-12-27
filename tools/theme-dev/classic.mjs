// The classic UI in SD/: saves must hold what the person entered and nothing else.
// Every request is answered here, so nothing leaves the browser.
import {chromium} from 'playwright';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {join} from 'node:path';

const SD = join(import.meta.dirname, '../../SD'), origin = 'http://meter.test';
const start = {format: 2, timezone: 0, device: {name: 'Fixture', channels: 15, burden: [0, ...Array(14).fill(20)]},
  inputs: [{channel: 0, name: 'Volts', type: 'VT', model: 'generic', cal: 10, phase: 0},
    {channel: 1, name: 'Mains', type: 'CT', model: 'generic', turns: 2000, phase: 0, cal: 100}, ...Array(13).fill(null)],
  outputs: [{name: 'Imported', units: 'Wh', script: '@1'}, {name: 'Total', units: 'Watts', script: '@1'}],
  influxdb: {type: 'influxdb', revision: 3, postInterval: 10, bulksend: 1, url: 'http://192.0.2.10:8086', database: 'iotawatt',
    tagset: [], outputs: [{name: 'Mains', units: 'Watts', script: '@1'}]}};

async function open(browser, access, visit, {burden = () => ({json: [0, ...Array(14).fill(24)]}), from = start, first = '#divStatus', wait = 5000} = {}) {
  const page = await browser.newPage(), asked = [], sent = [], faults = [];
  let config = structuredClone(from), answer = true, gate = Promise.resolve();
  const saves = [];
  page.setDefaultTimeout(5000);
  page.on('pageerror', error => faults.push(error.message));
  page.on('dialog', dialog => { asked.push(dialog.message()); return answer ? dialog.accept() : dialog.dismiss(); });
  await page.route('**/*', route => {
    const request = route.request(), {pathname} = new URL(request.url());
    if (new URL(request.url()).origin !== origin) { faults.push('external request'); return route.abort(); }
    if (pathname === '/config.txt') return gate.then(() => route.fulfill({json: config, headers: {'X-configSHA256': 'x'}}));
    if (pathname === '/esp_spiffs/config/device/burden.txt') { const reply = burden(); return reply ? route.fulfill(reply) : route.abort(); }
    if (pathname === '/status') return route.fulfill({json: {passwords: access, inputs: [], outputs: [], stats: {version: '26_12_00', runseconds: 9, stack: 20000, cyclerate: 600, chanrate: 30, frequency: 60}}});
    if (pathname === '/auth') { sent.push(JSON.parse(Buffer.from(request.postData(), 'base64'))); return route.fulfill({body: 'Passwords reset.'}); }
    if (pathname === '/edit') {
      const body = JSON.parse(/\r\n\r\n([^]*)\r\n--/.exec(request.postData())[1]);
      saves.push(body);
      if (!Array.isArray(body)) config = body; // else the burden values
      return route.fulfill({body: 'OK'});
    }
    const name = pathname === '/' ? 'index.htm' : pathname.slice(1);
    return route.fulfill({body: readFileSync(join(SD, name)), contentType: {htm: 'text/html', js: 'text/javascript', css: 'text/css'}[name.split('.').pop()] ?? 'text/plain'});
  });
  try {
    await page.goto(origin + '/');
    await page.locator(first).waitFor({timeout: wait});
    const menu = async (group, name) => {
      await page.getByRole('button', {name: group, exact: true}).click();
      await page.getByRole('link', {name, exact: true}).click();
    };
    // say(false) answers questions with Cancel. slow() holds back the next answers to /config.txt.
    const say = yes => { answer = yes; }, slow = () => { let go; gate = new Promise(done => { go = done; }); return go; };
    await visit({page, menu, asked, sent, saves, say, slow});
    assert.deepEqual(faults, []);
  } finally { await page.close(); }
}

const browser = await chromium.launch({executablePath: process.env.CHROMIUM_PATH});
try {
  const locked = {admin: true, user: true, localAccess: false, readMode: 'open'};
  // Pairs, because the private data check reads such names as credentials.
  // POST /auth takes an empty newadmin as "remove both passwords".
  const passwords = (access, act) => open(browser, access, async t => {
    await t.menu('Setup', 'Passwords');
    if (access.admin) {
      await t.page.locator('#oldAdminPwd').fill('current');
      await t.page.getByRole('button', {name: 'Validate Current Password'}).click();
      await t.page.locator('#newAdminPwd').waitFor();
      t.sent.length = 0;
    }
    await act(t);
  });
  const save = page => page.locator('#pwdSave').click(), fields = sent => sent.map(Object.entries);
  await passwords(locked, async ({page, sent}) => {
    await page.locator('#localAccess').check();
    await save(page);
    assert.deepEqual(fields(sent), [[['oldadmin', 'current'], ['readMode', 'lan']]], 'LAN access alone must not touch the passwords');
  });
  await passwords(locked, async ({page, sent}) => {
    await page.locator('#newUserPwd').fill('reader');
    await save(page);
    assert.deepEqual(fields(sent), [[['oldadmin', 'current'], ['newadmin', 'current'], ['newuser', 'reader']]], 'a user password alone keeps the admin password and read access');
  });
  await passwords(locked, async ({page, sent, asked}) => {
    await page.locator('#newAdminPwd').fill('other');
    await save(page);
    assert.deepEqual(fields(sent), [[['oldadmin', 'current'], ['newadmin', 'other'], ['newuser', '']]]);
    assert.match(asked.at(-1), /user password/);
  });
  await passwords(locked, async ({page, sent, asked}) => {
    await page.locator('#pwdRemove').check();
    await save(page);
    assert.deepEqual(fields(sent), [[['oldadmin', 'current'], ['newadmin', ''], ['newuser', '']]]);
    assert.match(asked.at(-1), /Remove both passwords/);
  });
  await passwords({admin: false}, async ({page, sent, asked}) => {
    await page.locator('#newUserPwd').fill('reader');
    await save(page);
    assert.deepEqual(sent, []);
    assert.match(asked.at(-1), /admin password/);
    await page.locator('#newAdminPwd').fill('first');
    await page.locator('#localAccess').check();
    await save(page);
    assert.deepEqual(fields(sent), [[['newadmin', 'first'], ['newuser', 'reader'], ['readMode', 'lan']]]);
  });
  // The device keeps its read mode without passwords, and doesn't report it.
  await passwords({admin: false}, async ({page, sent}) => {
    await page.locator('#newAdminPwd').fill('first');
    await save(page);
    assert.deepEqual(sent.map(request => request.readMode), ['login'], 'reading could stay open');
  });
  // A browser can fill in a login without a key stroke, also one the pattern refuses.
  for (const [state, name] of [[locked, '#newAdminPwd'], [locked, '#newUserPwd'], [{admin: false}, '#newAdminPwd']]) {
    await passwords(state, async ({page, sent, asked, say}) => {
      for (const box of ['#newAdminPwd', '#newUserPwd']) assert.equal(await page.locator(box).getAttribute('autocomplete'), 'new-password');
      const fill = text => page.locator(name).evaluate((box, value) => { box.value = value; }, text);
      await page.locator('#localAccess').check();
      await fill('filled');
      say(false);
      await save(page);
      assert.match(asked.at(-1) ?? '', /^Set a new (admin|user) password\?.*your browser filled it in/);
      await fill('not valid €');
      const before = asked.length;
      await page.evaluate(() => pwdSave());
      assert.equal(asked.length, before);
      assert.deepEqual(sent, [], 'a password nobody typed was sent');
      await fill('');
      await page.evaluate(() => pwdCheck());
      await save(page);
      assert.deepEqual(sent.map(request => request.readMode), ['lan']);
    });
  }
  await open(browser, locked, async ({page, menu}) => {
    await menu('Setup', 'Passwords');
    assert.equal(await page.locator('#oldAdminPwd').getAttribute('autocomplete'), 'current-password');
  });
  console.log('Classic passwords: only what was asked for is changed');

  // Cancel, then a save before the config was read again.
  const cancel = act => open(browser, {admin: false}, async t => {
    const go = t.slow();
    await act(t);
    await t.page.evaluate(() => uploadConfig());
    await t.page.waitForTimeout(100);
    assert.deepEqual(t.saves.at(-1), {...start, device: {...start.device, burden: t.saves.at(-1).device.burden}}, 'a cancelled change was saved');
    assert.equal(t.saves.at(-1).device.burden[1], 20);
    go();
  }, {burden: () => ({json: start.device.burden})});
  for (const kind of ['InfluxDB_v1', 'Emoncms', 'PVoutput']) {
    await cancel(async ({page, menu}) => {
      await menu('Setup', 'Data uploaders');
      await page.locator('#serverType').selectOption(kind);
      if (kind === 'InfluxDB_v1') await page.locator('#serverURL').fill('http://203.0.113.9:8086');
      await page.locator('#serverCancel').click();
    });
  }
  await cancel(async ({page, menu}) => {
    await menu('Setup', 'Inputs');
    await page.evaluate(() => inputEdit(1));
    await page.locator('#inputName').fill('Other');
    await page.locator('#inputName').blur();
    await page.locator('#inputEditCancel').click();
  });
  await cancel(async ({page, menu}) => {
    await menu('Setup', 'Burden resistors');
    await page.locator('#burdenTable input').nth(1).fill('33');
    await page.locator('#burdenCancel').click();
  });
  console.log('Classic forms: Cancel undoes at once');

  await open(browser, {admin: false}, async ({page, menu, saves}) => {
    // Change an uploader, leave by the menu, then save something else.
    await menu('Setup', 'Data uploaders');
    await page.locator('#serverType').selectOption('InfluxDB_v1');
    await page.locator('#serverURL').fill('http://203.0.113.9:8086');
    await menu('Setup', 'Data uploaders');
    await page.locator('#serverType').selectOption('Emoncms');
    await menu('Setup', 'Outputs');
    const edit = name => page.locator('#outputTable tr', {hasText: name}).getByRole('button').click();
    await edit('Imported');
    assert.equal(await page.locator('#calcUnits').inputValue(), 'Wh');
    await page.locator('#calcSave').click();
    await page.locator('#outputTable').waitFor();
    assert.deepEqual(saves.at(-1).influxdb, start.influxdb, 'a discarded change was saved');
    assert.equal(saves.at(-1).emoncms, undefined, 'a discarded uploader was saved');
    assert.deepEqual(saves.at(-1).outputs, start.outputs, 'the unit of an output changed');
    // A save counts as the new starting point: discarding later keeps it.
    await edit('Total');
    await page.locator('#calcName').fill('Whole');
    await page.locator('#calcSave').click();
    await menu('Setup', 'Data uploaders');
    await page.locator('#serverType').selectOption('InfluxDB_v1');
    await page.locator('#serverDb').fill('other');
    await menu('Setup', 'Outputs');
    assert.match(await page.locator('#outputTable').innerText(), /Whole/);
    await edit('Whole');
    await page.locator('#calcSave').click();
    assert.deepEqual(saves.at(-1).outputs.map(o => o.name), ['Imported', 'Whole']);
    assert.equal(saves.at(-1).influxdb.database, 'iotawatt');
    await menu('Setup', 'Integrators');
    await page.locator('#integratorsTable').getByRole('button', {name: 'add'}).click();
    await page.locator('#calcName').fill('Net');
    await page.keyboard.press('Tab');
    await page.locator('#calcSave').click();
    assert.equal(saves.at(-1).integrators[0].units, 'Wh');
  });
  console.log('Classic forms: discarded changes stay discarded and a Wh output stays Wh');

  // The values on the board live in flash. Setup leaves them out of the
  // configuration. They are never guessed: 24 instead of 20 is 17 % off.
  const flash = [0, ...Array(14).fill(20)], bare = structuredClone(start), nobody = {admin: false};
  delete bare.device.burden;
  const board = page => page.evaluate(() => config.device.burden);
  await open(browser, nobody, async ({page, menu, saves}) => {
    assert.deepEqual(await board(page), flash);
    await page.waitForTimeout(200);
    assert.deepEqual(saves, [], 'opening the page saved guessed values');
    await menu('Setup', 'Inputs');
    assert.equal(await page.evaluate(() => config.inputs[1].cal), 100);
  }, {from: bare, burden: () => ({json: flash})});
  // Refused or cut once: asked again.
  for (const fault of [{status: 503, body: 'Busy'}, {status: 429}, null]) {
    let count = 0;
    await open(browser, nobody, async ({page, saves}) => {
      assert.deepEqual([await board(page), count, saves], [flash, 2, []]);
    }, {from: bare, burden: () => count++ ? {json: flash} : fault});
  }
  // Cut off is no answer either.
  for (const cut of ['', '[0,2', '{}']) {
    let count = 0;
    await open(browser, nobody, async ({page, saves}) => {
      assert.deepEqual([await board(page), count, saves], [flash, 2, []], cut);
    }, {from: bare, burden: () => ({body: count++ ? JSON.stringify(flash) : cut})});
  }
  const menuOff = page => page.locator('#iotanav a[data-section=burden]').evaluate(a => a.classList.contains('disabled'));
  // Not readable at all: say so, save nothing, and offer to try again.
  let dead = true;
  await open(browser, nobody, async ({page, menu, saves}) => {
    assert.match(await page.innerText('#panicList'), /burden/);
    await page.evaluate(() => uploadConfig());
    await page.waitForTimeout(200);
    assert.deepEqual(saves, []);
    assert.ok(await menuOff(page));
    dead = false;
    await page.getByRole('button', {name: 'Try again'}).click();
    await page.locator('#divStatus').waitFor();
    assert.ok(!await menuOff(page));
    await menu('Setup', 'Burden resistors');
    assert.equal(await page.locator('#burdenTable input').nth(1).inputValue(), '20');
  }, {from: bare, burden: () => dead ? {status: 503, body: 'Busy'} : {json: flash}, first: '#panicMessageDiv'});
  // Nothing in flash, or damaged there: the meter uses the list in the configuration,
  // else 24. That is shown as assumed, and stored only from its own page.
  for (const answer of [{status: 404, body: 'Not Found'}, {body: ''}, {body: '[0,2'}, {body: '{}'}]) {
    await open(browser, nobody, async ({page, saves}) => assert.deepEqual([await board(page), saves], [start.device.burden, []]), {burden: () => answer, wait: 8000});
    // No channels and an old format too: these are written at once, as ever.
    const old = structuredClone(bare);
    delete old.device.channels;
    await open(browser, nobody, async ({page, menu, saves}) => {
      assert.deepEqual(await board(page), [0, ...Array(14).fill(24)]);
      await menu('Setup', 'Outputs');
      await page.locator('#outputTable tr', {hasText: 'Total'}).getByRole('button').click();
      await page.locator('#calcSave').click();
      await page.locator('#outputTable').waitFor();
      assert.equal(saves.length, 2);
      for (const saved of saves) assert.ok(!('burden' in saved.device), 'a guess was saved');
      await menu('Setup', 'Burden resistors');
      assert.match(await page.innerText('#configBurden'), /24 ohms is assumed/);
      await page.locator('#burdenTable input').nth(1).fill('33');
      await page.locator('#burdenTable input').nth(1).blur();
      await page.locator('#burdenSave').click();
      await page.waitForTimeout(300);
      assert.deepEqual(saves.slice(2), [[0, 33, ...Array(13).fill(24)], {...saves[1], device: {...saves[1].device, burden: [0, 33, ...Array(13).fill(24)]}, inputs: saves.at(-1).inputs}]);
      await menu('Setup', 'Burden resistors');
      assert.doesNotMatch(await page.innerText('#configBurden'), /assumed/);
    }, {from: old, burden: () => answer, wait: 8000});
  }
  // Read as the meter does: null is 0, text counts, the rest of a short list is 24.
  for (const [list, want] of [[[0, null, '20', 20.5], [0, 0, 20, 20.5]], [[], [0]], [[0, 20], [0, 20]]]) {
    await open(browser, nobody, async ({page, menu, saves}) => {
      assert.deepEqual(await board(page), [...want, ...Array(15 - want.length).fill(24)]);
      await menu('Setup', 'Inputs');
      for (const i of [1, 2, 3]) { await page.evaluate(n => inputEdit(n), i); await page.locator('#inputBurden').waitFor(); await page.locator('#inputEditCancel').click(); }
      if (list[1] === null) assert.equal(await page.evaluate(() => config.inputs[1].cal), 100, 'divided by zero');
      await page.evaluate(() => uploadConfig());
      await page.waitForTimeout(200);
      assert.deepEqual(saves.at(-1).device.burden, list, 'something the meter did not say');
    }, {burden: () => ({json: list})});
  }
  // A list in the configuration that differs from flash is corrected by the next save.
  await open(browser, nobody, async ({page, saves}) => {
    await page.evaluate(() => uploadConfig());
    await page.waitForTimeout(200);
    assert.deepEqual(saves[0].device.burden, flash);
  }, {from: {...start, device: {...start.device, burden: [0, ...Array(14).fill(24)]}}, burden: () => ({json: flash})});

  // Cancel, then a save, while the meter is slow or refuses: nothing older may follow.
  let bad = false;
  await open(browser, nobody, async ({page, menu, saves, slow}) => {
    await menu('Setup', 'Burden resistors');
    await page.locator('#burdenTable input').nth(1).fill('99');
    bad = true;
    const go = slow();
    await page.locator('#burdenCancel').click();
    await menu('Setup', 'Burden resistors');
    assert.equal(await page.locator('#burdenTable input').nth(1).inputValue(), '20');
    await page.locator('#burdenTable input').nth(1).fill('30');
    await page.locator('#burdenTable input').nth(1).blur();
    await page.locator('#burdenSave').click();
    await page.waitForTimeout(200);
    go();
    await page.waitForTimeout(3500);
    assert.equal((await board(page))[1], 30);
    await page.evaluate(() => uploadConfig());
    await page.waitForTimeout(200);
    assert.equal(saves.at(-1).device.burden[1], 30);
    assert.ok(!await menuOff(page), 'the menu is locked');
    // Another edit after that save, cancelled: it does not come along later.
    await menu('Setup', 'Burden resistors');
    await page.locator('#burdenTable input').nth(1).fill('77');
    await page.locator('#burdenTable input').nth(1).blur();
    await page.locator('#burdenCancel').click();
    await page.evaluate(() => uploadConfig());
    await page.waitForTimeout(200);
    assert.equal(saves.at(-1).device.burden[1], 30, 'a cancelled value was saved');
  }, {burden: () => bad ? {status: 503, body: 'Busy'} : {json: flash}});
  // A reload in the middle of a session: closed until the answer is there, then open again.
  let calls = 0;
  await open(browser, nobody, async ({page, menu, slow}) => {
    await menu('Setup', 'Inputs');
    const go = slow();
    await page.evaluate(() => setup());
    await page.waitForTimeout(100);
    assert.ok(await menuOff(page));
    assert.equal(await page.locator('#configInputs').isVisible(), false);
    go();
    await page.locator('#divStatus').waitFor();
    calls = -3; // refuses three times
    await page.evaluate(() => setup());
    await page.locator('#panicMessageDiv').waitFor();
    await page.getByRole('button', {name: 'Try again'}).click();
    await page.locator('#divStatus').waitFor();
    await menu('Setup', 'Inputs');
    await page.locator('#configInputs').waitFor();
  }, {burden: () => calls++ < 0 ? {status: 503, body: 'Busy'} : {json: flash}});
  // The values were refused: say so, and do not store the rest without them.
  await open(browser, nobody, async ({page, menu, asked, saves}) => {
    await page.route('**/edit', route => route.fulfill({status: 503, body: 'Busy'}), {times: 1});
    await menu('Setup', 'Burden resistors');
    await page.locator('#burdenTable input').nth(1).fill('30');
    await page.locator('#burdenTable input').nth(1).blur();
    await page.locator('#burdenSave').click();
    await page.waitForTimeout(500);
    assert.match(asked.at(-1), /not saved/);
    assert.deepEqual(saves, []);
    assert.equal((await board(page))[1], 20);
  }, {burden: () => ({json: flash})});
  console.log('Classic burden values: read before anything is shown or saved, never guessed');
} finally { await browser.close(); }
