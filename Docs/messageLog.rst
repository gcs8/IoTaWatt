===========
Message log
===========

The message log records startup details, Wi-Fi and NTP state changes,
uploader status, fault summaries, update receipts, and recovery events.

In the built-in pages, **Tools -> Message log** shows the last 10,000 bytes.
To read the full file, download ``/iotawatt/iotamsgs.txt`` through
:doc:`fileManager`.

In Board, **Tools -> Messages** shows the newest messages first, loads older ones
on request, searches what is loaded and downloads the file.

**Flash files unavailable** means the meter could not use the settings in
flash. The rest of the message says whether the configuration supplies the
burden values or readings may be wrong. See :ref:`check-burdens`.

Log rotation and fallback
-------------------------

The firmware rotates ``/iotawatt/iotamsgs.txt`` automatically at 256 KiB,
keeping one previous generation. Nested log calls generated while flushing go
only to Serial to prevent re-entrant corruption. If a power cut during rotation
leaves both names sharing a FAT chain, the firmware leaves both untouched and
continues logging to a bounded alternate file (``/iotawatt/iotamsgs.alt``). The
tail viewer prefers the live file and falls back to ``iotamsgs.alt`` if the
live file is missing or fails the chain check.

Example startup log
-------------------

Messages after time is valid include a timestamp (``z`` marks UTC before the
local time zone loads). Service messages start with the service name::

    ** Restart **

    SD initialized.
    1/08/26 19:39:43z Real Time Clock is running. Unix time 1767901183
    1/08/26 19:39:43z Reset reason: External System
    1/08/26 19:39:43z ESP8266 ChipID: 427289
    1/08/26 19:39:43z IoTaWatt 5.0, Steadfast firmware version 26_12_00, build 1234abcd, CPU 80 MHz
    1/08/26 19:39:43z SPIFFS mounted.
    1/08/26 14:39:44 Local time zone: -5:00
    1/08/26 14:39:44 device name: IotaWatt
    1/08/26 14:39:53 MDNS responder started for hostname IotaWatt
    1/08/26 14:39:53 LLMNR responder started for hostname IotaWatt
    1/08/26 14:39:53 HTTP server started
    1/08/26 14:39:53 WiFi connected. SSID=example-lan, IP=192.0.2.10, channel=1, RSSI -62db
    1/08/26 14:39:53 timeSync: service started.
    1/08/26 14:39:56 statService: started.
    1/08/26 14:39:57 dataLog: service started.
    1/08/26 14:39:57 dataLog: Last log entry 01/08/26 14:39:35
    1/08/26 14:39:57 historyLog: service started.
    1/08/26 14:39:57 historyLog: Last log entry 01/08/26 14:39:00
    1/08/26 14:39:58 influxDB: started, url=192.0.2.20:8086, db=iotawatt, interval=10
    1/08/26 14:39:58 influxDB: Start posting at 01/08/26 14:39:40

What to check
-------------

* **Real Time Clock.** Except on initial setup, the RTC should be running at
  boot. If it is stopped or ``rtc_lowbat`` is set in ``/status?stats``, replace
  the CR1220 battery.
* **Reset reason and previous boot.** ``External System`` or ``PowerOn`` is
  normal. Watchdog (``HardwareWDT``, ``SoftWDT``), ``Exception``, or software
  fault tags (``DataStall``, ``Heap``, ``Supervisor``) indicate faults. After a
  warm restart, startup also logs the prior boot's reset reason, consumed
  restart tag, crash streak, safe-mode tier, and heap/block minima even if the
  SD card mounts late.
* **Firmware version and build.** Shows the hardware revision, ``version``, and
  8-character git commit ``build`` (a trailing ``+`` indicates uncommitted
  changes; ``unknown`` means built without git metadata). Include this line
  when filing an issue in this repository.
* **Time steps and log-ahead warnings.** Any clock step over 15 minutes logs a
  ``time_step`` entry. Logs more than 60 seconds ahead of device time log a
  ``log_ahead`` warning.
* **Sampling faults.** Confirmed ADC or SPI faults log a coalesced hexadecimal
  input bitmask (bit 0 = input 0), at most once per hour when idle.
* **Firmware updates.** Every verified install logs source, trust mode, signer
  fingerprint (or ``unsigned``), and build ID.
