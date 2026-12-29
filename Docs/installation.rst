============
Installation
============

Hardware and firmware
---------------------

Commercial IoTaWatt units use an open ESP8266 hardware design manufactured by
IoTaWatt, Inc. with UL, CE, and FCC compliance. Factory units ship with
official IoTaWatt firmware (``02_08_xx``).

This fork replaces factory or IoTaWatt Reimagined firmware over USB. Official
and Reimagined release bundles are refused by signature in default ``signed``
mode, and automatic updates are removed. New firmware installs only when you
upload a signed image or flash over USB.

First install over USB
----------------------

Your existing SD card configuration and data logs are kept. Before flashing:

1. Power off the IoTaWatt, remove the SD card, and back up all files on it (at
   least ``config.txt`` and ``iotawatt/``).
2. Connect the unit over USB and back up the full 4 MB flash::

       esptool --port /dev/ttyUSB0 read-flash 0 0x400000 iotawatt-backup.bin

3. On every unit, check that bytes 2048 to 4095 of the EEPROM sector (flash
   offset ``0x3fb800``, length ``0x800``) are erased (``0xFF``)::

       esptool --port /dev/ttyUSB0 read-flash 0x3fb000 0x1000 eeprom.bin
       python3 -c 'b=open("eeprom.bin","rb").read()[2048:4096]; print("OK" if set(b)=={0xFF} else "NON-ERASED")'

   Non-erased data in that region reads as "a password was set", so the unit
   boots auth-locked even when the card has a legacy ``/iotawatt/auth.txt``.
   After flashing, send ``auth clear`` on the USB serial console as described
   in :doc:`troubleshooting`. The unit then imports ``/iotawatt/auth.txt`` if
   present, or starts without passwords.
4. Flash the built ``core3`` image at address ``0x0`` without changing flash
   mode (``dio``)::

       esptool --port /dev/ttyUSB0 write-flash --flash-mode dio 0x0 Firmware/.pio/build/core3/firmware.bin

With esptool v4 or earlier, use ``esptool.py read_flash`` and ``write_flash``.
After flashing, :ref:`update any themes you use <update-themes>`.
For later firmware updates see :doc:`firmwareUpdate`.
To revert to earlier firmware, write ``iotawatt-backup.bin`` over USB.

Hardware components
-------------------

IoTaWatt has 15 input channels. Channel 0 is reserved for a voltage reference
transformer, and channels 1 through 14 monitor current or additional voltage
references. Minimum hardware for operation:

* IoTaWatt unit
* 5 V DC USB power supply
* AC voltage reference transformer (9 V AC)
* One or more current transformers (CTs)

Voltage and frequency
---------------------

IoTaWatt supports 50 Hz and 60 Hz line power, including 120/240 V split-phase,
230 V single-phase, and polyphase systems using multiple voltage references.
Match the USB power supply and AC voltage transformer to your local mains.

Physical connections
--------------------

1. Connect the 5 V DC USB power supply to ``5V DC USB``.
2. Connect the AC reference transformer to ``9V AC REF``.
3. Plug both adapters into wall outlets.

Next step: :doc:`connectWiFi`.