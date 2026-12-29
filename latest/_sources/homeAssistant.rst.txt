==============
Home Assistant
==============

Use the built-in **IoTaWatt** integration in Home Assistant. It reads the
meter over your local network. There is nothing to install on the meter.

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

After a firmware update
-----------------------

Keep your existing entity names and IDs. Small loads, power factor for
combined outputs and energy for formulas with offsets can change. The meter
can recalculate an earlier period, so a daily or lifetime value can jump.
The update does not change statistics already stored in Home Assistant.

At midnight you may see yesterday's energy until the first reading of the
new day. Allow another 30 seconds for the next check.

If sensors become unavailable
-----------------------------

* **401 Unauthorized.** Credentials do not match or passwords changed on the
  IoTaWatt. Reconfigure the integration with the ``user`` login.
* **503 Busy or unavailable.** The meter may be busy, in safe mode or
  unable to read the log. Home Assistant tries again on subsequent polls.
* **Only import or export is missing.** A successful reply can still lack
  a value. Compare the log dates as described in :doc:`integrators`.
* **No response.** A large download can delay polls. If the problem persists,
  check :doc:`dotlocal`, :doc:`messageLog` and :doc:`status`.
