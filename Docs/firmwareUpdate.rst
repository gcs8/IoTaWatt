===============
Firmware update
===============

Tools → Firmware update requires a configured admin password and an admin login.
Back up the card and keep a known-good USB image. Logging pauses during transfer
and verification. Do not disconnect power during installation or restart.

Choose what to trust
--------------------

* **Signed** is the default. The firmware accepts only the built-in release key.
  The repository ships an empty placeholder, so this mode rejects all images until
  the owner installs a public key in a build. To do that, replace the empty string
  in ``Firmware/IotaWatt/release_key_placeholder.h`` with the public PEM as a C++
  raw string, rebuild and provision that build over USB. Keep the private key off
  the device and outside the repository.
* **Pinned** uses the RSA public PEM you select and apply. Compare the displayed
  SHA-256 fingerprint with ``openssl pkey -pubin -in owner.pem -outform DER | openssl dgst -sha256``.
  Only select **Also trust the release key** if both signers should be accepted.
  Changing to a different saved policy replaces this pin. The trust records are
  in ``/iotawatt/trust.a`` and ``trust.b``. Protect the SD card physically. If a
  damaged pair locks updates, restore both records together from trusted media.
* **Unsigned** disables authentication of firmware images. Anyone who can supply
  the image can run code on the device. A temporary window lasts 15 minutes or
  until reboot, then restores the saved policy. To persist this choice, first arm
  the window, then select **Keep unsigned mode after restart** and confirm. To
  re-enable checks, apply Signed or Pinned. Status warns while checks are off.

Build and sign
--------------

Use RSA (2048 to 4096 bits, exponent 65537) and a ``BEGIN PUBLIC KEY`` PEM.
From ``Firmware``, use the Arduino ESP8266 core 3.1.2 tool, not a legacy bundle::

    pio run -e core3
    python3 ~/.platformio/packages/framework-arduinoespressif8266/tools/signing.py \
        --mode sign --privatekey /offline/owner.key \
        --bin .pio/build/core3/firmware.bin --out firmware-signed.bin

Check the output before distributing it. The signature covers the raw image,
including its UTC build timestamp and commit ID. An earlier timestamp requires
**Allow downgrade** for that install. Set ``SOURCE_DATE_EPOCH`` consistently for
reproducible builds. A core image without this fork's stamp requires unsigned mode
and downgrade permission. Its receipt uses a SHA-256 prefix as the build ID.

Install
-------

Choose a browser file, an absolute SD path ending in ``.bin``, or a direct HTTPS
URL on port 443. For HTTPS supply the server's RSA public PEM obtained independently,
not the signing key. Configure the server for TLS records up to 4096 bytes, a fixed
Content-Length and no redirects or chunking. Install and restart, then check the
running build. The message log and planned restart record include source, policy,
signer fingerprint (or unsigned) and build. The original SD image is retained.

For automation, all four endpoints require admin Digest and ``X-IotaWatt-Update: 1``.
Use multipart POST ``/update/upload`` for the binary. Use form-encoded POST
``/update/sd`` (``path``), ``/update/url`` (``url``, ``tls_key``), or ``/update/mode``
(``mode=signed``, ``mode=pinned`` with ``pem`` and optional ``also_release=yes``,
or ``mode=unsigned``). Persistence requires a second unsigned request with
``persistent=yes&confirm=unsigned`` while armed. Use ``?older=yes`` only on an
intentional downgrade. Read ``/status?stats&update`` to confirm the policy.
