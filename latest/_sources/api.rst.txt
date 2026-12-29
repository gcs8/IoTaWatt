=========================
HTTP API for integrations
=========================

This page describes how to read measurements and status. It also covers
the file operations used by the web pages.

Data plane and control plane
----------------------------

The HTTP server separates two endpoint groups:

* **Data plane.** Read-only endpoints for measurements and device status
  (``/api/v1/info``, ``/status``, ``/metrics``, ``/query``, ``/feed/list.json``,
  ``/feed/data.json``). These never return configuration secrets, passwords,
  API keys, or arbitrary files.
* **Control plane.** Configuration, file manager, passwords, commands, and
  firmware update endpoints used by the web UI. Control-plane routes are not a
  stable integration API. Requests that change something get HTTP 428 if
  ``Origin``, or without it ``Referer``, names another address than ``Host``,
  unless they carry ``X-IotaWatt-Request``. Scripts normally send none of
  these. A state-changing ``GET /command`` with a ``User-Agent`` that starts
  with ``Mozilla/`` and without ``X-IotaWatt-Request`` also gets 428. The body
  is a page with a button that sends the command. None of this stops DNS
  rebinding on a meter without an admin password. See
  :doc:`passConfig`.

Authentication uses HTTP Digest (``qop=auth``) over plain HTTP:

* ``user`` accesses the data plane only. Give integrations a ``user`` login.
* ``admin`` accesses both planes.

With no admin password set, both planes are open to the network. Set an admin
password and a separate user password under **Setup -> Passwords** (see
:doc:`passConfig`).

Read mode and metrics token
---------------------------

``POST /auth`` is an admin operation. Send the same body as the password
page: a JSON object encoded with standard Base64, as ``text/plain``. Do not
put passwords or tokens in a URL. With a password set, use HTTP Digest as
``admin`` and include ``oldadmin`` (the current password) in the object.
Base64 is not encryption. Use only a trusted network.

These fields work without resending ``newadmin`` or ``newuser``:

* ``readMode``: ``login`` requires a login, ``lan`` allows anonymous reads
  on the same subnet, and ``open`` allows reads from any subnet. See
  :doc:`passConfig` for what viewers can see. Existing password requests
  with ``localAccess`` still choose ``lan`` or ``login``. An explicit
  ``readMode`` takes precedence. Omitted settings stay unchanged.
* ``metricsToken``: ``generate`` or ``rotate`` replaces the previous token
  and returns the new token as plain text **once**. Save it immediately.
  ``clear`` revokes it. Issuing one requires an admin password. Clearing
  the admin password also revokes the token.

For example, before encoding, a request to keep both passwords, require a
login for reads and issue a new token looks like this:

.. code-block:: json

   {"oldadmin":"<current password>","readMode":"login","metricsToken":"generate"}

Changes need a writable SD card. HTTP 503 ``Saved on SD only`` means the
change is already active, but the flash copy could not be confirmed. Keep
that card installed and retry with the **new** password if you changed it.
Rotate again if you did not receive the token. Do not rely on the previous
password, mode or token being replaced in flash until the save succeeds.
If the card is unreadable at restart and a newer flash commit is pending,
the unit locks and retries instead of using the previous settings.

Data plane endpoints
--------------------

All data-plane endpoints accept ``GET`` requests and return JSON unless noted.

``/api/v1/info``
^^^^^^^^^^^^^^^^

Ask once when a theme starts. This uses the same read permission as
``/status``. It does not ask a viewer to log in as an admin.

``api_min`` and ``api`` are the lowest and highest supported API versions.
Both are 1. Check ``caps`` before using an optional feature. This firmware
supports theme selection (``themes``), gzip files (``gz``), cache
validators (``etag``), POST deletion (``remove``) and paced SD downloads
(``download-pieces``). It does not offer ``live`` or ``meta``. Use
``/status?inputs&outputs`` and ``/query?show=series`` for readings and names.
On older firmware a 404 means use the old routes. On 503 wait for
``Retry-After`` and try again.

``name`` is the device name. ``product``, ``fw``, ``build`` and ``tier``
identify the firmware and boot tier. ``deprecated`` is an empty list.
``level`` describes this request: ``admin`` for an admin login or a device
without an admin password, ``local`` for a viewer admitted by the LAN rule,
and ``user`` for a user login or public read access.

``theme`` describes what opening ``/`` would show this browser now:

