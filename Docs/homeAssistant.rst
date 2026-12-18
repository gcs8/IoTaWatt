==============
Home Assistant
==============

Home Assistant reads IoTaWatt using its built-in **IoTaWatt** integration
(``ha-iotawattpy``). Nothing needs to be installed on the IoTaWatt. Home
Assistant polls the device over the local network through its HTTP data plane.

Setting it up
-------------

1. On the IoTaWatt, set an **admin** password and a separate read-only **user**
   password under **Setup -> Passwords** (see :doc:`passConfig`).
2. In Home Assistant, add the **IoTaWatt** integration and enter the unit's
   IP address or hostname (``iotawatt.local`` or your device name).
3. When prompted for credentials, use username ``user`` and the user password
   so Home Assistant never holds the admin password.

Both input channels and configured :doc:`outputs` appear as sensors in Home
Assistant.

Verified compatibility
----------------------

Home Assistant's built-in integration (``ha-iotawattpy 0.3.0``) reads
``/status?wifi=yes`` when it connects. Every 30 seconds it polls
``/status?inputs=yes&outputs=yes``, ``/query?show=series`` and
``/query?select=...`` (including daily ``begin=d`` Wh totals).

In this fork:

* Host replays of the integration's ``/status`` and ``/query`` requests match
  earlier firmware byte for byte (PRs #10, #20, #23, #25). The integration
  uses the configured host, not the device name. It reads ``wifi.mac``,
  ``inputs[].channel``, ``outputs[].name`` and ``outputs[].units``. Input names
  and units come from ``series`` in input order. It does not request ``stats``
  or parse ``stats.product`` or ``stats.version``.
* Positional input order, MAC/channel/unit IDs, output names and units, daily
  local resets, and cumulative Wh totals are preserved.
* ``inputs[].sample_fault`` is omitted on healthy channels.
* Streamed ``/status`` (without ``stats``) and ``/query`` run under the lighter
  2,048 B largest-block admission tier, reducing host replay peak requested
  heap under overlapping polling and InfluxDB backfill from 15,749 B to
  4,839 B (and ``/status?inputs=yes&outputs=yes`` from 4,510 B to 65 B).

Note that compatibility has been verified on host replays and CI; hardware
bench and canary runs are pending (see :doc:`forkChanges`).

If sensors become unavailable
-----------------------------

* **401 Unauthorized.** Credentials do not match or passwords changed on the
  IoTaWatt. Reconfigure the integration with the ``user`` login.
* **503 Busy or unavailable.** Returned with ``Retry-After`` when free heap or
  largest free block is below the admission floor, when a caller exceeds the
  per-IP rate limit (10 back-to-back requests, then 1 per 400 ms), when the
  device is in safe mode tier 1, or when a requested log boundary is unreadable
  (preventing bogus energy totals). Home Assistant retries automatically on
  subsequent polls.
* **No response.** Check network reachability (:doc:`dotlocal`) and inspect
  :doc:`messageLog` and ``/status?stats``.
