===============
Troubleshooting
===============

LED indicator
-------------

IoTaWatt has a bi-color external LED (red and green). In this fork, the green
LED shares GPIO0 with the ADC0 chip-select line, so the error timer drives only
the red LED. **Diagnostic flash codes therefore differ from upstream
IoTaWatt.**

Steady and setup states
^^^^^^^^^^^^^^^^^^^^^^^

* **Steady dull green.** Normal operation with Wi-Fi connected and the
  real-time clock running.
* **Steady dull red.** Normal sampling, but either Wi-Fi is disconnected or the
  real-time clock is not running. Check whether the web interface opens from
  the LAN. If it opens, check RTC status on :doc:`status` (the CR1220 battery
  or NTP connectivity). If it does not open, see :doc:`connectWiFi`.
* **Pulsing red over green.** The setup hotspot is open while sampling
  continues. See :doc:`connectWiFi` for when the hotspot opens and how to join
  it.
* **Not illuminated.** Check the 5 V DC USB power supply and cable. Try another
  power supply before suspecting hardware failure.

Red-only error flash codes
^^^^^^^^^^^^^^^^^^^^^^^^^^

Count the red flashes between pauses:

* **1 red flash.** No configuration file found on the SD card. Check that the
  card is seated and has a valid configuration (``/iotawatt/config.a``/``.b``
  or legacy ``config.txt``).
* **2 red flashes.** SD card initialization failed. Startup tries 25, 8, and
  4 MHz and retries once a minute without blocking the web server. While no
  card is mounted, the unit serves embedded UI pages and ``/status?stats`` but
  refuses maintenance writes. Power off, reseat the card, or test the card in a
  computer.
* **3 red flashes.** Fatal halt. Inspect the message log or connect a 115200
  baud USB serial terminal for boot diagnostics.
* **4 red flashes.** Configuration could not be parsed. An authenticated admin
  can download the stored bytes via ``GET /config.txt`` and upload a repaired
  file (using the ``X-configSHA256`` header), or inspect the card on a
  computer.
* **5 red flashes.** Diagnostic log dump (reserved).

Unlike upstream firmware, this fork never shows a continuous alternating
red-green auto-update sequence. If you see alternating red-green blinks, the
unit is running upstream firmware.

Data log damage and recovery
----------------------------

This fork never auto-deletes a damaged data log. If ``Current`` or ``History``
cannot establish valid bounds at boot or during recovery, the firmware
quarantines the file by renaming it aside and starts a fresh log (or disables
writes if the rename fails). You can inspect quarantined files on a computer.

Sectors that can't be read
^^^^^^^^^^^^^^^^^^^^^^^^^^

One unreadable sector doesn't stop logging. If the next record belongs in one and
the card otherwise works, the meter writes the whole sector and reads it back.
That usually makes the card repair it. The message log shows ``IotaLog: rewriting
an unreadable sector of ...`` once after each restart. If the sector stays dead,
the meter keeps the 5-second log as ``.damaged-<time>``, starts a new one and
continues the totals. A dead sector in the history log stops only that log, until
the sector can be read again or the card is replaced.

At a restart, unreadable sectors are gaps in a log, as long as its newest record
can be read. If they may hide newer records, the meter scans again for 11 minutes.
Then it gives up at most 32 sectors at the end: up to 5 minutes 20 seconds of
5-second records, or 64 minutes of the history log. Before the next record it writes
zeros over them, so that old records can't turn up behind new ones later. They can't
be recovered from the card after that. A sector that can be read again by then is
kept. The message log shows ``IotaLog: gave up unreadable records of ...``. If one of
the sectors doesn't take the zeros, it counts as dead, as above.

Don't install older firmware within about an hour after the message "gave up
unreadable records". The original firmware would delete a log that has wrapped.

If more than 32 sectors can't be read, the meter sets the history log aside after
half an hour and rebuilds it from the 5-second log, or sets the 5-second log aside
after 35 minutes and continues from the history log. If neither can be read, it
waits. It meters in RAM meanwhile. A power cut or restart during that time loses that
energy.

Some cards don't answer for a moment after a sector they can't read. The meter waits
up to 1.2 seconds for them. A card that is silent for longer after each of these
sectors can keep a log from opening. Replace it.

Set-aside files are never deleted, and a full 5-second log takes 1.6 GB. Copy them
to a computer and delete them. Logging stops when the card is full.

Clock ahead of logs (``log_ahead``)
-----------------------------------

If a log's newest timestamp is more than 60 seconds ahead of device UTC time,
``/status?stats`` sets ``log_ahead: true`` and the logger pauses writes until
time catches up. If ``log_ahead`` persists for seven days while corroborated
NTP (``ntp2``) and a trusted RTC agree, the firmware automatically
quarantine-rotates History, configured integration logs, and Current using a
``.ahead-<utc>`` suffix and restarts.

An authenticated admin can rotate earlier with ``GET /command?rotatelogs=yes``.
A browser asks you to confirm it.
No log files are deleted.

Safe mode after recurring resets
--------------------------------

Watchdog and exception resets log the reset reason and trace and resume booting
instead of halting. Two CRC-protected 64-byte RTC boot-ledger slots track
crash streaks and recovery tiers. Exceptions, hardware and software watchdog
resets, supervisor restarts and unplanned software restarts count as crashes.
A stalled data log, sustained heap pressure and stuck HTTP requests have
separate restart counts. They neither add to the streak nor fail a trial.

