==================
Connecting to WiFi
==================

Startup behavior
----------------

Steadfast starts sampling power immediately at boot without waiting for Wi-Fi.
When saved Wi-Fi credentials exist, the firmware reconnects in the background
with staged backoff from 5 seconds to 290 seconds. A missing router or DHCP
outage cycles only the radio, not the device. If the radio cannot enter station
mode for one hour, the unit performs a planned Wi-Fi restart; consecutive radio
restarts double that wait up to 24 hours.

Once connected, the firmware checks the gateway ARP entry every 30 seconds and
reassociates at most once per hour after three unanswered probes. It refreshes
mDNS and LLMNR when reconnecting, when the IP or hostname changes, or when the
SD card mounts late.

When Wi-Fi is connected and the real-time clock is running, the LED glows dull
green. Proceed to :doc:`devConfig`.

Setup hotspot
-------------

With no saved network credentials, the setup hotspot stays open until you save
a working network.

With saved credentials, the setup hotspot opens automatically only in two
cases:

* One minute after a power-on boot if the unit has not connected. Software
  restarts do not open this window. To change routers on a unit without an
  admin password, power-cycle the unit.
* After 30 minutes offline when an admin password is set.

While the setup hotspot is open, the red LED pulses over green and the device
continues sampling. On a configured unit, an idle setup window lasts 2 minutes.
An active setup client or network trial extends it up to a 15-minute hard cap.
Using the setup page pauses automatic station retries for 1 minute; a phone
that merely rejoins the hotspot does not delay reconnection. When the saved
network returns, the hotspot closes unless setup is actively in use. Normal LAN
polling continues during AP+STA overlap.

Connecting to the hotspot:

1. Join the Wi-Fi network named ``iota`` followed by a number. The WPA password
   is the device name (case sensitive), or ``IotaWatt`` on a new unit or when
   the device name is outside 8 to 63 bytes.
2. If the setup page does not open automatically, browse over HTTP to the
   hotspot gateway address. The firmware chooses a ``/24`` subnet that does not
   overlap the current or last known LAN subnet (default ``192.168.4.1``,
   fallback ``192.168.244.1`` or ``172.31.244.1``). **Tools -> Wi-Fi** shows
   ``setupIP`` before you disconnect.
3. Log in with the admin password if one is set. The SD card must be mounted to
   verify credentials. Set an admin password in normal use because the hotspot
   WPA password is not secret.
4. Enter the SSID and password for a 2.4 GHz network (leave the password blank
   only for an open network) and submit.

The unit tests the new credentials in RAM for up to one minute and saves them
to flash only after receiving an IP address. If the trial fails, it restores
the previous network settings.

Changing to another network
---------------------------

On a connected unit, open **Tools -> Wi-Fi** and select **Change network**.
Click **Scan** to list networks in range (or enter the SSID manually), enter
the password, and click **Connect**.

The firmware replies with HTTP 202 before disconnecting, tests the new network
for about one minute, and rolls back to the previous network if the trial
fails. After a successful move, reach the device at
``http://<device-name>.local`` or its new DHCP address.

Board has the same under **Tools -> Wi-Fi**. It watches the change and says
whether the meter connected, went back or has to be looked for at a new address.

Multi-AP roaming is off by default; enable it in :doc:`devConfig` if needed.

Forgetting the network
----------------------

To clear saved Wi-Fi credentials before moving the unit to another network,
open **Tools -> Wi-Fi**, select **Forget Wi-Fi (setup mode)**, and confirm
**Disconnect**. The unit erases the stored credentials, keeps measuring, and
opens the setup hotspot without requiring a power cycle.