* ``default`` is the device setting, or ``classic`` if unset. ``override``
  is the browser's valid theme cookie, or ``null``. ``selected`` is the
  override if present, otherwise the default.
* ``served`` is the theme the device would use. ``reason`` is ``ok`` for
  the selected theme, ``missing`` for a missing, incomplete or damaged installation,
  ``no_sd`` while the card is absent or mounting, or ``boot_tier`` when
  recovery rules take priority. A read-only card can still serve themes.

Recovery and theme files
^^^^^^^^^^^^^^^^^^^^^^^^

These come from firmware flash. No setting, file on the SD card or boot tier
replaces or redirects the first two.

* ``/recovery`` is one self-contained page for repairs: health, themes, the
  configuration file, SD card files, restart and firmware. It needs the same
  read permission as ``/status``. Each repair needs the admin login. Without
  a card it shows health only. ``/recovery/`` is the same page.
* ``/recovery``, ``/login`` and ``/steadfast-api.v1.js`` are reserved. Files on
  the card with these names, with ``.gz`` or ``.src`` added, or in folders with
  these names are never served. A name such as ``/recovery-notes.txt`` is yours.
* ``/steadfast-api.v1.js`` is the optional client module for themes. See
  :doc:`themes`.
* ``/recovery/login?to=/themes/board/`` asks for the admin login and returns
  to a page of this device. It passes through ``/login`` so the browser uses
  the login on every route. ``to`` is a path of at most 128 printable ASCII
  characters without ``?``. Anything else leads to ``/recovery``.
* ``/tables.txt`` lists the CT and VT models. The copy on the card is used if
  there is one, because the firmware reads its phase corrections from that
  copy. The embedded list is a fallback for browsers only. See :doc:`CTconfig`.
* ``/?ui=classic`` opens the built-in UI. ``/?ui=embedded`` now goes to
  ``/recovery``. Before Recovery existed it opened the built-in UI.
* ``/`` checks the entry page of the theme before it redirects there. A
  compressed page needs a gzip signature and a plausible length at its end.
  This finds a cut or overwritten file, not every changed byte. **Verify** in
  Recovery reads and compares all files. If no chosen theme passes, ``/`` leads
  to ``/?ui=classic&fallback=missing:<id>``, where the built-in UI says so.
* ``/themes/<id>/`` returns 404 with links to ``/`` and ``/recovery`` when that
  theme is missing or its entry page is damaged. Other missing files keep the
  plain 404.
* After login, the old ``/graph``, ``/graph2`` and ``/graphs`` routes
  return 404 even if the files still exist on the card.
* The meter protects the settings files under ``/iotawatt/``. The payload
  limit is 16 KiB for ``config.a`` and 1 KiB each for ``auth.a`` and
  ``trust.a``. The same limits apply to their ``.b`` copies.

SD file downloads
^^^^^^^^^^^^^^^^^

With ``download-pieces``, use GET with ``?download=true`` and no ``textpos``
for static SD files over 1,460 bytes. This permits sampling between bursts.
It provides no byte ranges or resume support. The meter can refuse the
request under memory pressure or stop after three seconds without progress
or two minutes total. Check the received length against ``Content-Length``.

Ordinary reads, tails, live logs, message logs, theme assets and gzip files
keep the ten-second limit and can pause sampling. Board can use the download
URL even for a text preview or a size check. On older firmware it can
resume a text download at a line boundary. For the size limit see
:doc:`fileManager`.

.. _edit-deadline:

Multipart file uploads
^^^^^^^^^^^^^^^^^^^^^^

``POST /edit`` accepts one named file with a multipart boundary of at most
70 characters. For file sizes see :doc:`fileManager`. The meter allows ten
seconds from the first request byte to store the first block (1,536 bytes
or the rest of the file). Each stored block restarts that timer. The total
limit is 20 seconds. Both limits reserve 300 ms for the reply and close.
Omit ``Expect: 100-continue``. The meter sends no ``100 Continue`` reply.

Oversized uploads return 413. A timeout after the headers returns 503 if
the connection still works. A disconnect before publication cancels the
upload. If the completed file cannot take its name, the meter returns 500
and leaves ``<name>.part`` on the card.

Flash uploads need no writable card. The flash path excludes ``/esp_spiffs``.
A new name can use 31 bytes. Replacements need room for the rollback name
``/~/<its name>``. Reserve that folder and ``/.edit-xxxxxxxx`` (eight
lowercase hexadecimal digits). Startup checks up to 32 ``/.edit-`` names.

