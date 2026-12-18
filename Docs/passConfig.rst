=======================
Passwords configuration
=======================

A fresh unit has no login restrictions on reading data or changing settings.
Set an **admin** password (and optionally a read-only **user** password) on any
shared network.

Steadfast uses HTTP Digest authentication (``qop=auth``) over plain HTTP. Digest
protects the password from being sent in cleartext, but it does not encrypt
traffic or authenticate request bodies. An on-path attacker on the LAN who can
tamper with an active admin session can still alter requests. Keep the device
on a trusted LAN and do not expose it directly to the internet.

Administrative login
--------------------

Setting an **admin** password protects all configuration, file manager,
password, command, and firmware-update endpoints (the control plane). The
username is ``admin``.

Record the password securely. Steadfast stores only Digest hashes, not the
plaintext password.

User login
----------

The optional **user** password grants read-only access for external software
such as Home Assistant, Node-RED, Telegraf, and scripts. The username is
``user``. It can read the data plane (``/status``, ``/query``, ``/feed/*``) and
files under ``/user/``. It cannot access configuration, passwords, the file
manager, or admin commands. See :doc:`api`.

Unrestricted LAN access
-----------------------

Enabling **Unrestricted LAN access** lets clients on the IoTaWatt's own IPv4
subnet read the data plane without a password. Control-plane actions still
require the **admin** login. Requests from other subnets, VLANs, or routed
networks still require authentication.

Fail-closed credential storage
------------------------------

Passwords are stored in two preallocated 1 KiB A/B slot files
(``/iotawatt/auth.a`` and ``/iotawatt/auth.b``) with CRC32 checksums and
STAGING/COMMITTED headers, paired with an append-only "auth configured" marker
in ESP flash (bytes 2048 to 4095 of the EEPROM sector). Legacy
``/iotawatt/auth.txt`` is imported once at boot and is not updated afterward.

If a slot is damaged, if a valid slot sits next to a missing or unfinished
peer, or if slots are missing while the flash marker is set, the unit boots
locked and refuses every authenticated request rather than failing open. See
:doc:`troubleshooting` for the physical SD and USB ``auth clear`` recovery
procedure.

Keep ``auth.a``, ``auth.b``, and any legacy ``auth.txt`` files private because
they contain password hashes.

Request enforcement
-------------------

When an admin password is set, requests without valid credentials receive HTTP
401 before the body is read, and connections carrying unauthenticated bodies
are closed. Non-upload request bodies are capped at about 24 KB (larger bodies
receive HTTP 413). Browser state-changing requests from another web site are
rejected with HTTP 403 via ``Sec-Fetch-Site``.

Setting and changing passwords
------------------------------

Open **Setup -> Passwords**, enter an **admin** password and optional **user**
password, choose whether to enable **Unrestricted LAN access**, and click
**Save**. Changes take effect immediately.

Once an admin password is set, changing or clearing passwords requires the
current admin password. Leaving the new admin password blank disables
passwords. While passwords are set, the device name cannot be changed because
it is part of the Digest realm hash. Remove passwords, rename the device, and
set passwords again.
