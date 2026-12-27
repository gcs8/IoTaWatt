# Shared dashboard modules

Import the ES modules directly from a theme's `src/`, for example
`import {discover, reader, poll} from '../../_kit/api.js'`. The [official
build](../README.md#reproduce-theme-ci) bundles them into `dist/app.js.gz`.
Rebuild each consuming theme after changing the kit. Do not install `_kit`
on the SD card or copy the modules into individual themes.

## Read a meter

`api.js` serializes same-origin reads. Use `poll` with a function that calls
`discover()` until it succeeds, then reuses one `reader(device)` per meter.
The browser handles Digest. Only a missing info route means API 0. An admin
can optionally read `/config.txt`. The `passwords` object signals admin access,
not the value of the password-set flag inside it.

- `poll(read, cadence, update, failed)` uses a cadence in milliseconds, pauses
  while hidden, backs off on failure and returns a stop function. Use 5 or 10
  seconds for legacy status. Only `device.live` supports a 2 second interval.
- A 429 or 503 cools down that kind of request for up to 300 seconds. History
  queries are one kind and `show=series` another. A `/status` with `stats` is
  heavier than one without. A refused lighter read also holds the heavier ones. Calls during
  cooldown reject with `kind: 'busy'` and remaining `retryAfter` seconds rather
  than blocking other routes. Only a webGuard Busy response pauses the queue.
- A 400 rejects with `kind: 'refused'`. The same request would be refused again,
  so do not retry it.
- `await reader(device)()` returns a frame. Reuse the reader to cache metadata.
  After a save made in this page call `read.forget()`. Firmware without the live
  route does not say that names, phases or scripts changed. The next frame has a
  new `cfg`, also in other tabs of the same browser. For a change made on
  another computer the reader asks for the names again once a minute, and 8 s
  after `forget()`, when the meter should have loaded the new file. It notices
  new names, not a phase or script changed alone.
  Rebuild derived UI when `cfg` changes, including when provisional legacy
  names resolve. Match `meta.in` entries (`ch`, `n`, `t`) by channel to `in`
  rows `[ch, value, hz|va, fault, pf]`. Voltage rows carry volts and Hz;
  power rows carry signed watts and VA. Legacy power rows supply PF instead
  of VA. Fault and PF may be absent. `stats` is there if older firmware sent it
  unasked, which means that the SD card is gone: check `stats.sd_ok`. `meta.out` names and units correspond
  to `out` values by position. Active channels need not be contiguous.

## Build a view model

`power.js` exports `wiring(config)` and `readings(frame, wiringOrUndefined)`.
The config's `inputs[]` is indexed by physical channel, including empty slots.
Do not compact it. Only matching input names contribute wiring details. Keep
only the wiring projection, not the full configuration.

- `inputs` contains active VT and CT rows with `ch`, `name`, `vt`, `value`,
  `fault`, phase and optional sensor details. Faults invalidate the value.
  `ref` is the channel 0 VT, if present. Legacy VA and amps are estimates.
- `outputs` has `name`, `unit`, `value` and optional `feeds` channel numbers.
- `selected` is the set of grid CTs, or circuit CTs if no grid is identified.
  `scope` labels the `total` (watts), `va` and `amps` sums. Empty or incomplete
  sums are null. Older firmware reports 0 W and PF 0 for any load under 2 W.
  Such a channel has `idle: true` and counts as zero VA and amps, and `approx`
  marks the sums. A legacy CT sum without roles can double-count loads.
- `balance` is null without a known service, otherwise it holds per-phase
  `rows`, a `missing` count and optional imbalance and neutral estimates. One
  unread CT makes the `watts` and `amps` of its phase null. `approx` marks watts
  that include half of a line-to-line load, `ampsApprox` amps that include an
  idle channel or such a load. On three phases those add as vectors, assuming
  that the current lags.

## Read history

`history.js` keeps the meter free to sample. It loses samples while it answers
a query, for about 1.6 ms per row however long the period is (720 rows took
1.18 s on the bench). A request has at most 144 rows, eight columns and 370 days.
Requests run one at a time, with a pause of at least 250 ms and at least as
long as the answer took, so that sampling and Home Assistant get their turn.
Nothing is sent while the tab is hidden. Slow answers make later requests
smaller. Do not call `/query` around it.

```js
const history = createHistory({clock, version});
const id = column('Main_Phase_1', 'Watts'); // null if no query can return it
const step = 300, end = clock(), begin = (Math.floor(end / step) + 1 - 144) * step;
await history.load({ids: [id], step, begin, end, signal, progress});
const cells = history.view(id, step, begin, end); // [{t, next, v}]
const {local, values} = await history.totals([column('Main_Phase_1', 'Wh')], 'd', 's', signal);
history.close();
```

- `clock()` returns the meter's time in UTC seconds, for example from `t` in a
  live frame. All times here are UTC seconds. Add `history.offset(t)` for the
  wall clock of the meter, which can differ from the browser's.
- `version` separates caches. It must change with everything that gives a row
  its meaning: the names and units, `mark` from `wiring(config)`, which covers
  formulas and calibration, the meter's name and the first key of its logs.
  `fingerprint(value)` in `power.js` makes a short text of them. `cfg` alone is
  not enough, since older firmware keeps it when a name or a formula changes.
- `load` fills the cache and asks only for cells it lacks. It repeats the cell
  in progress after `history.patience(step)` seconds. `progress(n)` runs before
  each request with the number still to go, so a page can draw what it has.
  Aborting `signal` closes the connection and rejects with `kind: 'cancelled'`.
  A refusal rejects with `kind: 'busy'` and `retryAfter`. Wait at least that
  long and keep the cells: the next `load` continues.
- `view` never asks the meter. In a cell `v` is a number, `null` if the meter
  recorded nothing, or `undefined` if it has not been read. Never draw a line
  across either. Use a `step` from `STEPS`, or `stepFor(seconds)`, which gives
  at most 366 cells. Steps of a day or more follow the meter's calendar.
  Before the first cells of more than an hour, `load` may ask for the meter's
  local time in one extra request that reads no log.
- `totals` takes one row for up to six columns, for any period. `begin` can be
  `'d'` or `'M'` for the current day or month. Values are net Wh or `null`.
  All belong to the period that began at `local` on the meter's wall clock.
  Compare its date with `clock() + offset(clock())` while you show them: after
  midnight they are yesterday's. Until `settled(clock())` is true that offset
  is a guess, which can be an hour off on the day of a clock change.
- The cache keeps about two screens of cells per column and drops the columns
  used longest ago. `size()` says how much it holds.
- Finished cells stay in `sessionStorage` for the tab. `save()` hands them to
  another page of the theme and keeps what that page saved, `close()` also
  removes the listener.
- `every(step)` is the text for a step, such as `5 min`. `plan` and `LIMITS`
  are there for tests.

`energy.js` has `tariff(setting)` for `ui.tariff` and `cost(kwh, price)`. Both
return null rather than guess. `price.money(amount)` formats an amount and
`price.text` is the rate.

## Draw a chart

`plot.js` draws time charts as SVG, with axes, gridlines and a readout for the
pointer, touch and the arrow keys. Ship `plot.css` too, for example with
`import css from '../../_kit/plot.css'`, which gives its text. It contains no
theme colours. It reads `--ink`, `--muted`, `--line`, `--panel` and `--mono`.
Set the height and font size of the element yourself.

```js
const plot = chart(element);
plot.draw({begin, end, step, offset: history.offset, label: 'Mains, last 12 hours',
  series: [{name: 'Main_Phase_1', unit: 'W', color: 'var(--a)', points: cells}]});
plot.close();
```

- A series can have `side: 'R'` for the right axis and `dash`, an SVG dash
  pattern. An axis takes the unit of its first series, so do not mix units.
- `stack: true` piles up the series that have `pile: true`. A stack has a gap
  wherever one of its parts does.
- With `zoom(begin, end)` a mouse can select a period by dragging.
- Power axes include zero. Voltage and frequency axes do not, but cover at
  least 10 V or 0.5 Hz, so that noise looks like noise. Say so near the chart
  if `plot.zero('L')` or `plot.zero('R')` is false after `draw`.
- `label` is the accessible name. State the period, the lowest and the highest
  value in it. `summary(points, begin, end)` returns `{min, max, mean, last, peak}`, where
  `peak` is the time of the highest cell. The mean counts the first and last
  cell by their part of the period.
- `reading(value, unit)`, `moment(wall, step)` and `period(begin, end)` format
  values and wall-clock times. `paths(points, x, y, floor)` returns the `line`
  and `area` for a small graph of your own, with gaps, and `svg(tag, attrs)`
  creates elements.

`format.js` handles units, signs, low-power PF suppression, missing values and
the text for a fault code (`fault(code)`).
`phases.js` matches the starter's canonical tags, labels, reference inference
and suggestions. Numeric calibration is separate from `phase_tag`. `refs(svc)`
lists what a voltage input can measure: on `three_delta` the pairs AB, BC and
CA, otherwise the lines. On delta `infer()` never guesses a phase without a
tag, and `derived()` only relates one pair to another. `suggestion()` offers no
doubling for a 240 V load, which is also right with both wires in one CT, but
it does correct a shift other than 0° or 180° there.

## Change a configuration

`setup.js` is the whole Setup area: device, inputs with phases, virtual
outputs, integrators and uploads. `const stop = setup(element, ctx)` takes Board's view context
(`device`, `reader`, `admin`, `navigate`, `changed`) and listens to
`#/setup/...` itself. It calls `ctx.changed()` when a save may have changed the
meter. Drop everything derived from the configuration there: `read.forget()`,
the wiring from `/config.txt` and the history of the old names. Call the
exported `forget()` when the meter refuses the login, so that the open document
with its uploader credentials is dropped.
It builds plain markup with `su-` class names and no styles. Copy
[Board's sheet](../board/public/setup.css) as a starting point: `--su-narrow:1`
tells it that the list and the editor are shown one at a time. Load it with
`import()`. It is not needed for the dashboard.

A theme with its own forms can use the parts:

- `config.js` is the only way to write. `openConfig()` returns a document, or
  null on a blank card, where `startConfig(tree)` begins the first one. Edit `doc.tree` in place, so moved and renamed entries
  keep their identity. `save(doc)` checks for a conflict, copies the old file
  to `/backup/` on the card, uploads, reads back, compares and only then
  removes copies beyond the newest five. It never throws. Handle all five states it can return: `saved`, `conflict`,
  `unchanged`, `different` and `unknown`. After `unknown` call its `again()`
  and nothing else, because the upload may have been stored.
  It uses the flash client's `saveConfig` and holds the request queue meanwhile.
- `setup-inputs.js` shows the burden values and marks assumptions. Only the
  built-in UI edits them until the meter can accept both files in one upload
  ([#221](https://github.com/gcs8/IoTaWatt/issues/221)).
- `setup-calibrate.js` finds the factor of a voltage input with a voltmeter. It
  asks `/vcal` about once a second while the panel is open, for 10 minutes at
  most, and changes only the draft. `setup-effect.js` lists the readings and
  outputs that a draft would change.
- `setup-extras.js` has the time servers, the sync interval, roaming and the
  switch for pages from the card, with the limits the firmware applies.
- `restart.js` restarts the meter and waits until it answers again. It holds the
  request queue meanwhile and never sends the command twice.
- `setup-session.js` keeps the document and the outcome of a save while the
  reader looks at another page. Start saves with its `launch()`.
- `config-json.js` prints an edited tree. Values nobody touched keep their
  original text, including unknown keys, number formats and escapes. It refuses
  files with a repeated key.
- `script.js` parses, checks, evaluates and edits output scripts. `parse()`
  returns `tokens: null` for a script it can't model. Show that as text and
  leave it alone.
- `setup-phases.js` explains what a CT's phase, shift, scale and Reverse add up
  to. It offers other settings only if the line or scale is wrong, never for
  a half turn alone. Use this rather than `suggestion()` in new code.
- `status.js` reads what the meter reports besides its readings. Call
  `read(frame, device)` of `statusReader(get)` with every poll. It sends two
  requests every five minutes, again after a restart, and later after a failure.
  A third tiny one learns the meter's time zone once an hour. `network`,
  `unlocked` and `turned()` are filled in for an admin only. `turned()` lists
  the inputs with at least 60 W that were negative, but shown as positive, at
  every look for two minutes. Call `changed()` after a save. Pass `offset` to
  `span()` and `since()`, or they write UTC.
- `health.js` turns that into warnings, worst first. Each has a `label`, a
  `detail` that says what to do, and `to`, the place to do it. Map `to` to an
  address of your theme. Both official themes show the same list. Add a warning
  only if someone can act on it.
- `uploads.js` judges `/status?uploaders`. `watch(get)` returns a reader: give it
  the configuration with `plan(tree)` if an admin looks, call `read(now)` with
  each poll, `changed()` after a save, and draw `list(now, tier)`. Each entry has
  `state`, `level`, `note` and `message`. The message can come from the remote
  server, so insert it as text. `reads(tree)` lists Prometheus and syslog.
- `setup-uploads-model.js` has the rules for the upload sections, the metrics
  switch, syslog and the HTTPS proxy. `settle(doc)` raises a section's
  `revision`, without which the meter ignores a change. Call it after each edit
  and `tidy(doc)` before a save. Its changes, warnings and errors never contain
  a secret. `loginOf`, `typeAddress` and `dropLogin` handle an address that
  may carry a login.
- `setup-access.js` is the Passwords page: both logins, who may read and the
  metrics token. None of it is configuration, so it has no part in the draft
  and sends each change by itself. After a new admin password it keeps the
  request queue closed until the page loads again, or the browser would ask for
  a login in between. `setup-access-model.js` decides what is sent: an empty
  `newadmin` removes both passwords. `tools/theme-dev/access.mjs` tests it.
- `integrators.js` puts `/status?integrations` into plain words. `troubles(list)`
  is what a dashboard should mention.
- `setup-integrators-model.js` has the rules for integrators. The meter knows
  them by name alone: `rename()` takes everyone along who refers to one,
  `integratorWarnings(doc)` says which logs a save deletes, and
  `integratorProblems(doc)` stops a save while something uses a removed one.
- `setup-model.js` has the sensor, name and reference rules, the list of
  changes, the affected Home Assistant sensors and the preview of a reading.
  The rules for Home Assistant name the release they were checked against.
  `support(info)` says what the firmware accepts.

The document holds uploader credentials. Do not show, log or store it.

## Messages, Wi-Fi, backup, files, firmware and restart

`tools.js` is the Tools area: `const stop = tools(element, ctx)` with the context
that `setup()` takes, plus `login()`, which sends a viewer to the login. It
listens to `#/tools/...` and uses the same style sheet as Setup, with a few `to-`
classes of its own in [Board's](../board/src/tools.css). A new page is a function
in a file of its own and one line in `pages`. Call `forget()` when the meter
refuses the login. Nothing here asks the meter on a timer. Only a change of the
network and a restart wait for the meter, for up to three minutes.

- `tools-io.js` sends through the shared queue. `explain(error)` says what to do.
  `stream()` reads a file and closes the connection as soon as it has enough.
  `head()` does that at once, for the size or the ETag. Don't use `HEAD`:
  firmware up to 26.12 refuses every login for it.
- `tools-messages.js` reads the message log in pieces of 10,000 bytes. The meter
  can only send from a position to the end, so an older piece is a longer
  request that stops where the part starts that is already here. It goes on with
  the file from before the last rotation. `whole()` downloads a file and
  continues after the ten seconds that the meter allows for one answer.
- `tools-wifi-model.js` knows what the meter accepts, and what its answer proves
  after a change. The password goes into one POST body and nowhere else.
- `tools-firmware-model.js` makes the meter's own checks of an image before it is
  sent, reads a public key and refuses anything that could be a private one, and
  says what an answer proves. It follows `updateImage.h` and `updateTrust.h`:
  change them together.
- `tools-install.js` is the one install that can run. It outlives the page that
  started it. `blocked()` tells every page that could change or restart the
  meter to wait, also Setup and other tabs. A lost connection ends as `unknown`
  until the meter itself shows what it runs.
- `tools-files-model.js` says whose a file is. `rules(path)` locks more than the
  firmware refuses. `facts(headers)` reads the version of a file from its ETag.
- `tools-restore.js` checks a backup and says what it would change. The save is
  `save()` from `config.js` with its conflict check.

`test_tools.mjs` and `test_firmware.mjs` in `tools/theme-dev` test these rules
without a browser.

`test_setup.mjs`, `test_uploads.mjs` and `test_integrators.mjs` in
`tools/theme-dev` test Setup's rules without a browser.
