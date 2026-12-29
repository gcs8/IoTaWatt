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

After a firmware update
-----------------------

Keep your existing entity names and IDs. Small loads, power factor for
combined outputs and energy for formulas with offsets can change. The meter
can recalculate an earlier period, so a daily or lifetime value can jump.
The update does not change statistics already stored in Home Assistant.

The tested client (``ha-iotawattpy 0.3.0``) polls every 30 seconds. If it
asks for today's energy at exactly midnight, it keeps yesterday's value
until the first nonempty reply. See :doc:`api` for the compatibility checks.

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
