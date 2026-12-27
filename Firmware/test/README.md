# Host unit tests

Run on a PC with no device needed:

```sh
cd Firmware
pio test -e native
```

For the CI path, build `core3` first and then run the native suite with `IOTA_CORE_TEST=1`:

```sh
cd Firmware
pio run -e core3
IOTA_CORE_TEST=1 pio test -e native
```

With `IOTA_CORE_TEST=1`, the suite compiles the pinned ESP8266 Arduino core 3.1.2 `UpdaterClass::end()` unchanged with host flash reads and an eboot command recorder, exercising the built `core3` image both bare and signed by `scripts/sign_release.py` (449 passing cases across 29 suites). Without that flag, `test_otaweb` models `end()` on synthetic images only (447 cases across 29 suites). Both modes use OpenSSL in place of device BearSSL and do not touch hardware.

Each `test_*` directory is one Unity test program compiling production files directly from `../IotaWatt` (`test_build_src = no`) with AddressSanitizer, UndefinedBehaviorSanitizer, and float-cast-overflow sanitizer enabled. `test/shim/` provides host stand-ins for Arduino and ESP8266 headers.

The build and signing scripts have separate Python `unittest` tests (`scripts/test_*.py`, 6 tests, also run by CI):

```sh
cd Firmware
python3 -B -m unittest discover -s scripts -p 'test_*.py'
```

- `test_http_input.py` verifies that `http_input.py` stops the build on any change to the four core files it patches or relies on (needs the ESP8266 SDK).
- `test_lock_check.py` verifies `lock_check.py` on a temporary project (matching locks, moved symlinked package directories, missing vendored files, cross-environment update refusal).
- `test_release_key.py` verifies default embedded release key selection (`Firmware/keys/release-public.pem`, SHA-256 DER `a17e1ea34e1bb203986a69989d5e65e17b4de65ea18c2cdd54aac49b90cfff1e`), `IOTA_RELEASE_KEY_FILE` overrides, and invalid RSA key rejection.

## Test suites (29 suites, 449 CI cases)

