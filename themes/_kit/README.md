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
  another page of the theme, `close()` also removes the listener.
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
  least 10 V or 0.5 Hz, so that noise looks like noise. Say so near the chart.
- `label` is the accessible name. State the period, the lowest and the highest
  value in it. `summary(points, begin, end)` returns `{min, max, mean, last, peak}`, where
  `peak` is the time of the highest cell. The mean counts the first and last
  cell by their part of the period.
- `reading(value, unit)`, `moment(wall, step)` and `period(begin, end)` format
  values and wall-clock times. `paths(points, x, y, floor)` returns the `line`
  and `area` for a small graph of your own, with gaps, and `svg(tag, attrs)`
  creates elements.

`format.js` handles units, signs, low-power PF suppression and missing values.
`phases.js` matches the starter's canonical tags, labels, reference inference
and suggestions. Numeric calibration is separate from `phase_tag`.