Only the transfer build offers ``/xfer/`` for bulk log imports. During a
transfer it returns 409 for authenticated ``POST /edit``.

Deleting files
^^^^^^^^^^^^^^

``POST /api/v1/remove?path=/user/old.txt`` deletes a file, or a folder with
everything in it. It needs the admin login and ``X-IotaWatt-Request: 1``, and
takes no body::

    curl --digest --user admin -X POST -H 'X-IotaWatt-Request: 1' \
      'http://iotawatt.local/api/v1/remove?path=/user/old.txt'

``DELETE /edit?path=...`` does the same with the same rules. Prefer POST if
``caps`` has ``remove``: some network intrusion protection takes any HTTP
DELETE for an attack and then blocks the computer that sent it for minutes.
Older firmware answers the POST with 404 and deletes nothing. Use DELETE there.

* ``400``: no such file, no ``path``, a path the meter doesn't accept, or a body.
  This is also the usual answer for ``config.txt``. The meter keeps its
  settings elsewhere, so there is normally no such file on the card.
* ``423``: a protected path such as Current or History. Board imposes
  additional restrictions (see :doc:`fileManager`).
* ``428``: the header is missing.
* ``409``: ``Nothing deleted`` means the meter stopped before deleting anything.
  The tree contains more than 100 descendants including subfolders, exceeds
  six folder levels counting the target as level one, or cannot be read.
  ``Unsafe SD delete`` means deletion failed. Some entries may already be gone.

``/metrics``
^^^^^^^^^^^^

Disabled by default. Turn it on in the Board theme under **Setup -> Uploads ->
Prometheus**, or add ``"metrics": true`` at the top level of ``config.txt``, to
stream Prometheus text format 0.0.4. Use HTTP GET, for example:

.. code-block:: yaml

   scrape_configs:
     - job_name: steadfast
       metrics_path: /metrics
       scrape_interval: 30s
       scrape_timeout: 10s
       static_configs:
         - targets: ['meter.example:80']

With ``true``, the same read rules apply as for ``/status``. Prometheus
cannot use HTTP Digest. Instead of opening all reads, send the token in
``Authorization: Bearer <token>``. Add these lines under the scrape job:

.. code-block:: yaml

   authorization:
     type: Bearer
     credentials_file: /etc/prometheus/meter-token

Store just the token in the file. Anyone who sees it on the network can
reuse it, but it only authorizes ``GET /metrics``. It cannot read status,
query history or change settings. The older ``"metrics": "open"`` option
still allows anonymous access to metrics alone. Anyone who can reach it
can see channel names, consumption and device health.

With the SD card mounted, ``false`` or an absent ``metrics`` key disables
scrapes. On a cardless boot the meter cannot read this key. A saved token
or ``open`` read mode enables the diagnostic scrape under the saved read
rules. Otherwise expect HTTP 503 after login. ``steadfast_sd_ok`` is 0
when the meter has no mounted card. Like ``stats.sd_ok``, this reports the
current mount, not write health or just the boot result. It becomes true
on a successful late mount and false if the meter stops using the card.
Only in that stopped state does status include ``stats.sd_quiesced: true``.
A different card ID stops access immediately. An unanswered ID command
(CMD10) fails the I/O but preserves pending writes. Failed checks spanning
30 seconds without a successful check stop access and trigger a remount.
A gap of 30 seconds or more between failures starts a new streak. Three
consecutive failures of one log operation in separate retry intervals
also trigger recovery, except for reads and seeks. A stalled pending write
has its own 30-second watch. If a remount produces no durable Current record,
the next writer-triggered recovery waits at least 30 seconds, then 2, 8 and
30 minutes. The mounted card remains available during this delay. Recovery
admits at most six mounted candidates per rolling hour of uptime, including
those later rejected. ``sd_remounts_total`` counts only published runtime
remounts since boot. The five-minute DataStall restart and cap still
apply to unresponsive cards. Some stuck cards may need a physical power cycle.