| Suite | Covers |
|---|---|
| `test_auth` | HTTP Digest authentication (`auth.cpp`): `qop=auth`, path/realm checks, nonce reuse and `stale=true`, session eviction resistance, Home Assistant Digest compatibility, and damaged auth slot rejection. |
| `test_authpolicy` | Credential storage policy (`authMarker.h`, `settings.h`): 16x16x5x2 exhaustive slot/marker/legacy decision table (2,560 cases), byte/word power cuts, marker compaction with calibration preservation, and USB `auth clear` console recovery. |
| `test_config` | `setConfig()` end to end with `tables.txt`: device, timezone, DST, inputs, outputs, integrations, uploaders, PVOutput, simsolar, burden overrides, phase tables, comments, out-of-range checks, strict JSON validation, A/B slot saves, reload leak checks, and mutation fuzz. |
| `test_datalog` | `dataLog()` through a simulated scheduler: clock behind log, bounded polling, SYS-safe watchdog renewal, failed-write retries without advancing cursors, and large forward steps. |
| `test_datalog2038` | `dataLog()` starting on an empty log after January 2038 (UTC past `INT32_MAX`). |
| `test_datalog_start` | `dataLog()` starting between two interval boundaries: partial first interval followed by full intervals. |
| `test_feed` | `/feed/list.json` and `/feed/data.json` through the real handlers: streaming abort on JSON OOM, ID list validation, bounds (64 IDs, 2,001 rows, 8,192 values), and de-chunked log matching. |
| `test_feedargs` | `/feed/data.json` argument parsing (`feedArgs.h`): unsigned timestamps past 2038, mode intervals, and unrecognized mode rejection. |
| `test_hostfs` | The opt-in SdFat-faithful card model (`shim/host_sdfat.h`): single 512 B sector cache, directory-dirty rules, directory-sector write counts, rename crash points, ENOSPC, read-only (#66: a stuck dirty sector fails later lookups) and replaced cards (a handle writes the new card before and after a remount), single-sync close, path walks for `exists`/`rmdir`, `firstSector()` across power cuts, contiguous-handle FAT skips, partial-write progress, `mkdir` and LFN slot order; IotaLog at every durable prefix of a data-then-directory write, on a read-only card, and the F-H15 expected failure (one `/iotawatt/` directory write per wrapped Current minute; want 0). P0-2 must update the wrapped case of `test_power_cut_between_data_and_directory`: with `Settings::NoTimestamp` around wrapped puts, that journal is data only. Without a card: case-only rename and the FatFile cursor across a multi-cluster write. |
| `test_sdfat_diff` | The card model against the real thing: the pinned core 3.1.2 ESP8266SdFat (`FatFile`, LFN, `FatPartition`, `FatVolume`, `FsCache`), compiled with the device partition null guards over an in-memory FAT32 card of the model's geometry (`scripts/sdfat_test.py` checks the sources' hashes). The scripts compare operation results, size and position after transfers and seeks, successful read bytes, and explicit `firstSector()` and cursor checks. Device traces compare operation and sector number in order, not sector contents. Swap tests also check the affected data sectors against expected bytes on both images, including an unrelated file reached through a cached foreign parent. Covers ordinary use, LFN and rename, refused path operations, failed close and writes, card swaps with and without a remount, read-only cards and multi-cluster writes. The recovery cases run the scheduler, Current, History, integrator and service detach/resume code on file-backed sparse FAT32 volumes. They compare the allocated region, simulate a read-only hour and reopen the image in a fresh SdFat object. The generated `SdSpiCard.cpp` runs against a scripted shared SPI bus for the Reset and ACMD41 deadlines. CID, config, registry, HTTP and auth callbacks are synthetic here; `test_authpolicy` exercises the actual generation and mirror decisions. Needs the ESP8266 SDK (build `core3` first); otherwise ignored, and required under `IOTA_CORE_TEST=1`. |
| `test_integrator` | Real integrator class on stand-in logs: reconfiguration cleanup, valid-time gating, tail-sector error recovery, and carry-forward sums. |
| `test_iotalog` | `IotaLog` against a reference model: keyed reads, holes, bounds, wrap, reopen, write cache, quarantine recovery, checkpoint seek index, cursor distrust after read errors, and a synthesized 3.84 GB wrapped log (>2 GB offsets). |
| `test_iotascript` | Script engine: all units, left-to-right evaluation, parentheses, `min`/`max`/`abs`, divide by zero, integrations, per-unit precision, sorting, malformed scripts, and random-script fuzz. |
| `test_jsonsplit` | `JsonSummary` and `JsonDetail` config splitter: depth 1 and 2 splitting vs reference, string escapes, whitespace/comment handling, malformed inputs, and fuzz. |
| `test_jsonutil` | `jsonUtil.h`: ArduinoJson 5 compatible conversions checked against ArduinoJson 5.13.4 reference outputs. |
| `test_ntp` | NTP packets, PCF8523 holdover and restart across the 2036 NTP wrap, signed Unix boundary and RTC century rollover. |
| `test_otaweb` | `/update/upload`, `/update/sd`, and `/update/mode`: signature checks, `dio` flash mode preflight, downgrade protection, A/B pinned keys, unsigned window and persistence, admission, restart receipts, and (under `IOTA_CORE_TEST=1`) real core 3.1.2 `UpdaterClass::end()`. Requires OpenSSL CLI for disposable keys. |
| `test_peer_closed` | The core's `send()` and `sendContent()`, as shipped and as patched by `scripts/http_input.py`, over the core's real `ClientContext.h` and send loop on a small fake lwIP: a peer that leaves at any point gets the same bytes, and the main loop waits for at most the piece it left in. Needs `IOTA_CORE_TEST=1`. |
| `test_pvoutput` | PVOutput uploader state machine: shutdown during outages, valid-time gate, missing midnight boundary handling, lifecycle cleanup, and bad configs. |
| `test_query` | `/query` on a real `IotaLog`: hourly/daily/raw/auto groups, units/decimals, JSON/CSV, ISO/relative/Unix times, 503 endpoint gating, mid-stream unreadable boundaries, limit and 60-second budget, `missing=null/zero/skip`, `show=series`, validation errors, and argument fuzz. |
| `test_recovery` | Scheduler dispatch with zero inputs, RTC boot ledger slots, crash streak and safe-mode tier transitions/backoff, LED blink termination, and supervisor deadlines. |
| `test_sampling` | Real SPI acquisition on simulated MCP3208 FIFOs, CS/BUSY guards, fault latching and recovery, `millis()` wrap aging, power accuracy, and 720-hour energy at 49 to 51 Hz and 59 to 61 Hz. See [Sampling notes](#sampling-notes). |
| `test_spiffs` | `spiffs.cpp` (`/esp_spiffs/`): write, append, read, exact-name remove, rename backup, no auto-format on failed mount, and pseudo-directory listing. |
| `test_splitstr` | `splitstr` parsing, trimming, and edge cases under AddressSanitizer. |
| `test_time_policy` | Time policy v2.2 (`timePolicy.h`): calendar/era bounds, IP-keyed candidate table, single-source slewing, two-IP corroboration, 6-hour RTC veto, `rtc_low` handling, and piecewise-linear clock inversion. |
| `test_timerules` | `UTC2Local`, `local2UTC`, and `testRule` with web UI DST presets vs IANA tzdata (13 zones, 21,736 samples, 2024 to 2045), leap-year February, and bad-rule fuzz. |
| `test_uploaders` | InfluxDB v1/v2 and Emoncms state machines with a recording fake HTTP client: 768 B streaming POSTs, 400/422 point-error isolation and 24-hour re-probes, multi-output restart replay, Emoncms AES-128-CBC/HMAC vs Python, retries/backoff, lifecycle leak checks, and fuzzed replies. |
| `test_websec` | Web security checks: path traversal and SdFat normalization refusal, `/iotawatt` delete protection, `/esp_spiffs/` auth, cross-site write refusal (`Origin`, `Referer`, `Sec-Fetch-Site`), retired `/graph*` 404s even with stale SD files, and first-sector delete guard. |
| `test_webserver` | Web handlers against a fake server: streamed `/status` sections, `/vcal`, `/command` (`rotatelogs`, `safemode`, `deletelog`), passwords, directory listing, streamed `/query` and stall timeouts, Home Assistant + InfluxDB heap replay (`test_ha_with_influx`), message log rotation and `.alt` fallback, embedded web UI decompression, `/recovery` and its client from flash over a hostile card in every boot tier, no card file under any form of the reserved names, the login return path, and links for missing themes. |
| `test_wifigateway` | Gateway ARP probe (`wifiGateway.h`) against a model of the lwIP 2 glue: lwIP 2's own station netif, never the SDK's lwIP 1.4 `eagle_lwip_getif()`; cached gateway without a request; two quiet hours without leaked requests or false renewals. |
| `test_wifiroam` | Multi-AP roaming (off by default), hour-long outage without device resets, AP+STA setup hotspot windows and subnet isolation, credential rollback, two-phase ARP watchdog, stuck-radio backoff, and mDNS/LLMNR refresh after IP or SD recovery. |
| `test_xurl` | Uploader URL splitting, rejects, round trips, and 20,000 fuzzed URLs. |

## Fault rig only

`pio run -e core3_lab_160` builds an unsigned, isolated test image. Never sign or distribute it. `IOTAWATT_LAB` fixes the logger, receipt, rotation, deletion and integrations under `/iotawatt/lab/` for the entire boot. An invalid transfer selector or inaccessible scratch directory blocks the mount. All `/xfer/*` routes return 409, even test and status requests. The image starts no uploader services, regardless of settings, and leaves the uploader configuration intact. Use backed-up media and keep other SD activity idle. Scratch logs share a card with settings and messages. This is not a filesystem sandbox.

Check `lab_scratch=true`, `lab_uploaders_suppressed=true`, `lab_dns_override=false` and `lab_sdro=false` in `/status?stats` before starting. These GET commands require a configured admin Digest login and `X-IotaWatt-Request: 1`. Run one fault at a time.

* `/command?lab=stall` pauses the main loop once for 2 seconds, yielding to the SDK. It takes no other arguments. DNS override, read-only storage, SD recovery and an uncleared RTC latch block the command. Starts must be at least 15 seconds apart (429 during cooldown). Allow at least 5 seconds for the response. Never retry an ambiguous timeout. Verify an increase in `sample_gap_seconds` on the power input before counting the stall. This is time **beyond** the normal one-second interval. Compare `/query` Wh for equal, calibrated steady-load windows with and without stalls, in the same boot.
* `/command?lab=sdro&on=1` rejects single and multi-sector writes, including syncs. Cached writes may still appear to succeed. Reads are not intercepted, though a dirty cache can block further filesystem operations. **All** message appends to SD are dropped while armed. Serial and configured syslog still receive messages. Check `storage_state`, `log_stalled` and `last_durable_key`. Clear with `/command?lab=sdro&on=0` without rebooting and wait for durable progress.
* `/command?lab=rtcset&utc=2087942400` writes UTC Unix seconds (March 1, 2036), verifies the PCF8523 and restarts. Check `rtc_ok`, `time_source` and advancing scratch keys. `/command?lab=rtcrestore` writes the current estimate from two agreeing NTP addresses, verifies and restarts. A 409 means no recent pair. Retry after the next pair. A 503 can mean a partial clock write. Neither a successful restore nor a failed write clears `lab_rtc_injected`.

A warm software restart with a matching lab sketch and boot ledger preserves both flags. Power-on, other resets, image changes or an unverifiable checkpoint clear `sdro` (RTC words 94 and 95) but **set** `lab_rtc_injected` as a precaution. The battery-backed RTC can retain the injected date after ESP memory is lost. Only a fresh pair from two different NTP addresses agreeing with the running RTC within 2 seconds, with no time conflict, clears that flag.

### Silent DNS

Both lab builds accept `/command?lab=dnsset&ip=192.0.2.53&minutes=30` with the same login and header. Substitute the isolated listener's unicast IPv4 address. Wait for DHCP, a cleared RTC flag and writable scratch. Minutes must be 1 to 60, default 30. A second set returns 409. Both lwIP slots point to the listener, without changing the station address or route. `/command?lab=dnsrestore` or expiry on the monotonic clock restores the original pair, including an empty secondary. Reboot discards the override and uses DHCP. Nothing is saved to settings or the boot ledger.

Use `pio run -e core3_lab_dns_160` for the combined fault. This unsigned variant (`lab_dns_probe=true`) runs one synthetic Influx v1 service only during the override. It queries `influx-<millis>.invalid:8086` with a constant zero output, no credentials and no saved uploader settings. Check `/status?stats&uploaders` for `lab_uploaders_suppressed=false` and the query result. The regular `core3_lab_160` still runs no uploaders. For NTP, temporarily set `device.ntp` to a fresh, distinct `.invalid` name and `device.ntpinterval` to 300 seconds. Restore the settings separately. DNS caches and outstanding requests are not flushed; confirm both names at the listener, not just a failure code.

Watch `lab_dns_override` and `lab_dns_remaining_s`. Each loop checks both slots before service dispatch. A DHCP rewrite is repaired without extending the deadline or changing the saved originals. `lab_dns_interrupted=true` stays latched until the next arm or boot: abort and discard that run because a query could have escaped between checks. Also abort on a lease or link change. Restore DNS before other fault commands.

### Handback

**Before every image change**, including a serial flash, read `/status?stats` after a fresh lab boot. Require `lab_rtc_injected=false`, `lab_sdro=false`, `lab_dns_override=false`, `rtc_ok=true`, `time_conflict=false` and verify the actual date against an independent clock. The Firmware Update page's upload, mode change and SD install requests return 409 while any of the three fault flags is set. Serial reflashing bypasses the interlock and can let release firmware append future records to the imported logs. `log_ahead` after restoration can refer to the disposable scratch pair. Do not reactivate or delete the imported files.

`test_lab` covers both loggers, a sealed import, sector failures and live recovery, reset handling, command admission and update refusals. `test_auth` checks real Digest and LAN access. `test_ntp` exercises the RTC driver over fake Wire and disputed NTP pairs. These tests do not prove hardware recovery.

## Sampling notes

`pio test -e native -f test_sampling` clocks the production zero-crossing, phase interpolation, and bucket code with synthetic ADC replies. The 42 load and frequency pairs compare W and Wh against the continuous sine product (0.02% tolerance, or 2 mW absolute for the three-count signal, scaled by elapsed hours). The near-zero case includes the one-count deadband. A biased or railed CT is detected, whereas a disconnected CT sitting at midscale is electrically indistinguishable from no load; no minimum current is required.

`/status?inputs` omits `sample_fault` when clear. Code 2 (no voltage) displays zero, including on `/vcal`, without counting an ADC fault. Codes 3 (SPI busy/timeout) and 4 (implausible bias) latch on the third faulty visit in any combination without a good reading; interruptions do not clear pending evidence. Bias requires a whole-cycle mean at least 960 counts off center, and for current the waveform must also stay outside the central +/-256 counts. Code 5 marks an invalid reference (rail or inferred supply outside 2.8 to 3.6 V). Code 6 ends an unconfirmed hold after 128 missed visits, including interruptions. All retries in one scheduled voltage visit count once. A good sample or known zero clears the hold, closing the healthy interval at fault entry and resuming accrual after recovery. Bucket aging ignores stale timestamps, caps one step at one hour, and logs caps outside acquisition.

`/status?stats` counts `sample_skips` for confirmed ADC faults and `spi_skips` for all bus refusals and timeouts including calibration. The message log combines affected inputs in a hexadecimal mask (bit 0 = input 0), at most once an hour when idle. Red-only error codes use 1 flash for missing config, 2 for SD init failure, 3 for halt, 4 for bad config, and 5 for a log dump. Unlike upstream, the error timer leaves GPIO0 untouched because it selects ADC0.

Fixed-point phase interpolation was measured and rejected. On x86-64 (GCC 13.3, `-O2`, pinned CPU, median of 9 x 10,000 `samplePower` calls, 641 pairs at 60 Hz, 35% third harmonic, 0.1 rad lag, -1.35 degree correction), the simulated cycle took 18.24 us before optimization (18.45 us in the round-2 rerun), 12.41 us with guards and reused sums, 11.91 us with exact integer product sums (12.57 us in the final round-2 build), and 12.07 us with Q16 fraction rounding. Q16 altered 28 of 36,006 W/VA pairs across a -30 to +30 degree sweep in 0.01 degree steps over six frequencies (0.71 rad lag), so float interpolation was kept. Host timings include the FIFO simulation, not physical SPI waits.
