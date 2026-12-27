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

Read access
-----------

Set an admin password before sharing a read-only view. Without one, anyone
who can reach the unit can also change settings, whatever mode you choose.
With an admin password, choose one of these modes in Board under **Setup ->
Passwords**, or through :doc:`api`:

* ``login`` (default): sign in as **user** or **admin** to see readings.
* ``lan``: anyone on the meter's IPv4 subnet can read. This is the existing
  **Unrestricted LAN access** checkbox. Other subnets still need a login.
* ``open``: anyone who can reach the meter can read, including from a
  different subnet. This includes status, input names, usage history,
  network details and files normally available to **user**.

None of these modes gives a viewer permission to change settings. If only
Prometheus needs access from another subnet, leave the mode at ``login``
and issue a token for ``GET /metrics`` instead. Copy the token when it
appears. The meter keeps only a hash. If you lose it, rotate it.

Board's Passwords page says what a change means for Home Assistant and other
readers before you save it, and makes, replaces and clears the metrics token.
It asks for the current admin password with every change. After a new admin
password it logs your browser in again. Other browsers and programs need the
new password. A new admin password needs the user password entered again,
because the meter stores the two together.

SD card and flash recovery
--------------------------

The meter saves the device name (the Digest realm), password
hashes, read mode and optional metrics token hash in two files on the SD
card (``/iotawatt/auth.a`` and ``/iotawatt/auth.b``) and in onboard flash.
Keep the card and any backups private. The old ``/iotawatt/auth.txt`` is
imported once and is not kept up to date. After upgrading, boot with the
working card installed once so the meter can make the flash copy.

The meter checks each record's checksum and uses the newest valid version.
It prefers SD on a tie and logs disagreements without printing credentials.
Restoring an older SD card does not roll back a newer password in flash.
An unreadable or damaged pair of SD files is not trusted, even if one of
them still contains an older password. The meter logs when it falls back
to flash and rechecks the card so a newer copy can take over without a
reboot. The meter only ever uses the newest valid version it has seen
since starting. If that version is on the card but cannot be loaded, for
example because its partner file is damaged, it locks access rather than
fall back to an older flash copy. A damaged pair blocks edits. Back up
the card, then remove both damaged credential files (``auth.a`` and ``auth.b``) and any stale
``auth.txt`` with the power off. Keep the flash copy if you can log in.

If power fails during a save, the meter may need the original SD card to
tell whether the new settings took effect. Without that card, even with a
blank replacement, it stays locked rather than risk accepting an old
password or token. Access returns when the meter can read the original
card again. If the card is lost, use ``auth clear`` over USB as described
in :doc:`troubleshooting`.

If the card goes away, the running meter keeps its login settings in memory.
After a completed save, you can start without a card and still log in
with the same password to check status. Features that need the card,
including historical queries, can still return HTTP 503. Reinsert a writable
card before changing passwords, read mode or tokens. This keeps an edit
from living only on the device while a removable card still has credentials
you thought you had revoked.

A unit that has stored credentials but cannot read either copy refuses
access. See :doc:`troubleshooting` for the physical USB recovery procedure.

Request enforcement
-------------------

When a login is required, requests without valid credentials receive HTTP
401 before the body is read, and connections carrying unauthenticated bodies
are closed. Non-upload request bodies are capped at about 24 KB (larger bodies
receive HTTP 413).

Another web site that you have open can also send requests to the meter. Your
browser adds your saved login to them. If such a request would change
something, the meter answers with HTTP 428:

* The meter's own pages mark their requests with ``X-IotaWatt-Request``, which
  other sites can't send. Marked requests are accepted.
* Without the mark, ``Origin`` must name the address you use for the meter. If
  there is no ``Origin``, the same goes for ``Referer``.
* Some commands work as a plain address: restart, forget the Wi-Fi network,
  delete or rotate the logs, reset an integration and leave safe mode. If a
  browser asks for one without the mark and names no other site, it gets a page
  with a button. Nothing happens until you click **Send**. This includes
  addresses you type, because the meter can't tell them from a page that hides
  where it comes from. Such a page needs no click from you: an invisible image
  or a script in it is enough.
* Scripts and curl work as before. A script whose ``User-Agent`` starts with
  ``Mozilla/``, as in Windows PowerShell, gets HTTP 428 and the page for these
  commands. Add the header ``X-IotaWatt-Request: 1`` to it.

**Set an admin password.** Without one, DNS rebinding gets past all of this. A
web site can make its own name point to your meter. Your browser then takes the
meter for a part of that site and lets it send the mark too. The site can then
change everything that needs no password: settings, files, Wi-Fi and the
passwords themselves. An admin password stops this, because your browser
doesn't send the login it saved for the meter to another name.

Setting and changing passwords
------------------------------

Open **Setup -> Passwords**, enter an **admin** password and optional **user**
password, choose whether to enable **Unrestricted LAN access**, and click
**Save**. Changes take effect immediately.

Once an admin password is set, changing or clearing passwords requires the
current admin password. A blank field changes nothing. To turn passwords off,
check **Remove both passwords**. A new admin password with a blank user
password removes the user login, and the page asks first. While passwords are
set, the device name cannot be changed because it is part of the Digest realm
hash. Remove passwords, rename the device, and set passwords again.