The web server sheds load before a low-memory restart. Free heap below 6,000
bytes or a largest free block below 2,048 bytes must persist for 30 seconds
(restart tag 6). If the largest block stays below 8,192 bytes for 30 minutes,
the unit can instead restart after a data log write to restore update headroom
(tag 9). Planned restarts try to sync all open logs first. Only tags 6 and 9
wait for a failed sync, for up to 60 seconds while pressure persists. Other
planned restarts proceed even if the last record cannot be saved. Watchdog
and supervisor resets never access the card.

After a restart, the same policy requires ten minutes of healthy dispatch and
logging plus continuous recovery above its floor (ten minutes for heap,
30 minutes for update headroom). Three restarts for either cause disable that
policy. The unit keeps running and reports ``pressure_degraded`` in status
and metrics. A full day of good samples for that cause resets its budget once
dispatch and logging are healthy. Power-on or a replacement image starts a
fresh budget. These limits do not disable the supervisor or watchdogs.

* **Tier 0 (Normal).** All services enabled. Ten minutes of continuous healthy
  progress clears the crash streak.
* **Tier 1 (Restricted).** Entered after three crashes without recovery.
  Sampling, logging (if healthy), Wi-Fi/time recovery, embedded status/admin
  pages, and signed firmware updates stay available. Uploaders pause (still
  honoring stop/remove), ``/query`` and ``/feed/*`` return HTTP 503 with
  ``Retry-After``, and ``/status?outputs`` continues to report values unless
  the reset trace points to a script fault. In that case only the values
  become ``null`` until the query trial.
* **Tier 2 (Query trial).** Entered automatically after 30 healthy minutes in
  Restricted mode. Re-enables queries for a 10-minute trial.
* **Tier 3 (Uploader trial).** Entered after 10 healthy minutes in tier 2.
  Re-enables uploaders for a 10-minute trial before returning to tier 0.

If a trial crashes, the unit returns to Restricted mode and backs off the next
wait (30, 60, 120, 240, then 360 minutes). An authenticated admin can advance
one trial immediately with ``GET /command?safemode=exit``. A browser asks you
to confirm it. Inspect
``safe_mode``, ``tier``, ``crash_streak``, ``reset_reason``, ``restart_tag``,
and ``previous_boot`` in ``/status?stats``.

Locked credentials recovery
---------------------------

As **admin**, check ``passwords.authSource`` in ``/status?passwords``.
If it says ``flash``, the meter is using its onboard copy. Try the same
login even if the SD card is missing or damaged. Replacing the card with
a blank one does not remove a password. If the meter knows it had settings
but neither the card nor flash has a usable copy, it locks access rather
than admitting everyone.

If the log says ``Auth: credentials unreadable, access locked. Retrying.``,
leave the files in place. The unit retries after 5 seconds, then 30 seconds,
then every 5 minutes. Protected routes still return HTTP 401 during retries.
If an unreadable slot disappears, the unit stays locked rather than opening
access or importing an older ``auth.txt``.

Recovery from damaged or missing credentials requires physical access:

1. Power off the unit and put the SD card in a computer. Image the card first
   if you need its data.
2. Delete ``/iotawatt/auth.a`` and ``/iotawatt/auth.b``. Also delete
   ``/iotawatt/auth.txt`` unless you want that legacy password imported.
   Reinsert the card.
3. Connect USB, open a serial terminal at 115200 baud, and power up.
4. Send the exact line ``auth clear`` and press Enter (if nothing prints, press
   Enter once and type it again).
5. The unit erases its flash credentials, replies ``auth marker cleared``
   and reloads credentials. With no auth files present it opens like a new unit. Set an
   admin password immediately.

``auth clear`` replies ``auth marker kept`` if a slot is valid or an I/O error
prevents checking the mounted card. Clearing the marker cannot unlock damaged slots.

Web pages and HTTP errors
-------------------------

Broken SD web UI override
^^^^^^^^^^^^^^^^^^^^^^^^^

The web pages are built into firmware flash. If **Use web UI files from SD
card** is enabled under **Setup -> Device** and a file on the card is broken or
stale, open ``http://<device>/?ui=embedded`` to load the built-in pages, then
turn the SD override off.

HTTP 503 ("Busy, try again shortly")
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

The firmware answers HTTP 503 with ``Retry-After`` instead of exhausting heap
or returning corrupted data:

* **Memory admission.** Above the 6,000 B heap floor, light
  ``/status`` (without ``stats``) and ``/query`` require at least a 2,048 B
  largest free block. Heavy routes (``/status?stats``, ``/feed/*``, directory
  listings, multipart uploads) require 10,000 B free heap and a 4,096 B largest
  block. Admission reopens after 3 seconds above those thresholds. If either
  restart cap is reached, bare ``/status`` and ``/status?stats=yes`` still
  return just ``stats.pressure_degraded`` during memory refusal. Login and
  rate limits still apply.
* **Per-client rate limit.** Each caller IP gets a burst of 10 heavy requests,
  refilling 1 per 400 ms (401 Digest challenges do not consume tokens).
* **Safe mode or unreadable log bounds.** ``/query`` and ``/feed/*`` return 503
  in safe mode tier 1, or when the clock, config, or requested log endpoint
  cannot be read.

Clients that retry (including Home Assistant) recover automatically. For custom
scripts, honor ``Retry-After`` and slow down polling. See :doc:`api`.

Firmware upload pauses logging
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

While a firmware image is uploaded and verified, sampling and logging pause. A
short data gap during the update is normal. Transfers have a 10-minute datalog
watchdog lease. If a transfer exceeds that limit, the unit restarts into the
previous firmware with nothing half-installed; upload again over a better link.
