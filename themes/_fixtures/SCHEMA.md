# Offline scenarios

`scenarios/<name>/routes.jsonl` holds one JSON object per response:
`method`, `path` (including query), `status`, `headers`, `body`. Optional
`asAdmin: true` seeds the native hook's verified admin decision for that
request only. `lockedViewer: true` replays an anonymous request with an
admin password set and open reads, as in a `--digest` preview. Objects
and arrays serialize as compact JSON. Strings are literal text. A config
response carries the padded URL-safe base64 SHA-256 of its exact bytes.
`config-sentinels.json` is a sparse overlay for round-trip tests: merge by
key and array index, skipping nulls. Do not replace entire arrays.

`mains-72` and `main-73` use December 18, 2026 upstream 02_08_03 samples:
config, status, device, series, tables and the first ten minutes
of the one-hour query. The original readings and names remain. The source
had already masked LAN addresses and uploader URLs. The examples use
192.0.2.0/24, `HomeNet`, locally administered `02:00:5E` MACs and empty
uploader credentials. Never copy credentials, public addresses, serials,
location, real MACs, SSIDs or PVOutput system IDs into this tree.

The v1 envelopes, phase assignments, health fields and fault states are
examples, not native captures. Live replay advances one channel every five
seconds using 121 recorded query points, then loops. The other channels
hold their snapshot values. VA is estimated from the captured power factor.
There was no one-second trace in the source. Do not use replay to validate
accuracy or firmware compatibility. The native contract test owns response shapes. No device is needed to run these scenarios.

- `legacy-fw`: discovery returns 404 for viewers with or without an admin
  password set. Other missing v1 paths require admin before returning 404.
  The historical 02_08_03 password response is
  in `scenarios/legacy-fw/stock-passwords.json` for reference only. Current
  replay rows use `handleStatus`: without an admin, only `admin: false`
  appears. The two captured tables use the current `serveStaticSd` cache
  headers and a synthetic weak validator, not the stock file's metadata.
- `locked`: open viewer reads, synthetic admin on SD. Dedicated password
  and config reads cover both 401 and signed-in responses. Both viewers
  and admins probe `/api/v1/info`. Other nested v1 paths need admin on
  firmware without those routes.
- `busy`: every third poll gets 503. `restricted` models a script crash:
  `Ledger::suppressOutputs()` needs both Restricted and ScriptFault to
  produce nulls. `handleQuery` allows series discovery, but history and
  feeds return 503 with `Retry-After: 60`.
- `fresh`: blank card, invalid config, no pending reload. Config export is
  200 with zero bytes and their SHA. Even series discovery returns 503.
- `no-sd`: cold boot without channels or scripts, not a hot removal. RAM
  status always includes stats, omits wifi and has empty inputs/outputs.
  SD-dependent data routes return 503. Recovery shows health only.
- `peers`: example cards for five states. `big`: 15 inputs, 64 outputs, 16 KiB.
- `single`, `three-wye`, `three-direct`: **synthetic** wiring examples.
  Select delta in Setup to compare it with wye.

`--fault uploaders` and `--fault uploaders-bad` add the invented upload sections
and states from `uploaders.json` to any scenario with a configuration. Names that
the private data check takes for credentials are stored as pairs. After a save
a section with a new `revision` runs without a fault.

The mock combines status flags, serves the recorded graph query and replies
404 for unknown data routes. Other history queries get **synthetic** data from
[`history.py`](../../tools/theme-dev/history.py), marked `X-Fixture: synthetic`.
Each series ends near its recorded reading. The shapes imitate a real house:
a cycling compressor, an office load that switches hourly, kitchen spikes, idle
circuits with sensor noise. Two outages, 52 hours and 38 days before the
capture, show how a theme draws gaps. The mock knows the grammar that themes
use, not every form in the [query reference](../../Docs/query.rst), and answers
anything else with 400. With `--smoke` it also refuses more than 300 rows or
eight columns. Its clock runs on from the capture. Scenario-specific
faults, login and config writes take precedence over static rows. Restart
the preview to discard changes. Never use these configs on a real unit.

## Native shape contract

`make -C tools/theme-dev contract` points PlatformIO's native test directory
at the tools tree. PlatformIO builds only. Python runs that binary in a fresh
process per scenario. The harness seeds the fake SD, channels, scripts, status
window and Current log from the rows, then sends each GET to the firmware's
`handleRequest()`. This tests serialization, not hardware, the config parser
or the accuracy of the mock. The separate HA golden is unchanged.

`native-deltas.txt` groups requests by route, signature and scenario count.
It compares HTTP status, application header names, sorted object keys and
JSON types. Header values must match too, except for dynamic challenges
and ETags. Config SHA must match the fixture bytes. Empty strings are
explicit. `120*[2*number]` means 120 consecutive rows of two numbers.

- `match` pins a shared signature. For `/api/v1/info` also check versions,
  capabilities, level, name, product, boot tier and theme resolution. The
  preview adds future live features except in `single` and `no-sd`, and
  resolves against the preview theme tree rather than the native SD.
- `legacy` records the old preview's discovery 404 beside the native 200.
- `mock-only` requires a native 404 for unimplemented `/api/v1/` routes
  (503 without SD), even when the mock returns the same status.
- `additive` permits extra native keys only on `/status?stats` and
  `/status?wifi`, with all fixture fields and types intact.

There are no per-row waivers. Other differences fail even with `--update`.
Fix the fixture, mock or seeding before running `make -C tools/theme-dev
fixtures`. Review both signatures and counts in the diff. Any future
exception needs a reason and a fix or linked issue. The generator writes
no native response values or device captures.
