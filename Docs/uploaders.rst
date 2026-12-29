====================
Uploading to servers
====================

Steadfast records measurements on its SD card and can send them to
several services at once.

Shared uploader behavior
------------------------

In this fork, all uploaders share these safeguards:

* **Wait for valid time.** Uploaders do not query resume positions or send
  points until the device clock is valid (see :doc:`devConfig`).
* **Backlog recovery.** Only readings still available on the card can be
  sent. If the last known upload predates Current, InfluxDB and Emoncms can
  start with the first complete interval aligned to the posting schedule.
  A future timestamp or a search that finds no point can leave gaps. Check
  dates on the server and read :doc:`messageLog`.
* **Safe mode.** In safe mode tier 1 (Restricted) and tier 2 (Query trial),
  uploads pause while stop and remove configuration commands still complete.
  Uploaders resume automatically in tier 3 (Uploader trial) and tier 0
  (Normal).
* **Log read errors.** If an SD log boundary is unreadable, uploaders retry
  with exponential backoff (1, 2, 4, 8, 16, 32 seconds), flush any complete
  prefix, and skip a bad range only when the log tail is proven healthy.
  Values are never fabricated from stale accumulators.

To add, edit, or delete an uploader in the built-in UI, open **Setup -> Data
uploaders** and choose a service from the dropdown. In the Board theme it is
**Setup -> Uploads**. Both write the same settings. For ``https://``
destinations, configure :doc:`HTTPSproxy`.

.. _upload-offsets:

Adding a fixed load
-------------------

For InfluxDB or Emoncms, send Watts and let the server calculate energy.
In a Wh formula, adding 600 adds 600 Wh every interval, however short.
For PVOutput see :ref:`running-energy`.

What the theme shows
--------------------

* **Sending.** The newest value sent is as recent as the interval allows.
* **Catching up / Behind.** Values are missing on the server. It is catching up
  if the backlog gets shorter between two looks, 30 seconds apart.
* **Retrying / Not sending.** The last attempt failed. The meter's own message
  is shown with it.
* **Never sent.** It has been trying for 15 minutes or longer without any
  success. For PVOutput that is 40 minutes. The browser remembers since when.
* **Starts on.** The start date is still ahead.
* **Refused.** The settings are stored, but the meter does not accept them. The
  message log names the reason.
* **Stopped by the meter.** For example after a refused login. **Start it
  again** loads the same settings once more.
* **Paused.** The meter runs in safe mode.

Before a save the theme says if the meter would skip values, send them again or
start a new series. A stored password, token or key is never shown. Leave it
unchanged, replace it or clear it.

Supported services
------------------

* :doc:`PVoutput`. Uploads solar generation, energy consumption, voltage, and
  optional extended fields to ``pvoutput.org``.
* :doc:`influxDB`. Pushes time-series measurements to self-hosted or cloud
  InfluxDB 1.x and 2.x instances with bounded 768-byte streaming POSTs and
  per-output error isolation.
* :doc:`Emoncms`. Pushes input feeds to ``emoncms.org`` or a self-hosted
  Emoncms server, with optional AES-128-CBC/HMAC encryption.
