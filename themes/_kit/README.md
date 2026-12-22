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
- A 429 or 503 cools down that pathname for up to 300 seconds. Calls during
  cooldown reject with `kind: 'busy'` and remaining `retryAfter` seconds rather
  than blocking other routes. Only a webGuard Busy response pauses the queue.
- `await reader(device)()` returns a frame. Reuse the reader to cache metadata.
  Rebuild derived UI when `cfg` changes, including when provisional legacy
  names resolve. Match `meta.in` entries (`ch`, `n`, `t`) by channel to `in`
  rows `[ch, value, hz|va, fault, pf]`. Voltage rows carry volts and Hz;
  power rows carry signed watts and VA. Legacy power rows supply PF instead
  of VA. Fault and PF may be absent. `meta.out` names and units correspond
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
  sums are null. A legacy CT sum without roles can double-count loads.
- `balance` is null without a known service, otherwise it holds per-phase
  `rows`, a `missing` count and optional imbalance and neutral estimates.

`format.js` handles units, signs, low-power PF suppression and missing values.
`phases.js` matches the starter's canonical tags, labels, reference inference
and suggestions. Numeric calibration is separate from `phase_tag`.
