==================
Connecting to WiFi
==================

Purpose
-------

When IoTaWatt powers up, it attempts to connect to the 
last WiFi network used.
A connection must be established to an internet connected network if the real
time clock is not set, or to run the configuration utility,
or if logging to an external server like Emoncms is desired.
*It is strongly recommended to connect the IoTaWatt to a WiFi network
with a reliable internet connection*.

If the power-up connection is successful, 
the LED will begin to glow dull green.
This indicates that the IoTaWatt has connected 
and is in normal operating mode.
At this point you can skip ahead to the next 
section `Device Configuration <devConfig.html>`__

New connection
--------------

The IoTaWatt starts measuring without waiting for Wi-Fi. With no saved network, the
setup hotspot stays open until you save a working network. With a saved network,
it opens only in these cases:

* One minute after power-on if the monitor has not connected. To change routers on
  a unit without an administrator password, cycle the power. A software restart does
  not open this window.
* After 30 minutes offline if an administrator password is set.

The red LED pulses while setup is available. On a configured unit an idle window lasts
two minutes. A connected setup client or a network trial can extend it to 15 minutes.
Using the setup page pauses automatic retries for one minute. A phone that simply
rejoins the hotspot does not delay reconnection. When the saved network returns,
the hotspot closes unless setup is still in use. LAN requests keep working during
that overlap. A successful trial closes the hotspot.

A missing router does not reboot the monitor. If the radio cannot enter station
mode for an hour, the monitor restarts. Consecutive radio restarts double that
wait up to 24 hours.

Connect to ``iota`` followed by a number. The password is the device name (case sensitive),
or ``IotaWatt`` for a new unit or a name outside the 8 to 63 byte password range.
If setup does not appear, open the hotspot's gateway address in a browser using HTTP.
``Tools → Wi-Fi`` shows the address before you forget the network. The monitor picks
an address outside the current or last known LAN subnet. Use the administrator
login if one is set. The SD card must be available to check the login. Set an administrator
password in normal use: the hotspot password alone is not private.

Enter the name and password for a 2.4 GHz network. Leave the password empty only for an
open network. The IoTaWatt tries for a minute and saves the new credentials only after it
gets an IP address. Otherwise it returns to the saved settings.

When the LED glows dull green, proceed to the next step
`Device Configuration  <devConfig.html>`__

Changing to another network
---------------------------

A working IoTaWatt can move to another network without going back to setup mode. Go to
``Tools → Wi-Fi`` and click ``Change network…``. ``Scan`` lists the networks in range (or type the
name), enter the password and click ``Connect``.

If the IoTaWatt can't connect to the new network within about a minute (a wrong password, out of
range), it goes back to the network it was on, so a mistake doesn't leave it unreachable. Once it
connects, find it on the new network by its name (``http://<device name>.local``) or the address your
router gives it.

Where one network has several access points, you can enable moves to a clearly stronger one; see the roaming setting in `Device Configuration <devConfig.html>`_.

Forgetting the network (setup mode)
-----------------------------------

To set the IoTaWatt up from scratch on a network you can't reach from here (for example before moving
it to another building), use ``Tools → Wi-Fi``, ``Forget Wi-Fi (setup mode)``, ``Disconnect``. The
IoTaWatt disconnects and keeps measuring. It offers the setup hotspot described in
`New connection`_ above without a power cycle.
