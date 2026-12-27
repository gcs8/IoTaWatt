// C7, continued: settings on the Device page and the round trip with the built-in
// UI. Every write comes from a button, in both.
import assert from 'node:assert/strict';
import {setTimeout as delay} from 'node:timers/promises';

const button = (page, name) => page.getByRole('button', {name, exact: true});
const ending = (page, title) => page.locator('dialog h2').filter({hasText: title}).waitFor();
export async function save(page) {
  await button(page, 'Review and save').click();
  await button(page, 'Save to the meter').click();
  await ending(page, 'Saved and verified');
}
// The preview answers overlapping requests with 429. The meter queues them.
export async function stored(page, origin, path = '/config.txt') {
  for (;;) {
    const reply = await page.request.get(origin + path);
    if (reply.status() !== 429) return reply.json();
    await delay(50);
  }
}
// The built-in UI sends some requests at the same time and ignores a 429. Let
// them wait for each other here, as they do on the meter.
let line = Promise.resolve();
const queued = job => line = line.catch(() => {}).then(job);
const relay = route => queued(async () => route.fulfill({response: await route.fetch()})).catch(() => {});

// The built-in UI closes a form before its save has arrived.
async function arrived(page, origin, check) {
  for (let i = 0; i < 100; i++) {
    const config = await queued(() => stored(page, origin));
    if (check(config)) {
      await page.unroute(origin + '/**', relay);
      return config;
    }
    await delay(100);
  }
  assert.fail('the built-in UI did not save');
}
// One section of the built-in UI, with its own configuration loaded.
export async function classic(page, origin, section) {
  await page.route(origin + '/**', relay);
  await page.goto(origin + '/?ui=classic#' + section);
  await page.locator({device: '#configDevice', inputs: '#configInputs', burden: '#configBurden'}[section]).waitFor();
  await page.waitForLoadState('networkidle');
}