``stats.sd_readonly`` and ``steadfast_sd_readonly`` distinguish a card
that rejected a sector write but still answers an identity check and an
uncached read. In this state ``sd_ok`` stays true, ``sd_recovery`` is 9
and ``storage_state`` is 3 (degraded). Replace the card. The meter pauses
SD writers, including settings changes and transfer, but keeps serving
the existing logs. While the card explicitly refuses writes, successful
read checks every five seconds prevent a DataStall restart without claiming
a durable record. A read failure sends the card back through normal recovery.
If a write probe times out or cannot be verified, reads alone no longer
postpone the capped DataStall restart.

Queries and feeds can also use eight recent five-second boundaries in RAM
for live polling if enough memory is available. Otherwise the meter logs a
warning once and serves stored data only. Live readings do not advance
``last_durable_key``. A missing boundary outside that window is not a fresh
reading. RAM samples and pending energy do not survive a reboot.

While the card stays readable, the meter tries to create an empty file
named ``/iotawatt/IWPROBE.TMP`` at most once every 30 seconds, subject to
the remount limit and retry delay. On later visits it reads the entry
from disk, removes it and checks that it is gone before starting a normal
remount at the same rate. A healthy mount also removes leftover probes
one at a time, with a 16 ms wait budget each. If one check cannot get past a
single entry, harmless empty files can stay until a later mount. Reserve this
name and the old ``IWxxxxxx.TMP`` names (six uppercase hexadecimal digits) in
that directory for the meter.

On the same card and log pair, Current can carry pending energy across
repeated remounts and recheck an uncertain History baseline when writes
resume. It fills up to 70 minutes of overdue keys, one per dispatch. Longer
gaps skip to the latest boundary. Do not infer the load profile from these
records. See :doc:`troubleshooting`.

.. _card-phases:

``stats.sd_mhz`` and ``steadfast_sd_mhz`` report the requested SPI setting
(25, 8 or 4 MHz, 0 offline), not a measured bus frequency. A warm restart
remembers the reduced rate. A failed mount at the data clock can lower
that rate. An initialization timeout (including ACMD41) cannot. The meter
also steps down once after three consecutive CID timeout recoveries in
15 minutes if each succeeds on the first attempt with the same card and
log selection. A failed attempt, a replacement or a different recovery
cause breaks the streak. Ordinary log errors alone do not lower the rate.
Only a cold boot starts over at 25 MHz. ``sd_cid_failures_total`` counts unanswered CID
checks since boot, including mount failures. ``sd_recovery`` is 0 ready,
1 resetting, 2 checking the transfer selector, 3 inspecting the card,
4 refreshing credentials, 5 loading configuration, 6 publishing, 7 waiting
to retry, 8 absent or 9 suspect. These fields have the ``stats.`` JSON and
``steadfast_`` metric prefixes. A remount publishes only after checking
credentials. Only the same CID and selected log pair may resume a pending
snapshot. A new card uses the normal startup configuration and log baselines.

The meter aborts an unfinished metrics stream after 15 seconds.

All families start with ``steadfast_``. HELP and TYPE describe each reading.
``pressure_degraded`` uses the same codes as :ref:`status-stats`.
``build_info`` reports version, build and clock, and ``time_source`` labels the
current source. ``min_heap_bytes`` is the boot low watermark. The legacy
``stats.stack`` means free heap, not the stack: ``stack_free_bytes`` measures
unused continuation stack. Check ``steadfast_log_failed``,
``steadfast_log_pending`` and ``steadfast_log_age_seconds`` for faults after
mount. Age is NaN before the first write. The JSON key on ``/status`` remains
``log_age_s``.

``steadfast_sd_io_errors_total{operation="sync"}`` counts failed log syncs.
The meter exports a counter for each operation in :ref:`status-stats`,
including zeroes. ``steadfast_sd_last_failed_op`` is a gauge with one sample
of value 1. Its ``operation`` label names the last failure or ``none``.
Neither a successful operation nor a scrape clears these diagnostics.

``datalog_*`` distinguishes Current and History. ``input_power_watts`` and
``input_voltage_volts`` use the latest status window, by channel and name.
Each non-ASCII byte in an input name becomes ``?`` on this endpoint only.
Scripted outputs require evaluation and are not scraped. ``sample_rate_hertz``
counts successful cycles per second, whereas ``sample_attempts_total`` also
counts channel visits without voltage.

``steadfast_loop_gap_max_seconds`` reports the max loop gap over the last 150-300 s.
The main loop tracks the longest interval between entries in the current and
previous 150 s buckets. A gap stays visible for 150-300 s after it ends.
Scrapes never reset the gauge. To see the largest value scraped in the last
hour, use ``max_over_time(steadfast_loop_gap_max_seconds[1h])``.

