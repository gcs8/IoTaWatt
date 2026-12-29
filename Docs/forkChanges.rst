====================
Changes in this fork
====================

Steadfast (`gcs8/IoTaWatt <https://github.com/gcs8/IoTaWatt>`__) is a fork of
`IoTaWatt Reimagined <https://github.com/johnsoncarlp/IoTaWatt-Reimagined>`__
(version 1.0-rc1, ``01_00_r1``, commit ``57e33067``) by johnsoncarlp, which itself
forks the original `IoTaWatt <https://github.com/boblemaire/IoTaWatt>`__ firmware
by Bob Lemaire and IoTaWatt, Inc.

Goal and verification status
----------------------------

This fork aims for long-term unattended operation on the ESP8266. Every change
targets bounded resource use, non-destructive storage recovery, fail-closed
authentication and updates, and automatic recovery from transient faults.

All changes below have been verified on host models, native unit tests under
AddressSanitizer and UndefinedBehaviorSanitizer, fault-injection probes,
headless browser checks, and CI. The firmware has not yet run on a real
IoTaWatt unit. Bench hardware testing and a canary run of at least two weeks
are pending (tracked in `issue #18 <https://github.com/gcs8/IoTaWatt/issues/18>`__).

Early pull requests
-------------------

.. list-table:: Merged pull requests on top of IoTaWatt Reimagined ``57e33067``
   :header-rows: 1
   :widths: 10 12 18 60

   * - PR
     - Commit
     - Area
     - Summary
   * - `#1 <https://github.com/gcs8/IoTaWatt/pull/1>`__
     - ``c83a736c``
     - Build and boot
     - Make ``core3`` (ESP8266 Arduino core 3.1.2) the only device build, drop core 2.6, and log then resume after watchdog or exception resets instead of halting forever.
   * - `#2 <https://github.com/gcs8/IoTaWatt/pull/2>`__
     - ``6ffa3da7``
     - Data logs
     - Replace destructive log deletion with quarantine renames, enforce the positional ring invariant, zero-initialize records, and advance datalog cursors only after SD sync.
   * - `#3 <https://github.com/gcs8/IoTaWatt/pull/3>`__
     - ``e56cc363``
     - Reset recovery
     - Add dual CRC-protected RTC boot-ledger slots, automatic safe mode after 3 consecutive failed boots (restricted, query trial, uploader trial), bounded SD init (25/8/4 MHz), SYS-safe datalog WDT, and zero-input scheduler dispatch.
   * - `#9 <https://github.com/gcs8/IoTaWatt/pull/9>`__
     - ``3b0b612d``
     - Log seeks
     - Add an in-memory FAT checkpoint seek table to bound backward seeks without card rewrites or SdFat forks, distrust the file cursor after read errors, and drop the hot record ring.
   * - `#10 <https://github.com/gcs8/IoTaWatt/pull/10>`__
     - ``6b0fb5e9``
     - Log consumers
     - Require valid reads in ``/query``, ``/feed``, uploaders, and integrators; return HTTP 503 on unreadable endpoints instead of stale values; emit ``null`` instead of ``NaN``/``Inf``; retry failed boundaries before skipping confirmed local holes.
   * - `#13 <https://github.com/gcs8/IoTaWatt/pull/13>`__
     - ``9076f82b``
     - Time policy
     - Implement Time policy v2.1 (``Firmware/TIME_POLICY.md``) with async DNS/UDP NTP, single-source slewing only, two-IP step corroboration with 6-hour RTC veto, PCF8523/M41T81 validation, 64-bit monotonic scheduler, 7-day corroborated ``log_ahead`` quarantine rotation, and first-sector delete guard.
   * - `#14 <https://github.com/gcs8/IoTaWatt/pull/14>`__
     - ``82d0dd37``
     - Config and auth
     - Store config and passwords in preallocated CRC32 A/B slots (``config.a``/``.b``, ``auth.a``/``.b``) overwritten in place, keep SPIFFS read-only mirror without auto-format, enforce strict JSON validation, add an EEPROM flash auth marker, and add USB ``auth clear`` recovery.
   * - `#16 <https://github.com/gcs8/IoTaWatt/pull/16>`__
     - ``d517d750``
     - Auth marker
     - Always attempt to restore factory calibration bytes after EEPROM sector erase during marker compaction even if the marker record write fails.
   * - `#17 <https://github.com/gcs8/IoTaWatt/pull/17>`__
     - ``9e10a89f``
     - Wi-Fi
     - Remove WiFiManager, start sampling without waiting for Wi-Fi, add non-blocking staged reconnect and two-phase ARP watchdog, add stuck-radio restarts with 1 to 24 h backoff, implement the setup-hotspot policy, default roaming off, and refresh mDNS/LLMNR on IP change and late SD mount.
   * - `#19 <https://github.com/gcs8/IoTaWatt/pull/19>`__
     - ``a4a60ddb``
     - Firmware updates
     - Verify staged flash before eboot copy for browser uploads and SD images, remove legacy HMAC ``localupdates`` and the auto-updater, defer HTTPS URL pull, add ``signed``/``pinned``/``unsigned`` modes, check ``dio`` flash mode, and enforce build-timestamp downgrade checks.
   * - `#20 <https://github.com/gcs8/IoTaWatt/pull/20>`__
     - ``2875aaac``
     - Memory and load
     - Stream ``/status`` and ``/query`` in small chunks, add two-tier heap/largest-block admission and 3-second stall deadlines, stream InfluxDB v1/v2 backlogs in 768 B POSTs with HTTP 400/422 point-error isolation and 24-hour re-probes, and rotate message logs at 256 KiB with ``iotamsgs.alt`` fallback.
   * - `#21 <https://github.com/gcs8/IoTaWatt/pull/21>`__
     - ``7bc9afc6``
     - Sampling
     - Guard SPI/ADC transfers against CS/BUSY contention, keep the error timer off GPIO0 (red-only LED codes), latch per-input ``sample_fault`` without backfilling Wh, fix the 49.7-day ``millis()`` wrap bug in bucket aging, and use exact integer product sums.
   * - `#22 <https://github.com/gcs8/IoTaWatt/pull/22>`__
     - ``61c5d372``
     - Release key
     - Embed the project's RSA-3072 public key (``Firmware/keys/release-public.pem``) in default builds while keeping ``IOTA_RELEASE_KEY_FILE`` override support.
   * - `#23 <https://github.com/gcs8/IoTaWatt/pull/23>`__
     - ``99c41566``
     - Web UI and feeds
     - Remove Graph+, uPlot, and saved-graph routes (saving 50.2 KB flash), stream ``/feed/list.json``, bound ``/feed/data.json``, and poll Status every 5 seconds while visible while pausing in hidden tabs.
   * - `#25 <https://github.com/gcs8/IoTaWatt/pull/25>`__
     - ``4f56c100``
     - Web and feed fixes
     - Abort ``/feed/list.json`` streams cleanly on allocation failure, validate ``/feed/data.json`` ID lists before allocating, and restart Status polling cleanly when reopening the view.

