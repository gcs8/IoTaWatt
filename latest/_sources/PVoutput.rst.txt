========
PVOutput
========

`PVOutput <https://pvoutput.org/about.html>`__ can record solar generation,
consumption and voltage. You can use it without solar panels. Set the
meter's local time and daylight saving rules in :doc:`devConfig` first.

Set up PVOutput
----------------

1. `Register <https://pvoutput.org/register.jsp>`__ or sign in. Set your
   account time zone to match the meter. Copy the API key from settings.
2. Add a system. If the site is public, choose a name that keeps your
   identity private. For a site without solar, choose consumption only.
3. Set the interval to 5, 10 or 15 minutes. Save and copy the system ID.
4. In the built-in pages, open **Setup -> Data uploaders** and choose
   **PVoutput**. Enter the **API Key** and **System ID**. Choose a recent
   start date and leave **Reload History** clear.

Under **Status Outputs**, add generation, consumption or both:

* **generation**. Select the input that measures the inverter output.
* **consumption**. If the mains CTs measure all house loads, add the mains.
  If they measure net grid power, add solar production as well. For example,
  ``(main_1 + main_2 + solar) max 0`` keeps the result nonnegative.
* **voltage** is optional. Select the voltage input, usually channel 0.

Donator mode adds ``extended_1`` through ``extended_6``. PVOutput calls
these v7 through v12.

For daily generation and consumption see :ref:`running-energy`. The meter
can send power alone if energy is missing, negative or refused. After a
restart it may resend the last interval.

Check uploads
-------------

Save and check PVOutput in :doc:`status`. **Upload unconfirmed, retrying**
means the reply did not confirm every interval. Leave the uploader running.
It retries from the first unconfirmed interval. If that interval still lacks
confirmation, the meter waits 30 minutes before checking with PVOutput again.

If the message persists, find the time in :doc:`messageLog`. Compare it
with the readings on PVOutput. Check the system ID, time zone and interval
on PVOutput. When the log says **upload resumed**, check for gaps before
reloading any readings.

Reload History
--------------

To fill a gap, choose the start date, select **Reload History** and save.
The meter can send only readings still in its log, up to 14 days in free
mode or 90 days in donator mode. Check :doc:`messageLog` for pauses due
to hourly limits.

**Clear Reload History and save when the reload finishes.** Otherwise the
meter repeats it after every restart.