export async function deviceTrip(browser, {preview, boardPage, folder, home}) {
  const open = async (page, origin, title = 'Electrical service') => {
    await page.goto(origin + home + '#/setup/device');
    await page.locator('.su h3').filter({hasText: title}).first().waitFor();
  };
  await preview(folder, 'mains-72', null, async origin => {
    await boardPage(browser, origin, async page => {
      page.on('dialog', dialog => dialog.accept());
      const want = await stored(page, origin);
      await open(page, origin);
      const servers = page.getByLabel('Time servers', {exact: true}), every = page.getByLabel('Time sync interval, minutes', {exact: true});
      await servers.fill('192.0.2.1, 192.0.2.2, a.example, b.example');
      await page.locator('.su-error', {hasText: 'Use at most 3 time servers.'}).waitFor();
      assert.ok(await button(page, 'Review and save').isDisabled());
      await servers.fill('192.0.2.1, pool.example.org');
      await every.fill('1,440');
      await page.locator('.su-error', {hasText: 'Write a decimal point'}).waitFor();
      // An unusable number stays in sight when the page is drawn again.
      for (const wrong of ['30m', '0', '1,440']) {
        await every.fill(wrong);
        await page.locator('.su-tabs a', {hasText: 'Inputs'}).click();
        await page.locator('.su-tabs a', {hasText: 'Device'}).click();
        await page.getByText(/^Set the time sync interval to 5 to 1440|^Write a decimal point/).first().waitFor();
        assert.equal(await every.inputValue(), wrong);
        assert.ok(await button(page, 'Review and save').isDisabled());
      }
      await every.fill('30');
      // By keyboard, as every other control.
      await page.getByLabel(/^Move to the strongest/).focus();
      await page.keyboard.press('Space');
      await page.getByLabel(/^Built-in pages from the SD card/).check();
      await save(page);
      Object.assign(want.device, {ntp: '192.0.2.1, pool.example.org', ntpinterval: 1800, roam: true, sdwebui: true});
      assert.deepEqual(await stored(page, origin), want);
      await button(page, 'Done').click();
      // The built-in UI shows the same values and saves others.
      await classic(page, origin, 'device');
      assert.deepEqual([await page.inputValue('#deviceNtp'), await page.inputValue('#deviceNtpInterval'), await page.isChecked('#deviceRoam'), await page.isChecked('#deviceSdWebui')],
        ['192.0.2.1, pool.example.org', '30', true, true]);
      await page.fill('#deviceNtp', '192.0.2.9');
      await page.fill('#deviceNtpInterval', '');
      await page.uncheck('#deviceRoam');
      await page.uncheck('#deviceSdWebui');
      await page.click('#deviceSave');
      delete want.device.ntpinterval;
      delete want.device.roam;
      delete want.device.sdwebui;
      Object.assign(want.device, {ntp: '192.0.2.9', tz: 'America/New_York'}); // it always writes the zone
      const both = await arrived(page, origin, config => config.device.ntp === '192.0.2.9');
      assert.deepEqual(both.device, want.device);
      assert.deepEqual(both.outputs, want.outputs);
      await open(page, origin);
      assert.deepEqual([await servers.inputValue(), await every.inputValue(), await page.getByLabel(/^Move to the strongest/).isChecked()], ['192.0.2.9', '', false]);
      // A new name: its address, and a restart from the same dialog.
      await page.getByLabel('Name', {exact: true}).fill('Meter2');
      const commands = [];
      page.on('request', request => { if (request.url().includes('/command')) commands.push([request.url().slice(origin.length), request.headers()['x-iotawatt-request']]); });
      page.setDefaultTimeout(20000);
      await save(page);
      await page.locator('.su-sheet').getByText('Its address Meter2.local can take a minute').waitFor();
      assert.deepEqual(commands, [], 'restarted without being asked');
      await button(page, 'Restart the meter').click();
      await ending(page, 'Restarting');
      for (let i = 0; i < 3; i++) await page.keyboard.press('Escape'); // a browser lets the second one through
      await delay(300);
      assert.ok(await page.locator('dialog h2', {hasText: 'Restarting'}).isVisible(), 'closed while the restart holds the queue');
      await ending(page, 'The meter is back');
      assert.deepEqual(commands, [['/command?restart', '1']]);
      assert.equal(new URL(await page.locator('dialog a').getAttribute('href')).hostname, 'meter2.local');
      await button(page, 'Done').click();
      await page.locator('header h1, h1').filter({hasText: 'Meter2'}).first().waitFor();
    });
  });
  // The burden values on the board are read or asked for again, never guessed.
  await preview(folder, 'mains-72', null, async origin => {
    await boardPage(browser, origin, async page => {
      const flash = origin + '/esp_spiffs/config/device/burden.txt', busy = route => route.fulfill({status: 503, headers: {'Retry-After': '1'}, body: 'Not now'});
      await page.route(flash, busy);
      await page.goto(origin + home + '#/setup/inputs/1');
      await page.getByText('The configuration did not load').waitFor();
      assert.equal(await page.locator('.su-editor').count(), 0);
      await page.unroute(flash, busy);
      await delay(1100);
      await button(page, 'Try again').click();
      await page.locator('.su-editor').first().waitFor();
      // Cut off is no answer. Asked again, also more than once.
      const says = list => async route => { const next = list.length > 1 ? list.shift() : list[0]; await route.fulfill(typeof next === 'string' ? {body: next} : next); };
      const start = async (list, text) => {
        await page.unrouteAll({behavior: 'wait'});
        await page.route(flash, says(list));
        await page.reload();
        await page.locator('.su-editor').waitFor({timeout: 9000});
        await page.locator('.su-editor').getByText(text).waitFor();
      };
      const twenty = JSON.stringify([0, ...Array(14).fill(20)]), damaged = page.getByText('The burden values in the meter are damaged');
      await start(['', '[0,2', twenty], 'turns with the 20 Ω burden:');
      assert.equal(await damaged.count(), 0);
      await start(['[0,2'], /turns with the \d+ Ω burden:/); // the list in the configuration
      await damaged.waitFor();
      // A short list: the rest is assumed, and said to be.
      await start(['[0]'], 'turns with the 24 Ω burden (assumed, the meter has no value):');
      // The file has other values than the meter. The next save corrects it.
      await start([twenty.replace('20', '33')], 'turns with the 33 Ω burden:');
      await page.goto(origin + home + '#/setup/device');
      await page.getByLabel('Time servers', {exact: true}).fill('192.0.2.1');
      await button(page, 'Review and save').click();
      await page.locator('.su-sheet').getByText('This save corrects them.').waitFor();
      await button(page, 'Save to the meter').click();
      await ending(page, 'Saved and verified');
      assert.deepEqual((await stored(page, origin)).device.burden, JSON.parse(twenty.replace('20', '33')));
      await button(page, 'Done').click();
    });
  });
  // A blank card: nothing is written before the save, and the file is complete.
  await preview(folder, 'fresh', null, async origin => {
    await boardPage(browser, origin, async page => {
      page.on('dialog', dialog => dialog.accept());
      await open(page, origin, 'No configuration yet');
      await button(page, 'Set up this meter').click();
      await page.getByLabel('Model', {exact: true}).selectOption('Jameco/112336');
      assert.equal(await (await page.request.get(origin + '/config.txt')).text(), '');
      await button(page, 'Review and save').click();
      assert.equal(await page.locator('.su-sheet').getByText('/backup').count(), 0, 'there is nothing to copy');
      await button(page, 'Keep editing').click();
      await save(page);
      const {device, inputs, outputs} = await stored(page, origin);
      assert.deepEqual([device.name, inputs.length, inputs[0], outputs], ['Iotw01', 15, {channel: 0, name: 'Input_0', type: 'VT', model: 'Jameco/112336', phase: 0.6, cal: 11.43}, []]);
      assert.equal(await button(page, 'Restart the meter').count(), 0, 'the name did not change');
      await button(page, 'Done').click();
      await classic(page, origin, 'inputs');
      await page.locator('#inputTableBody', {hasText: 'Jameco/112336'}).waitFor();
    });
  });
  // Opened under the old name. Current firmware drops that at once, older
  // firmware keeps it until the restart.
  for (const older of [false, true]) await preview(folder, 'mains-72', null, async origin => {
    await boardPage(browser, origin, async page => {
      const old = 'http://iotw01.local', commands = [];
      await page.route(old + '/**', async route => {
        const request = route.request(), path = request.url().slice(old.length), headers = {...request.headers()};
        if (path.startsWith('/command')) commands.push(path);
        if (older && path.startsWith('/api/')) return route.fulfill({status: 404, body: 'Not found'});
        for (const name of ['origin', 'referer', 'host']) delete headers[name];
        return route.fulfill({response: await route.fetch({url: origin + path, headers})}).catch(() => {});
      });
      page.setDefaultTimeout(15000);
      await open(page, old);
      await page.getByLabel('Name', {exact: true}).fill('Meter2');
      await save(page);
      if (older) {
        await page.locator('.su-sheet').getByText('Until then the meter stays at iotw01.local').waitFor();
        await button(page, 'Restart the meter').click();
        await page.locator('.su-sheet').getByText('If it does not open, load this page again.').waitFor();
      }
      assert.equal(new URL(await page.locator('.su-sheet a').getAttribute('href')).hostname, 'meter2.local');
      assert.equal(await button(page, 'Restart the meter').count(), 0);
      assert.deepEqual(commands, older ? ['/command?restart'] : []);
      await button(page, 'Done').click();
      assert.equal(await page.locator('dialog').isVisible(), false);
      await page.unrouteAll({behavior: 'ignoreErrors'});
    });
  });
  console.log('C7: device settings, new name, blank card and the round trip with the built-in UI');
}
