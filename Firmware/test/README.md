# Host unit tests

Run on a PC, no device needed:

    cd Firmware
    pio test -e native

For the CI path, run `pio run -e core3` first, then `IOTA_CORE_TEST=1 pio test -e native`.
This compiles the pinned core 3.1.2 `UpdaterClass::end()` unchanged with host flash reads and an
eboot command recorder. It exercises the built image bare and signed by `scripts/sign_release.py`.
Without this flag the standalone suite models `end()` and uses synthetic images only.
Both use OpenSSL in place of device BearSSL. Neither writes hardware.

Each `test_*` folder is one test program (Unity). Device code is compiled directly from `../IotaWatt`
(`test_build_src = no`); `test/shim/` stands in for the Arduino headers the code under test needs.

The build scripts have their own tests (Python `unittest`, `scripts/test_*.py`; CI runs them too):

    cd Firmware
    python3 -B -m unittest discover -s scripts -p 'test_*.py'

`test_lock_check.py` runs `lock_check.py` on a temporary project: a recorded state matches, a moved symlinked
package directory and a vendored file missing from the lock are caught, and an update refuses to record
another environment's entry.

| Test | Covers |
|---|---|
| `test_jsonutil` | `jsonUtil.h`: ArduinoJson 5 compatible conversions, checked against values generated from ArduinoJson 5.13.4 |
| `test_splitstr` | `splitstr` parsing, trimming and edge cases (run under AddressSanitizer) |
| `test_ntp` | `ntpReplyPlausible()`: NTP reply validation across 2028, the 2036 NTP rollover, up to 2106 |
| `test_feedargs` | `/feed/data.json` request fields (`feedArgs.h`): unsigned times past 2038, the mode intervals, an unrecognized mode giving none |
| `test_integrator` | The real integrator class on the uploader stand-ins: reconfiguration frees the old name and starts no second service |
| `test_iotalog` | IotaLog against a model: keyed reads, holes, bounds, wrap, reopen/findWrap, write cache, damaged and truncated files, random workload, a synthesized 3.84 GB wrapped log (>2 GB math) |
| `test_iotascript` | Script engine: every unit, left-to-right evaluation, parentheses, min/max/abs, divide by zero, integrations, per-unit precision, JSON ScriptSet + sort; bad scripts, 31+ constants, long integration names, random-script fuzz |
| `test_timerules` | `UTC2Local`/`local2UTC`/`testRule` with the four web-UI DST presets vs the IANA tz database (13 zones, 21,736 samples, 2024-2045), round trip, leap-year February, bad-rule fuzz |
| `test_jsonsplit` | `JsonSummary`/`JsonDetail` (config splitter): summary + condensed parts at depth 1 and 2 vs a reference, brackets and escapes inside strings; unbalanced, unterminated, empty, deep nesting, random fuzz |
| `test_config` | `setConfig()` end to end with the real tables.txt: device, timezone, DST, inputs (turns/burden, double, reverse, signed), outputs, integrations, uploaders, PVOutput, simsolar, burden file, phase tables + lookup, channel change, comments, unquoted-value recovery, out-of-range values, wrong types, long table arrays, reload leak check, mutation fuzz |
| `test_query` | `/query` on a real IotaLog with synthetic data: hourly/daily/raw/auto groups, every unit and decimals, JSON/CSV, ISO/relative/unix times, limit and the 60 s time budget (all 3 outcomes), missing=null/zero/skip, show=series, every validation error, zero-length groups, argument fuzz |
| `test_otaweb` | Upload and SD handlers, image checks, downgrade protection, A/B pinning, unsigned expiry, admission, cached status and restart receipts. Requires the OpenSSL CLI for disposable RSA keys and real signatures. |
| `test_uploaders` | influxDB v1/v2 and Emoncms through their real state machines with a recording fake HTTP client: query and write bodies, URLs, auth headers, line protocol and Emoncms bulk frames vs synthetic data, Emoncms AES-128-CBC/HMAC vs Python, failures and retries, config validation, status, no WiFi, lifecycle leak check, fuzzed server replies |
| `test_datalog` | `dataLog()` through a simulated scheduler: the clock behind the log after a restart and while running (bounded polling, watchdog fed, logged, resumes after the last entry), large forward step |
| `test_datalog_start` | `dataLog()` starting between two interval boundaries (its own program: dataLog's state is static): measures from the start, first entry at the next boundary holding the part measured, then full intervals |
| `test_pvoutput` | PVoutput uploader through its real state machine: end before start / while running / while the server is unreachable (instance and global released), removed and re-added before stopping, bad configs |
| `test_wifiroam` | Roaming decisions, hour-long outage, AP+STA setup, credential rollback, DHCP/gateway watchdog and discovery after IP or SD recovery |
| `test_spiffs` | `spiffs.cpp` (the Files page's `/esp_spiffs/` layer) on a flat SPIFFS stand-in: write/append/read, remove takes only the name given (not every name with that prefix), missing file, pseudo-directory listing |
| `test_xurl` | URL splitting for uploader URLs: parts, rejects, build round trip, setters, 20,000 fuzzed URLs |
| `test_webserver` | Web handlers against a fake web server that records responses: `/status` sections (stats, wifi, inputs, outputs, uploaders, datalogs, passwords, device), `/vcal` and `/command` incl. out-of-range channels, password set/change/clear and bad JSON, feed list, graph save/list/delete incl. bad graph files, SD directory listing, `/query` streaming and its time-limit abort; embedded web UI: each file decompresses to its `SD/` source, served gzipped, SD override with fallback and `?ui=embedded` rescue, non-UI files untouched, boot cleanup of old SD copies |
