========
InfluxDB
========

The meter keeps logging on the SD card during a network outage. See
:doc:`uploaders` for what it can send when the connection returns.

If uploads stop
---------------

Check :doc:`status` and :doc:`messageLog`. After a power cut, compare the
meter's clock with the newest timestamp in InfluxDB. If that point is in
the future, InfluxDB 2.x uploads wait for the clock to catch up or for
network time to confirm that the point is too far ahead. Check the network
connection. You do not need to restart the meter.

Both versions search again up to the present if the point is more than ten
minutes ahead of a confirmed clock. This needs a network time update, no
clock conflict and no log ahead of the meter. Correct any wrong timestamp
on the server.
If the search finds no usable point:

* **1.x** skips to the end of the log or a later configured date. This can
  leave gaps.
* **2.x** uses the start date you chose. Without one it skips the backlog
  and starts from the later of the current time and the last log entry.

If the server repeatedly rejects one output, the meter can keep sending
the others. It tries the rejected output again after 24 hours.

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
* **Server URL.** Hostname or IP with optional port (defaults to 8086 for v1).
  ``https://`` URLs require configuring :doc:`HTTPSproxy`.
* **upload history from**. Choose the earliest date to send. At startup
  the meter checks the configured outputs and their tags for the latest
  point. It normally resumes at the next posting interval in Current.
  InfluxDB 2.x searches back to the first record in Current or your chosen
  date, whichever is later. An older series looks like an empty one.

  With several outputs the meter can resend one interval after an
  interrupted upload. The last point must be later than both the start
  of Current and your chosen date.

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
Scripts also accept VAh. Unknown units, including kW, default to Watts.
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
