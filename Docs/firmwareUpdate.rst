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
  the owner builds with ``IOTA_RELEASE_KEY_FILE`` set to the public PEM path and
  provisions that build over USB. Keep the private key in the owner's secret
  store, never in the repository or on the device.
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

Use a ``BEGIN PUBLIC KEY`` PEM with the ``rsaEncryption`` algorithm (not RSA-PSS),
exponent 65537 and a 2048 to 4096 bit modulus whose length is a multiple of eight.
Build for ``esp12e`` in ``dio`` flash mode. The firmware refuses mismatches
before writing, because the core would otherwise rewrite a signed header byte.
From ``Firmware``, with the locked core installed and the key available offline::

    export SOURCE_DATE_EPOCH=$(git log -1 --format=%ct)
    IOTA_RELEASE_KEY_FILE=/offline/release.pem pio run -e core3
    python3 scripts/sign_release.py --key /offline/release.key

This runs the core 3.1.2 signer, verifies the result and prints the SHA-256
fingerprint. The output is ``.pio/build/core3/firmware.signed.bin``. Move any
existing signed output out of the way before repeating the command.

Check the output before distributing it. The signature covers the raw image,
including its UTC build timestamp and commit ID. An earlier timestamp requires
**Allow downgrade** for that install. Set ``SOURCE_DATE_EPOCH`` consistently for
reproducible builds. A core image without this fork's stamp requires unsigned mode
and downgrade permission. Its receipt uses a SHA-256 prefix as the build ID.

Install
-------

Choose the signed file in the browser or enter its absolute SD path ending
in ``.bin`` (case-insensitive). Install and restart, then check the
running build. The message log and planned restart record include source, policy,
signer fingerprint (or unsigned) and build. The original SD image is retained.

For automation, all three endpoints require admin Digest and ``X-IotaWatt-Update: 1``.
Use multipart POST ``/update/upload`` for the binary. Use form-encoded POST
``/update/sd`` (``path``) or ``/update/mode``
(``mode=signed``, ``mode=pinned`` with ``pem`` and optional ``also_release=yes``,
or ``mode=unsigned``). Persistence requires a second unsigned request with
``persistent=yes&confirm=unsigned`` while armed. Use ``?older=yes`` only on an
intentional downgrade. Read ``/status?stats&update`` to confirm the policy.
