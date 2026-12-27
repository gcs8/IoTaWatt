====================
Device configuration
====================

A steady dull green LED indicates normal operation with Wi-Fi connected and the
real-time clock running. If the LED is off or blinking, see
:doc:`troubleshooting`.

Open ``http://iotawatt.local`` (or ``http://<device-name>.local`` if renamed,
or the unit's IP address) in a browser, then select **Setup -> Device**.

Device name
-----------

Change **Device name** to an 8-character name to give each IoTaWatt on your
network a unique hostname. The built-in UI restarts the unit when you save a new
name. Board's Setup shows the new address and offers the restart. Access the
device afterward at ``http://<newname>.local``. The device name also serves as
the setup hotspot WPA password when it is 8 to 63 bytes long.

While passwords are set, the device name cannot be changed because it is part
of the Digest authentication realm hash. Remove passwords first, rename the
device, and set passwords again.

Time zone
---------

Pick your time zone from the list; its daylight saving rules are included. The
list marks the browser's zone and previews the resulting local time before you
save. The default zone is UTC.

If your zone is not listed, choose ``Other: enter the UTC offset``, enter the
offset in hours (-12 to 13, half-hour steps allowed), and enable **Allow
Daylight Time** if your region uses one of the built-in DST rules (most of
North America, Europe, Australia, and New Zealand).

All measurements are stored in UTC. The time zone affects only local-time
display in :doc:`messageLog` and local-time queries.

Time servers and time policy
----------------------------

Steadfast syncs time over NTP asynchronously with 3-second DNS and UDP
deadlines. **Time server(s)** accepts up to three comma-separated hostnames or
IP addresses. Left blank ("automatic"), the firmware uses servers announced via
DHCP option 42, or falls back to ``time1.google.com`` through
``time4.google.com``.

**Time sync interval** sets the check interval in minutes (5 to 1440; default
60). Between checks, the firmware holds time with the onboard PCF8523 or M41T81
RTC and a 64-bit monotonic millisecond clock.

Time acceptance follows ``Firmware/TIME_POLICY.md`` (Time policy v2.1):

* Single-source NTP corrections only slew system time (at most 1% rate) and
  never step the clock backward.
* Large steps require two distinct agreeing IP addresses. Disputes over 15
  minutes against a trusted RTC raise ``time_conflict`` and require six
  corroborated confirmations spanning at least six hours before stepping.
* Missing or damaged data logs never affect time acceptance. If logs stay more
  than 60 seconds ahead of corroborated time and a trusted RTC for seven days,
  the firmware quarantine-rotates the logs automatically (or an admin can run
  ``GET /command?rotatelogs=yes``).

Wi-Fi access points
-------------------

**Move to the strongest Wi-Fi access point** (roaming) is off by default. When
enabled on a multi-AP network sharing one SSID, the unit moves to a clearly
stronger AP (at least 8 dB better) when signal is weak, at most once every 10
minutes. To switch to a different network, see :doc:`connectWiFi`.

Web interface from the SD card
------------------------------

The web pages are embedded in firmware flash so they stay matched to the
running build. **Use web UI files from SD card** is off by default. Enable it
only to test custom UI files on the card. If an SD UI file breaks the page,
open ``http://<device>/recovery`` and click **Stop using web pages from the SD
card**.

Firmware updates
----------------

Automatic updates from ``iotawatt.com`` are removed, and legacy ``update``
class entries in ``config.txt`` are ignored. Install updates manually under
**Tools -> Firmware update** (see :doc:`firmwareUpdate`) or over USB.

Save
----

Click **Save** to store changes into the preallocated configuration slots
(``/iotawatt/config.a`` and ``/iotawatt/config.b``). If you changed the device
name, the unit restarts and listens at ``http://<newname>.local``.

Next step: :doc:`VTconfig`.
