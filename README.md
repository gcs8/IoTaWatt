# Steadfast

Steadfast is firmware for IoTaWatt® hardware. It adds log recovery, automatic safe mode, configuration and update checks, and limits on memory use and sampling time.

[Read the latest manual](https://gcs8.github.io/IoTaWatt/latest/) or open **Help -> Documentation** on the device for the manual that matches its firmware.

IoTaWatt is a trademark of IoTaWatt, Inc. Steadfast is an independent fork of the GPL-licensed IoTaWatt firmware and is not affiliated with or endorsed by IoTaWatt, Inc.

Report problems in this repository's issues, not to Bob Lemaire or the IoTaWatt Reimagined maintainer.

## Firmware versions

Steadfast starts at `26_12_00`. The eight characters in `YY_MM_NN` give the two-digit year, month and release number within that month, starting at `00`. The web interface shows `26.12.00`. Git tags use `vYY.MM.NN`, for example `v26.12.00`.

The startup log and `/status?stats` use `26_12_00`. These numbers are independent of upstream releases. The updater checks the build timestamp for downgrades, not the version string.

## Lineage and credit

This firmware builds on two projects:

1. **IoTaWatt** by Bob Lemaire and [IoTaWatt, Inc.](https://stuff.iotawatt.com) ([boblemaire/IoTaWatt](https://github.com/boblemaire/IoTaWatt), firmware `02_08_xx`). Bob Lemaire designed the open hardware, measurement and calibration code, data logs, uploaders, query API, and original web interface. This GitHub repository is a fork of `boblemaire/IoTaWatt`. The original README is preserved in [UPSTREAM-README.rst](UPSTREAM-README.rst), and the original user documentation is at [iotawatt.readthedocs.io](https://iotawatt.readthedocs.io).
2. **IoTaWatt Reimagined** by johnsoncarlp ([johnsoncarlp/IoTaWatt-Reimagined](https://github.com/johnsoncarlp/IoTaWatt-Reimagined), version 1.0-rc1, `01_00_r1`, commit `57e33067`). Reimagined forked Bob Lemaire's IoTaWatt, modernized the build to PlatformIO and ESP8266 Arduino core 3.1.2, fixed roughly 100 upstream bugs, added a sanitizer-backed host test suite, and embedded a redesigned offline web interface.

This fork (`gcs8/IoTaWatt`) branches from IoTaWatt Reimagined `57e33067` with git history intact and adds 15 merged pull requests (#1, #2, #3, #9, #10, #13, #14, #16, #17, #19, #20, #21, #22, #23, #25). User documentation for this fork lives in [Docs/](Docs/) and builds with Sphinx. See [Docs/forkChanges.rst](Docs/forkChanges.rst) for the per-PR summary.

## Status and known limits

Everything in this fork has been verified on host models, native unit tests under AddressSanitizer and UndefinedBehaviorSanitizer, fault-injection probes, headless browser checks, and CI. It runs on bare ESP8266 boards with an SD card and a clock. **It has not yet measured with a real IoTaWatt's ADCs.** That test and a canary run of at least two weeks on one unit are pending (see open issue [#18](https://github.com/gcs8/IoTaWatt/issues/18) and the remaining tracked follow-up issues [#4](https://github.com/gcs8/IoTaWatt/issues/4), [#5](https://github.com/gcs8/IoTaWatt/issues/5), [#6](https://github.com/gcs8/IoTaWatt/issues/6), [#11](https://github.com/gcs8/IoTaWatt/issues/11), and [#12](https://github.com/gcs8/IoTaWatt/issues/12)).

Accepted residual risks that affect operation:

- **Plain HTTP admin channel.** The device serves plain HTTP. HTTP Digest `qop=auth` does not cover request bodies, so an on-path LAN attacker who can tamper with an admin session can alter settings, update modes, or pinned keys. Firmware signatures verify image origin, not the admin channel. Keep the device on a trusted LAN.
- **Physical SD card access.** Slot files and trust records have CRC32 checksums, not tamper-proof storage. Someone with physical access to the SD card can replace or remove trust records and logs.
- **Diagnostic LED codes differ from upstream.** The green LED shares GPIO0 with ADC0 chip select, so the error timer blinks only red. See [Recovery](#recovery) and [Docs/troubleshooting.rst](Docs/troubleshooting.rst).
- **Power loss during flash copy.** After a verified update triggers reboot, eboot copies the staged image to address `0x0` in place over a few seconds. Power loss during that copy can require USB recovery. There is no dual-image A/B bootloader.
- **42-day routine restart.** The six-week scheduled restart (`Boot::Calendar`) remains enabled until a hardware soak verifies all remaining timer-wrap paths.
- **Auth marker compaction window.** When the 256-record flash marker log fills (or holds foreign bytes), compacting it erases and rewrites the EEPROM sector. Power loss between the erase and the rewrite can lose the factory calibration bytes, the same exposure window as calibration saves.

## What this fork changed

Detailed per-PR notes live in [Docs/forkChanges.rst](Docs/forkChanges.rst). Summary by area against IoTaWatt Reimagined `57e33067`:

- **Build and reset recovery** (PRs #1, #3). Builds only `core3` (ESP8266 Arduino core 3.1.2) and removes the legacy core 2.6 environment. Watchdog and exception resets log diagnostics and resume booting instead of halting forever. Two CRC-protected 64-byte RTC boot-ledger slots track reset reasons, planned restart tags, heap/block minima, and crash streaks. Three crashes without recovery enter safe mode (tier 1 restricted, then automatic 10-minute query and uploader trials after 30 healthy minutes, backing off up to 6 hours on failure). The datalog watchdog runs without SD or heap work in SYS context, zero-input configs no longer starve the scheduler, and SD initialization tries 25, 8, and 4 MHz with bounded retries.
- **Logs and SD safety** (PRs #2, #9, #10). Damaged data logs are quarantined by rename and never auto-deleted. `IotaLog` enforces a positional ring invariant, checks seeks/writes/syncs on one `FatFile`, and advances cursors only after sync. An in-memory FAT checkpoint table bounds backward seeks without rewriting the card or forking SdFat, and failed reads mark the cursor untrusted to prevent misdirected writes. Query, feed, uploader, and integrator consumers validate reads, return HTTP 503 with `Retry-After` on unreadable boundaries instead of stale or fabricated values, emit JSON `null` instead of `NaN`/`Inf`, and retry failed boundaries before skipping confirmed local holes.
- **Time and scheduling** (PR #13). Implements [Firmware/TIME_POLICY.md](Firmware/TIME_POLICY.md) (Time policy v2.1). DNS and UDP NTP run asynchronously with 3-second deadlines. Single-source time can only slew (at most 1% rate); steps require two agreeing IPs, and disputes over 15 minutes against a trusted RTC require six corroborated confirmations over at least six hours. RTC checks validate oscillator stop, BCD encoding, and advancing time (low battery is a warning). Scheduler deadlines use 64-bit monotonic milliseconds. Uploaders and integrators wait for valid time. Logs stuck more than 60 seconds ahead of corroborated time quarantine-rotate automatically after seven days (or earlier via authenticated `GET /command?rotatelogs=yes`), with a first-sector delete guard against shared FAT chains.
- **Configuration and credential storage** (PRs #14, #16). Config and passwords move to preallocated A/B slot files (`/iotawatt/config.a` and `.b`, 16 KiB payload limit; `/iotawatt/auth.a` and `.b`, 1 KiB payload limit) with CRC32 and STAGING/COMMITTED headers overwritten in place without FAT unlinks or renames. SPIFFS serves as a read-only config mirror fallback and never auto-formats on mount failure. Strict JSON validation rejects malformed edits. The meter also [mirrors credentials](Docs/passConfig.rst) to two flash sectors, alongside the existing EEPROM marker. A configured unit locks if neither SD nor flash has a readable record. Compaction always attempts to restore calibration bytes even if the marker record write fails.
- **Wi-Fi and setup hotspot** (PR #17). Removes WiFiManager (saving 37.8 KB flash and 1.36 KB static RAM) and starts sampling without waiting for Wi-Fi. Station reconnect runs asynchronously with 5 to 290 second backoff, a two-phase gateway ARP check, and stuck-radio restarts with 1 to 24 hour backoff. With saved credentials, the setup hotspot opens only 60 seconds after power-on if still offline, or after 30 minutes offline when an admin password is set (2-minute idle window, 15-minute hard cap, non-overlapping AP subnet, LAN polling continues during overlap). Roaming defaults off. mDNS and LLMNR refresh on reconnect, IP/hostname change, and late SD mount.
- **Firmware updates and trust modes** (PRs #19, #22). Browser uploads and SD `.bin` installs share one verifier on inactive flash before eboot copies. Removes legacy HMAC `localupdates`, the iotawatt.com auto-updater, and WiFiManager's unsigned updater. HTTPS URL pull is deferred (71 KB flash cost, blocking behavior, and 4 KiB MFLN limits). Default `signed` mode embeds this project's RSA-3072 release public key (`Firmware/keys/release-public.pem`); `pinned` accepts an owner-uploaded RSA public PEM; `unsigned` allows a 15-minute window or confirmed persistent bypass. Checks flash mode (`dio`) before staging and requires explicit downgrade approval for older build timestamps.
- **Memory and load under Home Assistant and InfluxDB** (PRs #20, #23, #25). Streams `/status`, `/query`, and `/feed/list.json` in small chunks. Adds two-tier heap and largest-block admission (6,000 B floor and 2,048 B block for light `/status` and `/query`; 10,000 B free and 4,096 B block for stats, feeds, directories, and uploads; 3-second recovery hold). Adds a 3-second per-chunk write stall deadline and keeps the 60-second soft query budget. Bounds `/feed/data.json` (64 IDs, 2,048 decoded ID bytes, 2,001 rows, 8,192 values), validates ID lists, and aborts streams on allocation failure. InfluxDB v1/v2 stream backlogs in POSTs up to 768 B, cap failure backoff at 300 seconds, isolate point-specific HTTP 400/422 errors with 24-hour re-probes, and replay the newest multi-output timestamp on restart. Message logs rotate at 256 KiB with one backup and a torn-rename fallback (`/iotawatt/iotamsgs.alt`).
- **Sampling and sensor fault handling** (PR #21). Checks SPI CS and BUSY before ADC transfers, bounds waits, and keeps the error timer off GPIO0. Latches per-input faults (`sample_fault`: 2 no voltage, 3 SPI busy, 4 gross bias, 5 bad reference, 6 no valid cycle after 128 missed visits) without backfilling Wh across gaps. Fixes a `millis()` rollover bug that stopped energy accrual after about 49.7 days of uptime, and caps single aging steps at one hour. Uses exact integer product sums while keeping float phase interpolation; healthy-input results stay bit-identical to prior firmware. A power input reports `sample_gap_seconds` for time beyond one second between updates, including startup, faults, and slow no-voltage scans. Zero and older firmware both omit the field. See [the API](Docs/api.rst).
- **Web interface** (PRs #23, #25). Keeps the embedded offline setup, status, backup/restore, firmware update, and file manager/editor pages (8 gzipped files, 89,487 B). Removes Graph+, uPlot, and saved-graph handlers at the maintainer's request while keeping `/query` and `/feed/*` intact. Status polls every 5 seconds while visible, pauses in hidden tabs, honors `Retry-After`, and restarts cleanly on reopen.

## Measured numbers

Build figures were measured with the locked PlatformIO ESP8266 Arduino core 3.1.2 toolchain (`pio run -e core3`) on clean archives of IoTaWatt Reimagined `57e33067` and this fork's `main` (`4f56c100`).

### Firmware size (core3, ESP-12E 4 MB flash)

| Metric | Reimagined `57e33067` | This fork `4f56c100` | Delta | CI gate |
|---|---:|---:|---:|---:|
| Program flash (of 1,044,464 B) | 782,037 B (74.9%) | 759,653 B (72.7%) | -22,384 B | 85% (887,794 B) |
| Static RAM (of 81,920 B) | 42,952 B (52.4%) | 42,464 B (51.8%) | -488 B | 55% (45,056 B) |
| Built `firmware.bin` | 786,192 B | 763,808 B | -22,384 B | n/a |
| Embedded web UI (gzip) | 12 files, 129,044 B | 8 files, 89,487 B | -4 files, -39,557 B | n/a |

### Host replay and synthetic measurements

These figures come from host test models and synthetic replays, not live ESP8266 hardware.

| Measurement | Before | After | Source |
|---|---:|---:|---|
| Peak requested heap, 3 polling clients + InfluxDB backfill | 15,749 B | 4,839 B | PR #20 (`test_ha_with_influx`) |
| Peak requested heap, `/status?inputs=yes&outputs=yes` | 4,510 B | 65 B | PR #20 (`test_ha_with_influx`) |
| FAT cluster-chain walk (32 KiB clusters), Current `s-30s` | 49,273 links | 379 links | PR #9 (`test_iotalog`) |
| FAT cluster-chain walk (32 KiB clusters), History midnight | 32,268 links | 138 links | PR #9 (`test_iotalog`) |
| FAT cluster-chain walk (32 KiB clusters), History Jan 1 | 28,387 links | 52 links | PR #9 (`test_iotalog`) |
| Sampling host cycle cost (60 Hz, x86-64 GCC 13.3 `-O2`) | 18.45 us (44,277 ticks) | 12.57 us (30,157 ticks) | PR #21 (`samplePower`) |
| Native host test suite (`IOTA_CORE_TEST=1`) | 282 cases (26 suites) | 437 cases (28 suites) | PR #25, CI |

## Compatibility

- **Home Assistant.** Works with Home Assistant's built-in `iotawatt` integration (`ha-iotawattpy 0.3.0`). Host replays verify byte-identical responses to the integration's `/status` and `/query` requests (PRs #10, #20, #23, #25), preserving positional input order, MAC/channel/unit IDs, output names and units, daily local resets, and cumulative Wh. See [Docs/homeAssistant.rst](Docs/homeAssistant.rst).
- **SD card data.** Existing `config.txt`, `auth.txt`, `tables.txt`, and Current/History data logs are preserved. Boot imports `config.txt` and `auth.txt` into `/iotawatt/config.a`/`.b` and `/iotawatt/auth.a`/`.b`; the old files are not updated afterward. Always export backups via **Tools -> Backup and restore** or `GET /config.txt`.
- **Uploaders and HTTP API.** InfluxDB v1, InfluxDB v2, Emoncms, PVOutput, `/status`, `/query`, and `/feed/*` remain supported. See [Docs/uploaders.rst](Docs/uploaders.rst) and [Docs/api.rst](Docs/api.rst).
- **Removed graphing.** Graph+, uPlot, and `/graph*` endpoints return HTTP 404. Existing files under `/graphs` on the SD card are not deleted. The Board theme has its own graphs. See [Docs/dataVisualization.rst](Docs/dataVisualization.rst).
- **Firmware images.** Stock IoTaWatt (`02_08_xx`) and IoTaWatt Reimagined images are rejected by signature in default `signed` mode. First installation from stock or Reimagined firmware requires USB flashing.

## Installing and first flash

First installation from stock or Reimagined firmware must be done over USB.

1. **Back up the SD card.** Power off the unit, remove the card, and copy everything on it (at minimum `config.txt` and `iotawatt/`).
2. **Back up the current flash over USB:**

   ```sh
   esptool --port /dev/ttyUSB0 read-flash 0 0x400000 iotawatt-backup.bin
   ```

3. **Check the EEPROM marker area.** The 4 MiB build reserves two 4 KiB sectors for the auth mirror: `0x3fa000` between SPIFFS and EEPROM, and `0x1ff000` below OTA staging. Back up any previous contents before upgrading. Before flashing any unit, verify bytes 2048 to 4095 of the EEPROM sector (flash offset `0x3fb800`, length `0x800`, also at that offset inside `iotawatt-backup.bin`) are erased (`0xFF`):

   ```sh
   esptool --port /dev/ttyUSB0 read-flash 0x3fb000 0x1000 eeprom.bin
   python3 -c 'b=open("eeprom.bin","rb").read()[2048:4096]; print("OK (all 0xFF)" if set(b)=={0xFF} else "NON-ERASED DATA FOUND")'
   ```

   If non-erased bytes exist there, the new firmware reads them as "a password was set" and boots auth-locked, even when the card has a legacy `/iotawatt/auth.txt`. After flashing, send `auth clear` over the same USB serial link (see [Recovery](#recovery)). The unit then imports `/iotawatt/auth.txt` if present, or starts without passwords.

4. **Flash the built firmware at `0x0` in `dio` mode:**

   ```sh
   esptool --port /dev/ttyUSB0 write-flash --flash-mode dio 0x0 Firmware/.pio/build/core3/firmware.bin
   ```

The commands above use [esptool](https://github.com/espressif/esptool) v5 syntax. With esptool v4 and earlier, spell them `esptool.py read_flash` and `write_flash`.

To roll back to previous firmware, write `iotawatt-backup.bin` over USB the same way. If you edited settings after migration, export `config.txt` first because the legacy `config.txt` on the card is not updated after A/B slot migration.

## Updating and signing

See the [26.12.00 draft release notes](releases/26.12.00.md) for clock selection, download checks and the first USB install. Use the **80 MHz** image unless you are testing 160 MHz.

### Reproduce a release

Use a clean Git checkout of the tag commit, Linux, Python 3.12, OpenSSL and PlatformIO from `Firmware/requirements-ci.txt`. From the repository root, choose an output path that doesn't exist:

```sh
python3 -B Firmware/scripts/make_release.py --commit "$(git rev-parse HEAD)" \
    --tag v26.12.00 --output ../steadfast-unsigned
```

`SOURCE_DATE_EPOCH` is the commit's **committer timestamp** in Unix seconds (`git show -s --format=%ct HEAD`), never the tag date, author date or wall clock. The script sets it for both clocks, builds twice in separate clean worktrees and compares every byte. It checks the version, build stamp and embedded public key. CI saves the two `.unsigned.bin` files, `manifest.json` and `SHA256SUMS` on pushes for seven days. The clock is in both the filename and manifest because the two images share a build ID.

Signing happens locally, outside CI. The maintainer rebuilds the exact commit, compares available CI artifacts and verifies both signed files against the release public key before staging them. To compare a verified signed download to a local unsigned build, remove the final 388 bytes (384-byte RSA signature and four-byte length) **for comparison only**. Keep the signed file intact for installation.

### Update trust

After the first USB install, update through **Tools -> Firmware update** (browser upload or absolute SD `.bin` path). Both paths require an admin password and verify the staged image on inactive flash before eboot copies it. Full instructions and API endpoints are in [Docs/firmwareUpdate.rst](Docs/firmwareUpdate.rst).

- **Signed (default).** Accepts only images signed by the built-in RSA-3072 release key at [`Firmware/keys/release-public.pem`](Firmware/keys/release-public.pem). The maintainer keeps the private key in a secret store. It is never stored in this repository, in CI or on the device. Verify the embedded public key SHA-256 (DER) fingerprint against `a17e1ea34e1bb203986a69989d5e65e17b4de65ea18c2cdd54aac49b90cfff1e`:

  ```sh
  openssl pkey -pubin -in Firmware/keys/release-public.pem -outform DER | openssl dgst -sha256
  ```

- **Pinned.** Upload your own RSA public PEM (2048 to 4096 bits, byte-aligned, `e=65537`, `rsaEncryption`, not RSA-PSS) stored in `/iotawatt/trust.a` and `.b`, optionally alongside the built-in release key.
- **Unsigned.** Arms a 15-minute window (cleared on restart) that accepts unsigned images. Keeping unsigned mode across restarts requires a second confirmation and displays a warning in Status and `/status`.

Downstream forks can override the embedded key at build time with `IOTA_RELEASE_KEY_FILE=/offline/release.pem` (or `none` to trust no release signer in signed mode), build for `esp12e` in `dio` mode, and sign with `Firmware/scripts/sign_release.py`:

```sh
cd Firmware
export SOURCE_DATE_EPOCH=$(git log -1 --format=%ct)
IOTA_RELEASE_KEY_FILE=/offline/release.pem pio run -e core3
python3 scripts/sign_release.py --key /offline/release.key
```

## Remote message log (optional)

In the Board theme, turn it on under **Setup -> Uploads -> Syslog**. Or export `config.txt` from **Tools -> Backup and restore**. Add a top-level `syslog` object alongside `device` and `inputs`, then restore the edited file. Replace this example address with a trusted collector on your network:

```json
"syslog": {"host": "192.0.2.4", "port": 514}
```

Use a dotted-decimal IPv4 address and an integer port from 1 to 65535 (default 514). Only `host` and `port` are supported. Remove `syslog` to turn it off. No destination is built in. UDP is unauthenticated and unencrypted. The collector receives the same diagnostics as the message log, including network names and addresses.

Each `log()` message after configuration gets one RFC 5424 datagram (local0, `steadfast`, UTC or `-` before clock sync). The sender truncates at 480 bytes without shortening the local log. It sends immediately, without DNS, retries or a backlog. A shared limit of 10 packets/s allows bursts of 20. `/status?stats=1` reports `syslog_sent` (local UDP successes, not delivery receipts) and `syslog_dropped` (including disconnected Wi-Fi and send failures) since boot. The next successful message with spare capacity also sends a loss count.

The web restore rejects invalid destinations, including loopback addresses, with HTTP 400. At boot, an invalid `syslog` object disables forwarding and logs a warning without blocking metering. Forwarding starts only after configuration loads. It continues if later SD writes fail, but a boot without a card does not enable it.

## Recovery

Detailed procedures are in [Docs/troubleshooting.rst](Docs/troubleshooting.rst) and [Docs/firmwareUpdate.rst](Docs/firmwareUpdate.rst).

- **Safe mode.** Three crashes without recovery enter tier 1 (Restricted), keeping sampling, logging, Wi-Fi, and maintenance active while pausing uploaders and returning 503 for `/query` and `/feed/*`. After 30 healthy minutes the firmware runs 10-minute trials for queries (tier 2) and uploaders (tier 3) before returning to normal (tier 0), backing off 30 to 360 minutes on failed trials. An authenticated admin can advance a trial immediately with `GET /command?safemode=exit`.
- **Locked credentials.** If the log says `Auth: credentials unreadable, access locked. Retrying.`, leave the files in place. The unit retries after 5 seconds, then 30 seconds, then every 5 minutes. Protected routes, including `/status`, return the usual HTTP 401 challenge until credentials can be verified. A failed lookup alone does not lock a password-free unit once the card is readable. If a slot was unreadable, a retry cannot open access or fall back to `auth.txt`.

  A damaged or missing SD pair falls back to flash. If both sources fail, or you forgot the password, use `auth clear` to erase the flash copy and clear the marker. Recovery requires physical access. Power off, back up the SD card, delete `/iotawatt/auth.a`, `/iotawatt/auth.b`, and (unless you want to re-import it) `/iotawatt/auth.txt`, reinsert the card, connect USB at 115200 baud, power up, and send the exact line `auth clear` followed by Enter. The unit prints `auth marker cleared` and opens so you can set a new password immediately. `auth clear` refuses to clear the marker if a slot is valid or the mounted card cannot be checked for credentials.
- **Locked update trust.** If `/status` reports `update_mode: locked`, power off, back up the SD card, and either restore `/iotawatt/trust.a` and `/iotawatt/trust.b` together from a trusted backup or remove both to reset to `signed` mode. Leave auth and config slots untouched.
- **Broken SD web UI override.** Open `http://<device>/recovery` and click **Stop using web pages from the SD card**.
- **Broken theme or configuration.** `http://<device>/recovery` is served from flash and uses nothing from the card. See [Docs/troubleshooting.rst](Docs/troubleshooting.rst).
- **Diagnostic LED codes.** Steady dull green means connected with a running RTC. Steady dull red means Wi-Fi is disconnected or the RTC is not running. Pulsing red over green means the setup hotspot is open. Red-only flash sequences (counted between pauses) indicate errors:
  - 1 red flash. Missing configuration file.
  - 2 red flashes. SD card initialization failed.
  - 3 red flashes. Fatal halt.
  - 4 red flashes. Configuration file could not be parsed.
  - 5 red flashes. Diagnostic log dump (reserved).

## Building and testing

Dependencies are pinned in `Firmware/platformio.ini` and verified by SHA-256 against `Firmware/dependencies.lock` on every build. CI installs PlatformIO from `Firmware/requirements-ci.txt` with checked hashes.

```sh
cd Firmware
python3 -B -m unittest discover -s scripts -p 'test_*.py'   # 6 build-script tests
pio run -e core3                                            # firmware: .pio/build/core3/firmware.bin
pio test -e native                                          # standalone native host suite (435 cases)
IOTA_CORE_TEST=1 pio test -e native                         # CI native suite incl. real core OTA end() (449 cases)
```

See [Firmware/test/README.md](Firmware/test/README.md) for the list of test suites.

GitHub Pages serves `main` under `latest/`. Each release has two paths to the same manual, for example `v26.12.00/` for the tag and `26_12_00/` for device Help. If a version has no manual yet, the site opens the same page under `latest/`.

To build the Sphinx user documentation locally:

```sh
python3 -m venv .venv-docs
.venv-docs/bin/pip install -r Docs/requirements.txt
.venv-docs/bin/sphinx-build -W --keep-going -b html Docs _build/html
```

## Importing disposable copies of logs on a bench board

`pio run -e core3_xfer` (80 MHz) and `pio run -e core3_xfer_160` (160 MHz) are
**lab-only builds**. They require a real SD card. Do not distribute or sign them.
The release builds have no transfer handler and always use the original logs.
**Set an admin password first.** The station-only `/xfer/*` routes require
admin Digest authentication, including status and activation. Without a
configured admin password they refuse access (423), even if Files is open.
Use an isolated, trusted network. Digest does not encrypt the data.

Use one connection per request. Send the request line and complete headers
(up to 1024 bytes after the line) together, including `X-IotaWatt-Request: 1`.
The hook rejects incomplete headers immediately, before handing off a socket.
No pipelining, chunked encoding or `Expect: 100-continue`. Authenticate before
streaming a large body. One admitted transfer shares the heavy request budget
with queries; the server still handles other requests. On 503 wait at least a
second. No progress for 5 seconds times out. Cold seeks count as progress.

Sampling and due services run first. With a signal, the loop checks the next
crossing before each step and processes at most one sector per I/O or hash
step. A single synchronous SD operation can still overrun the sampling window.
Only when all active inputs report no voltage does the loop use up to 4096 bytes
per step and space its probes 200 ms apart. Other results restore normal cadence.

1. Choose `test` (scratch), `current` or `history`. No user-supplied SD paths.
   `GET /xfer/test` opens or creates the slot and returns JSON including `size`
   in bytes. The other slots use the same protocol. Offsets and lengths must
   align to 256-byte records, including the last half sector. Maximum file size:
   2,147,483,392 bytes. Never pad a log to make it fit.
2. `PUT /xfer/test/0` appends raw bytes. Replace `0` with the exact current
   length. Supply `Content-Length`, a positive multiple of 256 up to 8388608.
   An optional `X-IotaWatt-SHA256` checks the incoming bytes, not the SD card.
   A 422 does not roll back the append. Only GET readback counts for activation.
   Check HTTP 200 and the new `size`. A stale offset returns 409. Short writes,
   sync and close failures are errors. On a disconnect or ambiguous result,
   re-read the length and check the existing prefix against the source before
   resuming. Do not assume the last request committed all or none of its bytes.
3. `GET /xfer/test/0/1048576` hashes that offset and byte count **from SD**.
   Use the same alignment and chunk limits. Send `X-IotaWatt-SHA256` with
   the expected lowercase hex digest of this range. Require 200 and the same
   `sha256` in the reply. A mismatch returns 422. Replies also report session
   minimum free `heap`, cumulative `writeUs`, `readUs`, `hashUs`, maximum
   single block `maxWriteUs`, and final `syncUs`. An unaligned tail or failed
   verification requires inspection; `POST /xfer/test/discard` removes only that staging
   file. Never discard a slot containing the only copy.
4. **Optional, destructive to the staged copies:** verify both final lengths
   against the source and check every range of both logs in order from zero,
   with the expected digest header, in the same boot. `POST /xfer/activate`
   seals the pair. This proves byte identity, not valid log structure or
   compatible configuration. Use matching logs from the same device and time.
   Restart deliberately. Check `GET /xfer/test` for `active: 1`, then check
   `/status?stats=1&datalogs=1` for healthy logging and the expected bounds.

Activation changes one selector, not four FAT directory entries. On boot the
normal `IotaLog::begin` path opens both `iotalog.log` and `histlog.log` under
`/iotawatt` (absent or empty `/iotawatt/xfer/active`) or both under
`/iotawatt/xfer` (one byte, `0x01`). Mounting does not create the selector.
Each pair has its own `config.log` receipt and `integrations/` directory.
Before sealing, activation removes the inactive import receipt so a new
shifted upstream Current can infer its origin. It refuses activation (409)
if `/iotawatt/xfer/integrations` remains from a previous import. Archive that
directory off the card before reusing the slots. The original receipt and
integration logs stay in place, including during imported log rotation.

A power cut during commit can leave either selection. An unreadable or invalid
selector blocks mounting. The serial log names `/iotawatt/xfer/active` once
per failure episode. When HTTP access is available, `/status?stats=1` shows
`stats.xfer_selector_error` until a successful selector read. If locked out,
inspect the card offline with the board powered down.
This does not protect against FAT or media damage. If the activation response
is lost, reboot to resolve it.
Sealed log slots cannot be discarded or appended through the transfer API.
The lab firmware continues to use the selected pair on later boots. Returning
to release firmware switches back to the original logs, not the imported pair.

## License and third-party notices

This firmware is licensed under the GNU General Public License v3 ([LICENSE](LICENSE)), matching upstream IoTaWatt and IoTaWatt Reimagined. Bundled libraries and web assets keep their own licenses; see [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

## Reporting issues and security

Open bug reports and questions in [this repository's issues](https://github.com/gcs8/IoTaWatt/issues). Include the firmware version, commit build ID, reset reason, and relevant message log lines from **Tools -> Message Log** or `/status?stats`.

Do not report security issues in public issues. Use GitHub's private vulnerability reporting under the repository's **Security** tab.