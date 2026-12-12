Device Configuration
====================

Successful startup will be indicated by a dull green glow on the LED.
If the LED is off, or blinking a sequence,
see the `troubleshooting <troubleshooting.html>`_ section.

After successful startup, you can connect to the device with your 
web browser to access the configuration app. 
Use the url: ``http://iotawatt.local`` or, if your device
has been renamed, use ``http://<newname>.local``. The configuration app starts with a row of buttons:

Hover over Setup and click Device in the dropdown menu.

Device name
-----------

You can change the ``Device name`` to another 8 character name if you wish.
If you have more than one IoTaWatt you will need to do this so that they
each have unique names. When you press save, the IoTaWatt will restart using
the new name. From then on, ``http://<newname>.local`` will be the url
that you will use to access the device from your browser, and the new 
``Device name`` will be the password that you must use to 
connect to the AP if configuring for a different WiFi network.

Time zone
---------

Pick your time zone from the list; its daylight saving rules come with it. The list marks the zone
your browser is in ("this browser's"), and the page shows the local time the setting gives,
so you can check it before you save. The default is UTC.

If your zone isn't in the list, choose ``Other: enter the UTC offset``, enter the offset in hours
(-12 to 13, half hours allowed) and check ``Allow Daylight Time`` if your zone uses one of the
daylight saving rules IoTaWatt knows (most of North America, Europe, Australia and New Zealand).

All measurements are stored in UTC. The time zone only changes how times are shown:
`log messages <messageLog.html>`_, Graph+, and queries asking for local time.

Time servers
------------

IoTaWatt sets its clock from time servers (NTP). ``Time server(s)`` takes up to three server names or
IP addresses, separated by commas. Left blank ("automatic"), it uses the time servers your network's
DHCP server announces, or else ``time1.google.com`` to ``time4.google.com``. If a server doesn't
answer, the next one is tried.

``Time sync interval`` is how often the clock is checked, in minutes (5 to 1440; blank: every 60).
Between checks the IoTaWatt keeps time with its own clock chip.

Wi-Fi access points
-------------------

``Move to the strongest Wi-Fi access point`` (off by default): where your network has several access
points with the same name, the IoTaWatt moves to one that is clearly stronger when its signal is weak.
It checks every few minutes and moves at most once every 10 minutes. To change networks, see
`Connecting to WiFi <connectWiFi.html>`_.

Web interface from the SD card
------------------------------

The web pages are built into the firmware, so they always match it. ``Use web UI files from SD card``
(off by default) serves the pages from the SD card instead, for custom or test versions. If a page
from the SD card doesn't work, open ``http://iotawatt.local/?ui=embedded`` (or the device's address)
to get the built-in pages back and turn the setting off.

Firmware updates
----------------

IoTaWatt Reimagined never installs official IoTaWatt releases by itself: automatic updates are off,
and the ``update`` setting of older configurations is ignored. Install a new version from Tools →
Firmware update (see `Firmware update <firmwareUpdate.html>`_), or over USB as described in the
README.

Save
~~~~

Click Save. Your changes will be saved. 
If you changed the name of your device,
it will restart when you press save and you will need to 
restart the configuration application from ``http://<newname>.local``.

The next step is `VT Configuration <VTconfig.html>`__
