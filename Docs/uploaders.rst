====================
Uploading to servers
====================

Steadfast logs all measurements locally on its SD card and can also push data to
one or more external services at the same time. Multiple uploaders can run
concurrently without affecting local logging or :doc:`api` clients such as
:doc:`homeAssistant`.

Shared uploader behavior
------------------------

In this fork, all uploaders share these safeguards:

* **Wait for valid time.** Uploaders do not query resume positions or send
  points until the device clock is valid (see :doc:`devConfig`).
* **Backlog recovery.** When the network or destination server is unavailable,
  each uploader remembers its last acknowledged timestamp and catches up from
  the SD log when service returns.
* **Safe mode.** In safe mode tier 1 (Restricted) and tier 2 (Query trial),
  uploads pause while stop and remove configuration commands still complete.
  Uploaders resume automatically in tier 3 (Uploader trial) and tier 0
  (Normal).
* **Log read errors.** If an SD log boundary is unreadable, uploaders retry
  with exponential backoff (1, 2, 4, 8, 16, 32 seconds), flush any complete
  prefix, and skip a bad range only when the log tail is proven healthy.
  Values are never fabricated from stale accumulators.

To add, edit, or delete an uploader, open **Setup -> Data uploaders** and
choose a service from the dropdown. For ``https://`` destinations, configure
:doc:`HTTPSproxy`.

Supported services
------------------

* :doc:`PVoutput`. Uploads solar generation, energy consumption, voltage, and
  optional extended fields to ``pvoutput.org``.
* :doc:`influxDB`. Pushes time-series measurements to self-hosted or cloud
  InfluxDB 1.x and 2.x instances with bounded 768-byte streaming POSTs and
  per-output error isolation.
* :doc:`Emoncms`. Pushes input feeds to ``emoncms.org`` or a self-hosted
  Emoncms server, with optional AES-128-CBC/HMAC encryption.
