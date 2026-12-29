========
InfluxDB
========

The meter keeps logging on the SD card during a network outage. See
:doc:`uploaders` for what it can send when the connection returns.

If uploads stop
---------------

Check :doc:`status` and :doc:`messageLog`. After a power cut, compare the
meter's clock with the latest point on the server. Both 1.x and 2.x can
wait for the clock to catch up. See :ref:`upload-clock`.

If the point is more than ten minutes ahead of a confirmed clock, both
versions search again for the last point up to now. Correct any wrong
timestamp on the server. If the second search finds no usable point,
1.x skips the backlog even if you requested history. A later start date
still applies. Version 2.x follows the empty series rule below.

Limits and retries
------------------

* Use up to 16 tags. For each output, the measurement, field key and tags
  together must fit in 320 bytes after substitution. Count the tag names,
  commas and equals signs. An empty expansion or invalid revision stops
  the uploader. Correct the settings and save again.
* The meter sends up to 768 bytes per POST. It can split one timestamp
  across requests and skips results that are not finite numbers. Retry
  delays for failed requests grow to 300 seconds.
* A general HTTP 400 or 422 keeps the backlog. If the server repeatedly
  rejects specific points, the meter can set aside up to eight outputs
  and keep sending the others. It checks those outputs again after 24 hours.
  HTTP 204 restores the output.

Configure the InfluxDB uploader
-------------------------------

In the built-in pages, open **Setup -> Data uploaders**. Choose
``InfluxDB_v1`` or ``influxDB_v2`` to match your server.

Common settings
^^^^^^^^^^^^^^^

* **Post interval.** Seconds per data point, from 5 to 3600 in 5-second steps.
  Choose a factor or multiple of 60 (5, 10, 15, 20, 30, 60, 120).
* **Bulk send.** Number of intervals combined before sending. Larger values
  reduce HTTP overhead while increasing dashboard lag. Local SD logs are
  unaffected.
* **Server URL.** Enter the host and port. For HTTP the meter defaults
  to 8086 for 1.x and 80 for 2.x. For HTTPS configure :doc:`HTTPSproxy`.
* **upload history from**. Choose the earliest date to send. For an
  existing series, the meter normally resumes after the latest point
  matching the configured outputs and tags, or from your date if later.
  With several outputs it may resend one interval after an interruption.
  The point must be later than both your start date and the start of Current.

  For an empty series, the meter starts from your date. Leave it blank
  to skip the backlog. Then 1.x starts at the end of Current and 2.x
  starts there or at the current time, whichever is later. Version 2.x
  treats a series older than Current or your chosen date as empty. Its
  first search includes future points before Unix second 4294967295 (2106).

* **measurement**. Use a name or a variable. The default is ``$name``.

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

* **tag set**. Optional ``key=value`` pairs indexed by InfluxDB. Include a
  unique device tag if several meters write to the same database or bucket.
* **field-key**. Name of the numeric field. The default is ``value``.
  You can use variables here too.

Measurements
------------

Define output scripts using the calculator editor. Each entry produces line
protocol::

    <measurement>[,tag1=val1[,tag2=val2...]] <field-key>=<value> <unix-time>

Board offers Watts, Volts, Amps, Hz, PF, VA, Wh, kWh, VAR and VARh.
Scripts also accept VAh. Unknown units, including ``kW``, default to Watts.
For formulas with offsets see :ref:`upload-offsets`.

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
