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

If Current or History is too damaged to open, the meter normally sets the
log aside and starts a fresh one. A failed rename stops writes to that log.

A power cut while creating ``/iotawatt`` or ``/iotawatt/integrations`` can
leave an empty file in place of the folder. The meter can replace it with
the folder if it is a plain file with no space allocated.

While the meter has power, it can keep unsaved energy as it tries to
reconnect to the same card. Several minutes of energy can appear in one
reading when writes resume. Do not use that spike to estimate peak demand.
Power loss, a restart or a card swap can lose unsaved readings.

If Current is missing or empty, History may hold the only copy of the
totals. ``Current held: History baseline unreadable`` means the meter is
trying to read them before it starts a new log. The number in parentheses
is the log result code, also shown as ``log_hold.code`` in ``/status?stats``.

* **Sectors can't be read (3):** the meter waits without a limit. If this
  persists, preserve the card and restore the matching logs from backup.
* **The contents are damaged (4):** the meter waits an hour. If you repair
  History or insert another card with intact logs in that time, the totals go on.
  Otherwise it renames the file to ``histlog.log.damaged-<time>``, logs ``History
  was damaged for an hour. Energy totals start again from zero.`` and starts new
  logs.

Only time on a working card counts toward the hour. A missing, unresponsive or
read-only card pauses it. Another card or a restart starts it again. The meter
doesn't restart itself during the wait, but it does if the card is missing for
about five minutes or if the file can't be renamed. Removing the file or
replacing it with an empty one doesn't recover the totals. If ``log_hold``
reports ``rename``, the meter could not set History aside. Preserve the
card with a card reader and restore the matching logs on a working card.

When totals start again, Home Assistant first shows the meter as unavailable,
then its daily energy sensor starts again near zero. Its statistics subtract that
day's earlier energy once, and the next day is normal. InfluxDB gets a gap and no
wrong values.

Disabling every input while waiting for the baseline pauses the logging
watchdog. Sampling starts a fresh five-minute deadline when inputs return.
After two DataStall restarts without a durable Current write, the meter
logs ``StorageHeld`` once per boot. It keeps retrying but suppresses further
DataStall restarts until a Current write reaches the card.

Sectors that can't be read
^^^^^^^^^^^^^^^^^^^^^^^^^^

One unreadable sector doesn't stop logging. If the next record belongs in one and
the card otherwise works, the meter writes the whole sector and reads it back.
That usually makes the card repair it. The message log shows ``IotaLog: rewriting
an unreadable sector of ...`` once after each restart. If the sector stays dead,
the meter keeps the 5-second log as ``.damaged-<time>``, starts a new one and
continues the totals. A dead sector in the history log stops only that log, until
the sector can be read again or the card is replaced.

While catching up, History retries the first unreadable minute in Current
for up to 35 minutes. It then repeats its last total across the gap. If it
cannot read that total either, it waits and tries again.

If History ends before Current starts, the meter normally fills a short
gap with the last History total. If that record is corrupt, the meter
leaves the gap and resumes from Current.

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

A full five-second log takes 1.6 GB. The meter never deletes copies it
sets aside. Logging stops when the card fills. See :ref:`set-aside-logs`
for how to save and remove old copies.

.. _log-clock:

Long gaps and logs ahead of the clock
-------------------------------------

If Messages reports **year-long gap** (``log_hold.reason`` is ``gap``),
check the meter's date and network time. For gaps of about 360 days or
more, History and integrators wait while Current is ahead of UTC. They
also need either an accepted network time update without a conflict or
24 hours of new Current records after the gap.
Almost filling a smaller Current log once is enough. Those records survive a
restart. History resumes at the next available minute and leaves the gap empty.

Meanwhile live watts are right, but import and export are missing. Integrators
then catch up from Current and keep their earlier readings. If an uploader
sent readings during the wait, their import and export stay missing on the
server.

Check the meter's date and network time first. ``log_ahead`` means the newest
Current or History timestamp is over 60 seconds ahead of the meter. It does
not by itself mean Current stopped. With ``log_hold.reason`` set to ``clock``,
Current waits for the next interval after ``last``. Live power readings
continue, but the new energy is only in memory. A restart loses it and does
not correct a future date in the log.