``steadfast_sampling_seconds_total`` counts seconds spent sampling since boot,
including unsuccessful attempts. To see the fraction of uptime spent sampling
over the last five minutes, use:

.. code-block:: text

   rate(steadfast_sampling_seconds_total[5m])

A high duty alone does not establish that the meter measured usable cycles.

``/status``
^^^^^^^^^^^

Streamed in 256-byte chunks. Include one or more query parameters to request
sections (for example ``/status?inputs=yes&outputs=yes`` or
``/status?wifi=yes``):

* ``stats``. See :ref:`status-stats` for field names, units and clock states.
* ``inputs``. Array of active inputs in channel order. Includes ``channel``
  plus voltage fields (``Vrms``, ``Hz``, ``phase``) or power fields (``Watts``
  string, ``Pf``, ``phase``, ``lastphase``, optional ``reversed``). Includes
  ``inputs[].sample_fault`` only during a fault (see :ref:`input-faults`).
  For power inputs, ``sample_gap_seconds`` sums the
  excess over one second between power updates, including the wait from
  activation to the first update. Slow sweeps, ADC faults, interrupted
  cycles and no-voltage probing all count if they delay updates. In transfer
  builds six or more 200 ms probes can add time even at zero load. This
  measures timing, not lost energy. It resets on input reset or reboot.
  Zero is omitted, so absence can also mean older firmware.
  The ``Watts`` field shows zero for readings strictly between -2 and +2.
* ``outputs``. Array of ``name``, ``units``, and ``value``. Scripts use the
  underlying watts whether or not the request includes ``inputs``. Live energy
  units assume one hour at the present rate. Restricted mode suppresses
  evaluation (``null``) only after a script fault.
* ``wifi``. ``connecttime``, ``SSID``, ``IP``, ``setupIP`` (chosen non-LAN
  hotspot gateway IP), ``channel``, ``RSSI``, and ``mac``.
* ``datalogs``. Array of ``id`` (``Current``, ``History``, integrators),
  ``firstkey``, ``lastkey``, ``size``, and ``interval``.
* ``integrations``. Request ``/status?integrations=yes`` for the ``name``,
  ``state`` (``ok``, ``backoff``, ``recovering``, or ``quarantined``),
  consecutive integration log ``failures``, and ``last_error_age_s`` for each
  integrator. The age is in seconds, or ``null`` before the first failure
  since startup. See :ref:`reset-integration`.
* ``uploaders``. Array of ``id``, ``status`` (``running`` or ``stopped``),
  ``lastpost``, and optional ``message``. ``running`` includes an uploader that
  retries, fails or waits for safe mode to end. One with settings the meter
  refused is missing. ``lastpost`` gives the upload position in UTC seconds.
  For PVOutput this can be the first unconfirmed interval, or a date in
  1970 or 2106 before the first reply. See :doc:`PVoutput`.
* ``device``. ``name``, ``timediff``, ``allowdst``, and legacy ``update``
  (always ``NONE``).
* ``passwords``. Boolean flags ``admin``, ``user`` and ``localAccess``
  (true for ``lan``), plus ``readMode`` (``login``, ``lan`` or ``open``)
  and ``authSource`` (``sd``, ``flash`` or ``none`` for no saved settings).
  On an unlocked meter with no admin password, the section contains only
  ``admin: false``. A locked meter cannot grant admin access. It omits
  ``passwords`` from any status reply it serves and can return HTTP 401
  for the request itself. An absent section does not mean setup is open.
  With an admin password set, only an authenticated **admin** sees the section.
  ``/status?passwords`` alone challenges for that login. Bare and
  mixed status requests omit the section for other callers. The source says
  where the active settings came from, not whether the card is still present.
  No credentials are returned.

.. _status-stats:

``/status?stats``
^^^^^^^^^^^^^^^^^

Read these fields from the ``stats`` object. Times are Unix seconds unless
marked otherwise. Counters start at boot. Reading status leaves them intact.
After the restart limit, low memory can reduce a reply to just
``pressure_degraded`` and, if applicable, ``flash_unusable``. Treat missing
fields as unknown.

**Firmware and runtime**

