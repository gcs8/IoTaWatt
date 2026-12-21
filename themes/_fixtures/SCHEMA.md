# Offline scenarios

`scenarios/<name>/routes.jsonl` holds one JSON object per response:
`method`, `path` (including query), `status`, `headers`, `body`. Objects
and arrays serialize as compact JSON. Strings are literal text. A config
response carries the padded URL-safe base64 SHA-256 of its exact bytes.
`config-sentinels.json` is a sparse overlay for round-trip tests: merge by
key and array index, skipping nulls. Do not replace entire arrays.

`mains-72` and `main-73` use December 18, 2026 upstream 02_08_03 samples:
config, status, device, passwords, series, tables and the first ten minutes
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

- `legacy-fw`: v1 returns 404. `locked`: viewer access and admin challenges.
- `busy`: every third poll gets 503. `restricted`: null outputs and busy feeds.
- `fresh`: no config. `no-sd`: status and embedded recovery preview only.
- `peers`: example cards for five states. `big`: 15 inputs, 64 outputs, 16 KiB.
- `single`, `three-wye`, `three-direct`: **synthetic** wiring examples.
  Select delta in Setup to compare it with wye.

The mock combines status flags, serves the recorded graph query and replies
404 for unknown data routes. It is not a query engine. Scenario-specific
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
It compares HTTP status, selected header presence, sorted object keys and
JSON types. `120*[2*number]` means 120 consecutive rows of two numbers.
`match` pins the common signature. Where upstream or synthetic examples differ
from current firmware, both signatures are pinned. In particular the native
router does not yet implement the mocked v1 endpoints. A native 404 is not
proof of v1 support. A new handler, changed field, row length, header or
removed request requires a reviewed update. Adjust the scenario as needed,
run `make -C tools/theme-dev fixtures` and review the diff before committing.
The generator writes no native response values or device captures.
