====================
Uploading to servers
====================

Steadfast records measurements on its SD card and can send them to
several services at once.

Shared uploader behavior
------------------------

* **Clock.** Uploads wait for a valid clock (see :doc:`devConfig`).
* **After an outage.** Only readings still on the card can be sent. If the
  last upload predates Current, InfluxDB and Emoncms can start at the first
  complete interval on the posting schedule. Check dates on the server and
  read :doc:`messageLog` for gaps.
* **Safe mode.** Uploads pause in Restricted mode and the query trial.
  They resume when the meter reaches the uploader trial.
* **Unreadable records.** Retry delays double from 1 to 32 seconds on the
  first bad reading. The meter can skip the damaged range once it verifies
  the newest record.

To add, edit, or delete an uploader in the built-in UI, open **Setup -> Data
uploaders** and choose a service from the dropdown. In the Board theme it is
**Setup -> Uploads**. Both write the same settings. For ``https://``
destinations, configure :doc:`HTTPSproxy`.

.. _upload-clock:

When an upload date is in the future
------------------------------------

Emoncms and both versions of InfluxDB can pause until the meter's clock
catches up. Check network time. The meter rechecks the upload date on its
own if it is more than ten minutes ahead of a confirmed clock. No restart
is needed.

One accepted network time update is enough if there is no clock conflict
and no log runs ahead of the meter.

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
* :doc:`influxDB`. Sends readings to InfluxDB 1.x or 2.x.
* :doc:`Emoncms`. Sends readings to ``emoncms.org`` or your own server.