* ``product``: ``Steadfast``.
* ``version``: firmware version, for example ``26_12_00``.
* ``build``: first eight hex digits of the commit, plus ``+`` for local changes, or ``unknown``.
* ``cpu_mhz``: CPU clock in MHz.
* ``starttime``: estimated boot time, adjusted when the clock changes.
* ``currenttime``: current UTC time, or 0 before the clock is valid.
* ``runseconds``: elapsed seconds since startup.
* ``uptime_ms``: last recorded uptime in milliseconds.
* ``stack``: free heap in bytes. See ``stack_free_bytes`` in metrics for stack space.
* ``min_heap``: lowest free heap in bytes.
* ``min_block``: smallest recorded value of the largest free heap block, in bytes.

**Sampling and network**

* ``frequency``: line frequency in Hz.
* ``cyclerate``: samples per AC cycle.
* ``chanrate``: AC cycles sampled per second.
* ``sample_attempts``: channel visits, including those without voltage.
* ``spi_skips``: SPI bus refusals and timeouts.
* ``sample_skips``: confirmed sampling faults, excluding no voltage.
* ``max_loop_gap_ms``: longest time between loop entries in milliseconds.
* ``sampling_duty``: fraction of uptime spent sampling, including failed attempts.
* ``wifi_restarts``: radio restart attempts.
* ``syslog_sent``: syslog packets sent, without delivery confirmation.
* ``syslog_dropped``: syslog messages dropped locally.

**Clock**

* ``rtc_ok``: the hardware clock is running.
* ``rtc_lowbat``: the clock reports a low battery.
* ``lowbat``: alias for ``rtc_lowbat``.
* ``time_valid``: the meter has usable time.
* ``ntp_synced``: the meter has accepted network time since boot.
* ``time_source``: ``rtc``, ``rtc_low``, ``ntp1``, ``ntp2`` or ``none``.
* ``time_conflict``: clock sources disagree and the dispute is unresolved.
* ``time_step``: ``{when, delta, source}`` for 7 days after a step over 15 minutes, else ``null``.
* ``log_ahead``: Current or History ends more than 60 seconds ahead of UTC.

``rtc_low`` means the hardware clock was set from a single source. ``ntp1``
means one server and ``ntp2`` means corroborated network time. For a step,
``when`` is the new UTC time and ``delta`` is the signed change in seconds.

**Card and logs**

* ``flash_unusable``: true if the meter cannot open SPIFFS. Otherwise omitted.
* ``sd_ok``: the card is mounted. This alone does not establish writability.
* ``sd_readonly``: the meter can serve verified reads while writes are paused.
* ``sd_mhz``: requested SPI speed in MHz, or 0 offline.
* ``sd_recovery``: card recovery phase, 0 to 9 (see :ref:`phase codes <card-phases>`).
* ``sd_cid_failures_total``: failed card identity checks.
* ``sd_remounts_total``: runtime remounts completed and put into service.
* ``sd_quiesced``: true while card users are stopped for recovery. Otherwise omitted.
* ``sd_io_errors``: failed attempts by operation, including retries.
* ``sd_last_failed_op``: most recent failed operation, or ``none``.
* ``storage_state``: 0 waiting, 1 recording, 2 stalled, 3 degraded, 4 offline.
* ``last_durable_key``: last synced Current timestamp, or 0 if unknown.
* ``log_stalled``: Current has stopped making expected progress.
* ``log_write_errors``: failed Current write requests, including seek, read or sync failures.
* ``log_failed``: the Current logging service has failed.
* ``log_pending``: a write awaits retry.
* ``log_age_s``: seconds since the last successful Current write, or ``null`` before the first.
* ``log_hold``: normally ``null``. Otherwise ``reason`` is ``clock`` (Current
  waits for the clock, with ``last`` giving its last record), ``history``
  (Current needs History's totals), ``rename`` (History could not be set
  aside) or ``gap`` (History or an integrator is checking a long gap).
  For ``history`` and ``rename``, ``code`` is the last log result (3 for a
  read error, 4 for damage). ``since`` is the start of this wait, even if
  the reason changed. Both times are Unix seconds by the meter's clock.
  Current takes precedence. A wait expires three minutes after its last
  retry. Reminders for the same wait are at most daily. New notices and
  end messages are each limited to one per hour. The field is omitted
  without a card or in a minimal reply. See :ref:`log-clock`.
* ``history_damaged``: local timestamp of a damaged History copy found at log startup, if any.

