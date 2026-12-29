===============
Firmware update
===============

**Tools -> Firmware update** in the built-in UI and **Tools -> Firmware** in the
Board theme require a configured admin password and an admin login. Back up the SD card and keep a known-good USB flash backup before
updating. Sampling and logging pause during transfer and verification. Do not
disconnect power during installation or restart.

Official IoTaWatt (``02_08_xx``) and IoTaWatt Reimagined release files are
refused by signature in default ``signed`` mode. Automatic updates from
``iotawatt.com`` and legacy HMAC ``localupdates`` are removed. HTTPS URL pull
is deferred because it would add about 71 KB of flash, block the loop, and hit
4 KiB TLS buffer limits. Supported update sources are browser upload and an
image stored on the SD card. Both paths verify staged inactive flash before
eboot is told to copy anything; a failed check leaves the running image
untouched.

Trust modes
-----------

* **Signed (default).** Accepts only images signed by the built-in release key.
  Default builds embed the project's RSA-3072 public key at
  ``Firmware/keys/release-public.pem``. Verify its SHA-256 (DER) fingerprint
  against ``a17e1ea34e1bb203986a69989d5e65e17b4de65ea18c2cdd54aac49b90cfff1e``::

      openssl pkey -pubin -in Firmware/keys/release-public.pem -outform DER | openssl dgst -sha256

  Downstream forks can set ``IOTA_RELEASE_KEY_FILE`` at build time to their own
  public PEM path, or to ``none`` to reject all images in signed mode.
* **Pinned.** Uses an owner-supplied RSA public PEM uploaded in the UI and
  stored in ``/iotawatt/trust.a`` and ``/iotawatt/trust.b``. Compare the
  displayed SHA-256 fingerprint with::

      openssl pkey -pubin -in owner.pem -outform DER | openssl dgst -sha256

  Enable **Also trust the release key** only if both signers should be
  accepted. Saving another policy replaces the pin.
* **Unsigned.** Disables signature checks so any valid image can install. A
  temporary window lasts 15 minutes or until restart, then reverts to the saved
  policy. To persist unsigned mode across restarts, arm the window first, then
  select **Keep unsigned mode after restart** and confirm. Status and
  ``/status`` warn whenever checks are disabled. Apply **Signed** or **Pinned**
  to re-enable verification.

Security boundaries
-------------------

* **Plain HTTP admin channel.** The device serves plain HTTP. HTTP Digest
  ``qop=auth`` does not authenticate request bodies, so an on-path LAN attacker
  who can tamper with an admin session could change the trust mode or replace a
  pinned key. Firmware signatures verify image origin, not the admin channel.
  Protect the LAN and admin path.
* **Physical SD card access.** ``/iotawatt/trust.a`` and ``/iotawatt/trust.b``
  have CRC32 checksums, not physical tamper protection.
* **Power loss during eboot copy.** After verification passes and the unit
  restarts, eboot copies the staged image to address ``0x0`` in place over a
  few seconds. Power loss during that copy can require USB recovery.

Build and sign
--------------

Use a ``BEGIN PUBLIC KEY`` PEM with the ``rsaEncryption`` algorithm (not
RSA-PSS), exponent 65537, and a byte-aligned 2048 to 4096 bit modulus. Build
for ``esp12e`` in ``dio`` flash mode. The device refuses non-``dio`` images
before writing flash because the core would otherwise rewrite a signed header
byte.

From ``Firmware`` with the locked toolchain installed and the private key
available on an offline signing machine::

    export SOURCE_DATE_EPOCH=$(git log -1 --format=%ct)
    IOTA_RELEASE_KEY_FILE=/offline/release.pem pio run -e core3
    python3 scripts/sign_release.py --key /offline/release.key

The script runs the core 3.1.2 signer, verifies the signature before writing,
prints the SHA-256 fingerprint, and outputs
``.pio/build/core3/firmware.signed.bin``. It refuses to overwrite an existing
signed output file.

The signature covers the raw image, including its UTC build timestamp and
commit ID. Installing an image with an earlier build timestamp requires
checking **Allow downgrade**. Set ``SOURCE_DATE_EPOCH`` consistently for
reproducible builds. An unstamped core image requires unsigned mode and
downgrade permission, and records a SHA-256 prefix as its build ID.

Install
-------

Choose a ``.bin`` file in the browser or enter its absolute SD path (ending in
``.bin``, case-insensitive). Install and restart, then check the running build
on :doc:`status` or in :doc:`messageLog`. The message log and RTC planned
restart receipt record source, policy, signer fingerprint (or ``unsigned``),
and build ID. An SD image file is kept after installation.

The Board theme checks a chosen file before it sends anything: whether it is a
complete image for this meter, its checksum, its build and whether it has a
signature. It can't check who signed it. Only the meter does that. A file that
looks like a private key is never sent.

After an install Board waits for the meter and compares the build that runs with
the one that was sent:

* **Installed.** The meter restarted and runs that build.
* **Not installed.** The meter said no, or it answers without a restart, or it
  restarted with its old build.
* **Not known.** The connection broke and the meter doesn't answer. **Look again**
  asks once more and sends nothing. Or the meter is back, but its build doesn't
  tell: it is one that nobody expected, or a file on the card may hold the build
  that ran before. Then read the message log.

Setup and the other pages of Tools wait while an install runs, also in other
tabs of the same browser. While the outcome is not known, only the messages
open. The browser remembers that across a reload. What was typed in Setup and
not saved stays in the tab where it was typed.

Some firmware doesn't report its build. Board then says that the meter restarted
and that it can't tell more. If the meter works again but Board still doesn't
know the outcome, for example after a repair with a USB cable, use **The meter
runs again, end this** under Tools -> Firmware. It asks first, sends nothing and
opens the other pages again.

.. _update-themes:

Update Board and Instrument
---------------------------

Firmware and themes are separate downloads. After the restart, open
``/recovery`` on the meter. Under **Themes**, install the matching ``.zip``
from the same release for each theme you use. Leave it zipped. Reload open
pages. An older Board can show an empty graph for a short period in History
while the readings are still on the card. Widen the period until you update.

Scripted updates
----------------

For scripted automation, all three endpoints require admin Digest
authentication and the header ``X-IotaWatt-Update: 1``:

* Multipart ``POST /update/upload`` for browser-style binary upload.
* Form-encoded ``POST /update/sd`` with ``path=<absolute .bin path>``.
* Form-encoded ``POST /update/mode`` with ``mode=signed``, ``mode=pinned``
  (with ``pem`` and optional ``also_release=yes``), or ``mode=unsigned``.
  Persistence requires a second request with
  ``mode=unsigned&persistent=yes&confirm=unsigned`` while armed.

Append ``?older=yes`` only for an intentional downgrade. Query
``/status?stats&update`` to confirm the active policy.

Recovering from locked trust state
----------------------------------

If ``/status`` reports ``update_mode: locked``, the trust slot files on the SD
card are damaged or unreadable:

1. Power off the unit and back up the SD card on a computer.
2. Restore ``/iotawatt/trust.a`` and ``/iotawatt/trust.b`` together from a
   trusted backup, or delete both files to reset to ``signed`` mode (not the
   previous pin). Leave auth and config slots untouched.
3. Reinsert the card, power up, verify ``/status?update``, and reapply any
   intended pin.