With a trusted RTC and corroborated network time in agreement, the meter can
rotate the logs automatically after seven days. Without that confirmation
the wait can last years. Before starting new logs, check that the meter's
date is right, network time is valid and synced, and there is no clock
conflict. If the log date is wrong, an admin with a password can start new
logs while ``log_ahead`` is true and the card is writable. Back up the
card and check free space first.
Open ``/command?rotatelogs=yes`` on the meter in a browser and confirm.
Do not automate this request. It can take effect without a prompt.

Rotation sets aside History, configured integration logs and Current with an
``.ahead-<utc>`` suffix. They still take up space but no longer appear in
queries. The meter restarts, loses unsaved readings and starts totals from
zero. A failed rotation also restarts the meter. If it fails, check the card
and the saved files before trying again.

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
wait after a failed sync. While pressure persists, they retry no sooner
than five seconds after the previous failure. The first failure starts a
60-second grace period. At expiry the next check restarts without another
card wait. A pending update-headroom restart needs no further log write.
The last unsynced record can be lost. Other planned restarts proceed after
one attempt. Watchdog and supervisor resets never access the card.

One good observation for that cause or a sampling gap over ten seconds
cancels both the pressure interval and the pending restart. For example,
85 seconds of low heap followed by one good sample will not restart a unit
whose card keeps failing. A fresh episode must qualify again, even if the
web server is still refusing requests. The sync deferral warning goes to
serial and configured remote logging at most once per ten minutes, not to
the failing card.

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

Leave the files in place during a read error. The meter retries after
5 seconds, then 30 seconds, then every 5 minutes while the error persists.
While locked, it returns HTTP 401 on protected routes. If the current flash
copy works, you can still sign in while the meter rechecks the mounted card.
A failed recheck produces a reminder at most once an hour. A successful
flash repair logs the generation once. Matching copies need no refresh.

Without a usable flash copy, loss of a previously unreadable file stops
timed retries rather than opening access or importing an older ``auth.txt``.
The evidence from those reads and the highest verified generation stay in
memory until reboot or a successful physical clear. A remount checks the
card again but does not reset that generation. Rebooting does **not**
guarantee access: the configured marker and flash records survive it.

After an interrupted save, a meter without the card may not know whether
new credentials took effect. It stays locked rather than accepting an old
password. Put the original card back so it can check the saved settings.
If the card is lost, USB ``auth clear`` can erase the flash copies and
marker without a card. It cannot erase credentials on a missing card.
Keep the meter on a trusted network and set a new password as soon as a
writable card is available.

To reset damaged or missing credentials with the card present:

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
stale, open ``http://<device>/recovery`` and click **Stop using web pages from
the SD card**.

Recovery page
^^^^^^^^^^^^^

``http://<device>/recovery`` is built into the firmware and uses nothing from
the SD card, so it opens with a broken theme, a broken configuration, no card
or in safe mode. Use it to pick, install or delete a theme, edit or restore
``config.txt``, manage files, restart, leave safe mode or install firmware.
Saving the configuration first copies the old one to ``/backup`` on the card
and keeps the five newest copies. These files can hold upload passwords, so
only an admin can read them.

If the device is short of memory, Health shows one line that says so. Restart
still works. It doesn't wait for the other readings. If something is still
running, the page names it and asks before Restart stops it.

After a firmware upload the page waits for the device to restart, even if the
connection drops once the whole image was sent. If the device answers without
having restarted, the page says so.

The page never asks for a password. Your browser does. Set device passwords
and Wi-Fi details in the built-in UI at ``http://<device>/?ui=classic``. Without
a card, Recovery shows health only.

HTTP 503 ("Busy, try again shortly")
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

The firmware answers HTTP 503 with ``Retry-After`` instead of exhausting heap
or returning corrupted data:

* **Memory admission.** Above the 6,000 B heap floor, light
  ``/status`` (without ``stats``) and ``/query`` require at least a 2,048 B
  largest free block. Heavy routes (``/status?stats``, ``/feed/*``, directory
  listings, multipart uploads) require 10,000 B free heap and a 4,096 B largest
  block. Admission reopens after 3 seconds above those thresholds.
* **Pressure diagnostics.** During memory refusal, station GETs of bare
  ``/status`` or ``/status?stats=yes`` need at least 4,096 B free heap and
  a 1,024 B contiguous block for the login challenge and headers. Below
  either floor they get 503 instead of a challenge. With enough room, the
  normal login applies regardless of restart counts. An authorized caller
  gets 503 unless a restart cap has been reached. In that case the reply
  contains only ``stats.pressure_degraded`` and the rate limit still
  applies. Normal admission always returns full status for the sections
  requested, even on a capped unit.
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
