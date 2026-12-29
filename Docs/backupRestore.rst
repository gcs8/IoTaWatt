==================
Backup and restore
==================

Steadfast stores its active configuration (device settings, inputs, outputs,
integrators, uploaders) in preallocated A/B slot files (``/iotawatt/config.a``
and ``/iotawatt/config.b``, 16 KiB payload limit) with CRC32 verification and a
read-only SPIFFS flash mirror. Legacy ``config.txt`` on the SD card is imported
at boot and is not updated afterward.

Use **Tools -> Backup and restore** (or ``GET /config.txt``) to export the
live configuration.

What is included
----------------

* **Included.** The saved configuration, including uploader keys, tokens
  and passwords. Keep the backup private.
* **Not included.** Login passwords, measurement logs and separate burden
  values in flash. Power off before copying the ``iotawatt/`` folder from
  the card to save the logs. After restoring,
  :ref:`check modified inputs <check-burdens>`.

Saving a backup
---------------

Click **Download the configuration**. The browser saves
``iotawatt-config-<device-name>-<date>.json`` containing the live JSON
configuration.

Restoring a backup
------------------

1. Select the backup file and click **Restore**.
2. The page validates the JSON and displays the device name, counts of inputs,
   outputs, and integrators, and configured uploaders for confirmation.
3. On confirmation, the firmware streams the upload into the inactive config
   slot (uploads over 16 KiB return HTTP 413), validates all JSON sections,
   keeps the previous slot intact until verified, and applies the new settings.

Restoring another unit's backup without passwords renames this device to the
backup's device name. With passwords set, the device name is bound to the
Digest hash, so a backup naming a different device returns HTTP 409 and leaves
settings unchanged. To move a configuration across different device names,
remove passwords first, restore, and set passwords again.

Board has the same under **Tools -> Backup**. It also lists the names and
integrator logs that would go, and copies the old configuration to ``/backup``
on the SD card first.
