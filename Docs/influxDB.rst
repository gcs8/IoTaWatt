========
InfluxDB
========

Steadfast uploads measurements natively to InfluxDB 1.x and InfluxDB 2.x using
the InfluxDB HTTP line protocol at intervals from 5 seconds to 1 hour. Local SD
logging continues regardless of network or server outages, and the uploader
catches up from the local log once the server returns.

InfluxDB 1.x and 2.x differences
--------------------------------

* **Authentication.** InfluxDB 1.x uses optional HTTP Basic username and
  password. InfluxDB 2.x uses an API token.
* **Storage target.** InfluxDB 1.x writes to a ``database`` (and optional
  retention policy). InfluxDB 2.x writes to a ``bucket`` under an
  ``organization ID``.
* **Resume query.** InfluxDB 1.x queries last posted time with InfluxQL.
  InfluxDB 2.x uses Flux.

Fork reliability and memory behavior
------------------------------------

This fork adds several protections to both InfluxDB v1 and v2 uploaders:

* **Valid-time gate.** Uploaders wait until device time is valid before
  querying resume positions or posting points.
* **Bounded streaming backlogs.** Backlogs stream as independently acknowledged
  HTTP POSTs of at most 768 bytes (not HTTP chunked transfer encoding). Wide
  timestamps split across field boundaries; InfluxDB merges fields sharing the
  same series and timestamp.
* **Bounded substitution and filters.** Expanded measurement, tag, and field
  strings are capped at 320 bytes with up to 16 tags. Long Flux filters are
  split. Empty expansions fail configuration validation with a diagnostic, and
  rejected config revisions stop the service rather than running partially
  applied settings.
* **Failure backoff and HTTP 400/422 isolation.** Exponential failure delays
  cap at 300 seconds. Generic HTTP 400 or 422 errors retain the backlog.
  Point-specific errors shed optional heap telemetry first, isolate failing
  outputs after repeated mixed rejects, remember up to 8 bad output keys by
  stable config index, and re-probe each isolated output every 24 hours. A 204
  response restores the output immediately.
* **Log read errors and non-finite values.** Unreadable SD log boundaries are
  retried with 1 to 32 second backoff and skipped only when the log tail is
  proven healthy. Non-finite script results are omitted instead of sending
  invalid line protocol.
* **Multi-output restart replay.** Multi-output configurations replay the
  newest discovered timestamp on startup so sibling fields are not dropped
  after an interrupted split POST or isolated probe.

Configure the InfluxDB uploader
-------------------------------

Open **Setup -> Data uploaders** and choose **InfluxDB** (v1) or
**InfluxDB2** (v2).

Common settings
^^^^^^^^^^^^^^^

* **Post interval.** Seconds per data point, from 5 to 3600 in 5-second steps.
  Choose a factor or multiple of 60 (5, 10, 15, 20, 30, 60, 120).
* **Bulk send.** Number of intervals combined before sending. Larger values
  reduce HTTP overhead while increasing dashboard lag. Local SD logs are
  unaffected.
* **Server URL.** Hostname or IP with optional port (defaults to 8086 for v1).
  ``https://`` URLs require configuring :doc:`HTTPSproxy`.
* **Upload history from.** Starting date for a new measurement set. On startup,
  Steadfast queries the server for the last timestamp matching the first
  tag-set:

  .. list-table:: Resume behavior
     :header-rows: 1

     * - Condition
       - Begin date specified
       - Begin date not specified
     * - New measurement set
       - Begin date 00:00
       - Current date/time
     * - Existing measurement set
       - Greater of last entry or begin date
       - Last entry date/time

  Both versions can start on a valid hardware clock. If NTP confirms the
  clock later, Steadfast rechecks a future resume time without a restart.
  One accepted NTP source is enough if there is no time conflict and the
  log is not ahead of the clock. Without confirmation, a bad future point
  can delay uploads until the clock catches up.

  If the last point is more than ten minutes ahead of a confirmed clock,
  Steadfast asks again for the latest point up to now.
  If no earlier point is found, InfluxDB 2.x uses the same start date
  as for an empty search, preserving any requested history. For InfluxDB
  1.x, if none is found or the server ignores the limit, Steadfast warns
  and resumes at the log tail or a later configured date. This can leave
  gaps. Correct the future point on the server.

  InfluxDB 2.x includes newer points in its first search, up to but
  excluding Unix second 4294967295 (in 2106). This takes no extra request
  on a normal start. If the meter is slow after a power cut, it waits for
  the server timestamp instead of overwriting data. Older searches still
  stop at the start of the local log or the configured date, whichever
  is later. With no point and no begin date, Steadfast skips the backlog
  and starts from the later of the current time and the last log record.
  A series older than the log looks the same as a new one.

* **Measurement.** Static string or variable expression (defaults to
  ``$name``).

InfluxDB 1.x settings
^^^^^^^^^^^^^^^^^^^^^

* **Database.** Target database name (must exist in InfluxDB).
* **Retention policy.** Optional retention policy name (must exist in
  InfluxDB).
* **Username / password.** Optional Basic auth credentials.

InfluxDB 2.x settings
^^^^^^^^^^^^^^^^^^^^^

* **Bucket.** Target bucket name.
* **Organization ID.** 16-hex-digit organization identifier from the InfluxDB
  UI (**About**).
* **Authorization token.** Read/write API token for the target bucket.

Tag-set and field-key
---------------------

* **Tag-set.** Optional ``key=value`` pairs indexed by InfluxDB. The first tag
  identifies this device's series during resume queries; include a unique
  device tag if multiple IoTaWatt units write to the same database or bucket.
* **Field-key.** Name of the numeric field in each line (defaults to
  ``value``). Supports static text and variables.

Measurements
------------

Define output scripts using the calculator editor. Each entry produces line
protocol::

    <measurement>[,tag1=val1[,tag2=val2...]] <field-key>=<value> <unix-time>

Supported units: ``watts`` (default), ``volts``, ``VA``, ``pf``, ``Hz``,
``kW``, ``Wh``, ``kWh``.

Variables
---------

Three variables expand left to right in measurement, tag-value, and field-key
strings:

* ``$device``. Device name from :doc:`devConfig`.
* ``$name``. Name of the current measurement entry.
* ``$units``. Configured unit of the current measurement entry.

Each entry needs its own combination of measurement, tags and field-key.
InfluxDB keeps one value per combination and time, so two entries with the same
one overwrite each other without a message. For example, ``Main`` in Watts and
``Main`` in Volts need ``$units`` in one of the three.

Examples for device ``IotaHome`` and input ``solar`` at ``2944.6``:

.. list-table:: Variable expansion examples
   :header-rows: 1

   * - Measurement
     - Tag-value
     - Field-key
     - Line sent to InfluxDB
   * - ``$name``
     -
     - ``value``
     - ``solar value=2944.6 1767901185``
   * - ``$units``
     - ``$device``
     - ``$name``
     - ``kWh,tag1=IotaHome solar=2944.6 1767901185``
   * - ``$device``
     - ``$name``
     - ``$units``
     - ``IotaHome,tag1=solar kWh=2944.6 1767901185``
   * - ``$name.$units``
     -
     - ``value``
     - ``solar.kWh value=2944.6 1767901185``
   * - ``power``
     - ``$device.01``
     - ``$name``
     - ``power,tag1=IotaHome.01 solar=2944.6 1767901185``

Monitor state and start/stop uploaders in :doc:`status`.