The operation counters cover Current, History, integrators and the Current
format receipt. They stop at 4,294,967,295. Keys are ``open`` (including
folder creation and cluster checks), ``seek``, ``read``, ``write``, ``sync``,
``close`` and ``rename``. Short transfers count. A file shorter than its
published size counts as a read failure. A stale cursor after a preformat
write counts as a write failure. Missing optional receipts, rejected keys
and invalid records alone do not count.

**Recovery**

* ``safe_mode``: the recovery tier is above zero.
* ``tier``: 0 normal, 1 restricted, 2 query trial, 3 uploader trial.
* ``crash_streak``: consecutive crashes without recovery.
* ``pressure_degraded``: restart limits reached (0 neither, 1 heap, 2 fragmentation, 3 both).
* ``reset_reason``: numeric reset cause.
* ``restart_tag``: requested restart reason, or 0 for none.
* ``prior_trace``: start index in the saved trace.
* ``previous_boot``: prior uptime, heap minima, reset and trace fields, if saved.

**Update policy**

``/status?stats``, ``/status?update`` and bare ``/status`` return these at the
**top level**. A locked policy returns only the mode from this list.

* ``update_mode``: ``signed``, ``pinned``, ``unsigned`` or ``locked``.
* ``update_release_key``: the firmware includes a release key.
* ``update_persistent_unsigned``: unsigned updates remain enabled after a restart.
* ``update_warning``: warning text in unsigned mode only.
* ``update_window``: true during a temporary override. Otherwise omitted.
* ``update_pin``: fingerprint of the saved pinned key, if configured.
* ``update_also_release``: whether a saved pinned policy also accepts release signatures.

.. _input-faults:

Input fault codes
^^^^^^^^^^^^^^^^^

Read ``sample_fault`` in ``/status?inputs`` while the fault is active:

* ``2``: no voltage. The meter displays zero without counting an ADC fault.
* ``3``: SPI busy or timeout.
* ``4``: implausible bias.
* ``5``: invalid voltage reference or inferred supply outside 2.8 to 3.6 V.
* ``6``: no valid cycle in 128 visits without a good sample or known zero.

Codes 3 and 4 appear on the third faulty visit without a good reading.

.. _reset-integration:

Reset an integration log
^^^^^^^^^^^^^^^^^^^^^^^^

Use ``/status?integrations=yes`` to check the state. ``recovering`` means
catching up or confirming good writes. ``backoff`` means retrying a log
error. Failed reads of Current do not count toward ``failures``. If one log
stays in backoff while Current records normally, an admin can reset it.
**This resets the active totals.** See :doc:`integrators`.

Set an admin password first. On a trusted network, replace ``Net`` with the
exact integration name and run this command. Curl prompts for the password::

    curl --digest --user admin 'http://iotawatt.local/command?resetintegration=Net'

HTTP 200 means the device saved ``/iotawatt/integrations/Net.log`` as
``Net.log.damaged-<time>`` in the same directory and scheduled the rebuild.
``quarantined`` means the original is safe and the replacement has not yet
caught up. An existing retry timer can delay the start by up to five minutes.
Wait for ``ok``. HTTP 409 means the device is not ready or the log is already
rebuilding or rebuilt. Further requests in the same boot are refused until a
new fault occurs. HTTP 500 means the backup failed. Check the SD card and
message log rather than repeating the reset.

``/query``
^^^^^^^^^^

Returns historical data in JSON or CSV. See :doc:`query` for parameters,
``measuredSeconds`` and gaps between History and Current.

* Maximum 64 columns, 4,096-byte ``select`` argument, 128 bytes per selector.
* Explicit groups in seconds must be multiples of five.
* An integrator range returns ``null`` if the source sample is newer than
  the integration log. On a read-only card, direct inputs can still report
  from RAM. An unavailable import or export is not zero.
* Streamed with a 3-second per-chunk stall timeout and a 10-second total budget.
* Setup taking 9.8 seconds or more, unreadable endpoints, a missing clock
  or log, and safe mode tier 1 return ``503`` with ``Retry-After``.
  Unreadable mid-stream boundaries emit ``null`` and abort without a final
  chunk after three consecutive bad groups.

``/feed/list.json`` and ``/feed/data.json``
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Emoncms-compatible feed endpoints kept for external clients (Graph+ was removed
from the web UI, not these APIs):