Current behavior
----------------

For readings that can change after an update, see :doc:`outputs`,
:doc:`integrators` and :doc:`homeAssistant`. Board uses the same period
for all circuits in a total. See :doc:`dataVisualization` for graphs and
missing time, :doc:`troubleshooting` for log recovery, :doc:`uploaders`
for gaps after an outage and :doc:`fileManager` for downloads.

Measured results
----------------

Paired ``core3`` builds on the locked PlatformIO ESP8266 Arduino core 3.1.2 toolchain:

.. list-table:: Firmware size comparison (ESP-12E, 4 MB flash)
   :header-rows: 1

   * - Metric
     - Reimagined ``57e33067``
     - This fork ``4f56c100``
     - Delta
     - CI gate
   * - Program flash (of 1,044,464 B)
     - 782,037 B (74.9%)
     - 759,653 B (72.7%)
     - -22,384 B
     - 85% (887,794 B)
   * - Static RAM (of 81,920 B)
     - 42,952 B (52.4%)
     - 42,464 B (51.8%)
     - -488 B
     - 55% (45,056 B)
   * - Built ``firmware.bin``
     - 786,192 B
     - 763,808 B
     - -22,384 B
     - n/a
   * - Embedded web UI (gzip)
     - 12 files, 129,044 B
     - 8 files, 89,487 B
     - -4 files, -39,557 B
     - n/a

Host-model and synthetic measurements (not live ESP8266 hardware):

* **Combined Home Assistant and InfluxDB replay heap peak (PR #20).** Fell
  from 15,749 B to 4,839 B requested heap bytes across three overlapping
  polling clients and an active InfluxDB upload. ``/status?inputs=yes&outputs=yes``
  fell from 4,510 B to 65 B.
* **FAT cluster-chain walks on 32 KiB clusters (PR #9).** Current ``s-30s``
  fell from 49,273 to 379 links, History midnight from 32,268 to 138 links,
  and History Jan 1 from 28,387 to 52 links.
* **Sampling host cycle cost (PR #21).** Fell from 18.45 us (44,277 TSC ticks)
  to 12.57 us (30,157 TSC ticks) per 60 Hz cycle on x86-64 GCC 13.3 ``-O2``,
  with healthy-input outputs bit-identical across 42 waveform cases and 36,006
  phase-sweep pairs.
* **Home Assistant compatibility (PRs #10, #20, #23, #25).** ``/status`` and
  ``/query`` response bodies matched byte for byte in host replays.
* **Host tests (PR #25).** 437 passing native Unity cases across 28 suites
  under ``IOTA_CORE_TEST=1`` with ASan and UBSan, plus 6 Python build-script
  tests (up from 282 native cases across 26 suites on ``57e33067``).

Accepted residuals
------------------

* Plain HTTP admin requests use Digest ``qop=auth``, which does not authenticate request bodies. Protect the LAN and admin path.
* Physical access to the SD card can replace or remove trust records and data logs.
* Power loss during eboot's in-place flash copy (a few seconds during reboot after an OTA install) can require USB recovery.
* The 42-day routine restart (``Boot::Calendar``) stays enabled until a hardware soak verifies all remaining wrap paths.
* Compacting a full 256-record auth marker log erases and rewrites the EEPROM sector, briefly exposing the factory calibration bytes during power loss (same window as calibration saves).
* Diagnostic LED flash codes blink only red because green shares GPIO0 with ADC0 chip select.