* ``/feed/list.json`` streams ``id``, ``tag`` and ``name``. Input IDs begin
  with ``IV`` (voltage), ``IP`` (power) or ``IE`` (energy). Outputs use
  ``OV``, ``OP``, ``OE`` or ``OO`` (other units). Discovery skips output
  names containing spaces. Allocation failure closes the stream without a
  final chunk.
* ``/feed/data.json?id=<id>[,<id>...]&start=<ms>&end=<ms>&interval=<s>`` (or
  ``mode=daily|weekly|monthly|yearly``) validates bare and bracketed ID lists
  before allocating (empty entries, malformed brackets, and invalid prefixes
  return ``400``; unknown names with valid prefixes yield ``null``). Bounds:
  at most 64 IDs, 2,048 decoded ID bytes, 2,001 inclusive rows, and 8,192
  values (rows times IDs). Larger requests return ``400``. Times are unsigned
  (past 2038 safe), out-of-range points return ``null``, and missing
  ``interval``/``mode`` returns ``400``.

Energy feeds (type ``E`` in ``IE`` and ``OE``) return cumulative kWh.
Subtract two readings for an interval. See :ref:`running-energy` for limits
on ``OE``. ``/query`` returns interval energy for ``.wh``. It treats rows
under a minute with rounded History boundaries as empty. Feed data can
show different gaps.

Both feed routes enforce heavy-request memory and per-IP rate admission.

Errors and admission limits
---------------------------

Send the request line and headers within 2 seconds of the first byte. The
meter keeps sampling while it waits and closes incomplete requests on timeout.
The limit is 16 KiB on the wire, with 9,216 bytes for the request line and
headers. Of a ``Cookie`` header only the theme choice counts toward the 9,216
bytes. The request line may have 4,608 bytes, counted as sent, with percent
encoding. A body normally gets 10 seconds plus the time it needs at about
1.3 KB/s, up to 10 minutes, and may pause for up to 30 seconds. Multipart
``POST /edit`` has :ref:`shorter deadlines <edit-deadline>`. Multipart
bodies require one positive decimal ``Content-Length``. Query arguments
and form fields together may total 32.
A comma-separated list of selectors or feed IDs counts as one argument.

* ``400``. Bad request or exceeded query/feed parameter limits.
* ``401``. Login required (Digest challenge in ``WWW-Authenticate``). Unauthenticated
  requests with bodies are rejected before reading the body and closed.
* ``413``. Request body too large (over 1 KB on data-plane paths, over 16 KiB
  for config uploads, about 24 KB on other non-upload routes, or chunked body).
* ``414``. Request line too long or too many query arguments.
* ``423``. A protected file, or an action that needs an admin password to be set.
* ``428``. The request needs ``X-IotaWatt-Request`` (``X-IotaWatt-Update`` for
  firmware updates) or comes from another web site. Nothing was changed.
* ``503``. Busy or unavailable. Wait for ``Retry-After`` seconds and retry.

  * **Light admission** (``/query`` and ``/status`` without ``stats``).
    Requires free heap above the 6,000 B floor and a largest free block of at
    least 2,048 B.
  * **Heavy admission** (``/status?stats``, ``/metrics``, ``/feed/*``, directories,
    multipart uploads and paced downloads). Requires at least 10,000 B free
    heap and a 4,096 B largest block.
  * **Recovery hold.** Admission reopens after 3 seconds continuously above the
    active thresholds.
  * **Per-IP rate limit.** Each caller IP may send 10 heavy requests back to
    back, then 1 per 400 ms. ``401`` Digest challenges do not spend tokens.

The meter never answers ``403``. Some network intrusion protection takes one for
an attack and then blocks the computer that got it from the meter for minutes.
Older firmware sent ``403`` in place of ``423`` and ``428``.

Compatibility
-------------

Home Assistant (``ha-iotawattpy 0.3.0``) reads ``/status?wifi=yes`` and
``/status?datalogs=yes`` on connection. Every 30 seconds it requests:

* ``/status?inputs=yes&outputs=yes`` for channels and outputs.
* ``/query?show=series`` for input names and units in ``series`` array order.
* ``/query?select=...`` for readings and Wh totals. Daily totals use
  ``begin=d`` and ``group=all``. Lifetime queries use a log start time.

Keep input order, ``wifi.mac``, ``inputs[].channel``, ``outputs[].name``
and ``outputs[].units`` stable. The client does not poll ``stats`` or use
``stats.product`` or ``stats.version`` for identification. See :doc:`homeAssistant`.
