=======================
File manager and editor
=======================

File systems
------------

Steadfast uses two file systems:

* **SD card (FAT32).** Stores configuration slots, auth and update trust slots,
  data logs, message logs, and user files.
* **Onboard flash (SPIFFS).** Mounted under ``/esp_spiffs`` for device-specific
  files and the read-only configuration mirror. In this fork, a failed SPIFFS
  mount never triggers an automatic format.

The web UI pages are embedded in firmware flash and do not need copies on the
SD card (see :doc:`devConfig` for the optional SD override).

File manager
------------

Open **Tools -> Files** (requires admin login).

The left pane lists folders and file sizes. Click a folder to select it as the
current folder, click a text file to open it in the editor, or click an image
to preview it. Right-click an entry for actions:

* **Files.** ``Edit`` (or ``View the end`` for files over 10 KB), ``Preview``,
  ``Download``, ``Delete``.
* **Folders.** ``Expand`` / ``Collapse``, ``Refresh``, ``Upload here``,
  ``Delete``.

Deletes ask for confirmation. The delete guard refuses to unlink paths that
share a starting FAT sector with an active log or sibling directory entry.

Uploading and creating files
----------------------------

Click **Upload** (or drop a file on the toolbar or a folder) to upload into the
current folder. Overwriting an existing file requires confirmation. **New
file** and **New folder** create entries in the current folder.

``POST /edit`` accepts one named multipart file with a Content-Length and a
boundary of at most 70 characters. The file limit is 1 MiB (16 KiB for
configuration). Send the HTTP headers promptly: after the request line,
the meter allows 500 ms for all headers together. That time counts toward
the 10-second upload budget, including a 300 ms reserve for the reply and
close. Oversized uploads return 413. A timeout returns 503 if the connection
still works.

The ESP8266 core reads the request line before the meter starts that timer.
An incomplete line can still block sampling until the stream times out.
The server does not send ``100 Continue``. With ``Expect: 100-continue``,
curl normally waits a second before sending data, using part of the budget.

Once the request line arrives, the meter processes buffered lines and data
without waiting for another packet. Each pass reads at most 6 KiB and stops
when 1.5 ms or less remains before sampling. A single card operation, flash
erase or settings validation can still delay a sample. Other HTTP requests
wait for this upload to finish. A disconnect or timeout before publication
cancels the staged upload. A failed or removed card can leave a ``.part``
file; the meter does not remove it from a replacement card. If the reply is
lost, check the destination before retrying.

Uploads to ``/esp_spiffs/`` do not require a writable SD card. Flash must
have room for **both the old and new copies** plus filesystem overhead.
Keep a separate backup: a power cut between renames can lose the destination.
At boot, the meter checks up to 32 names starting with ``/.edit-`` on flash
and removes reserved staging files named ``/.edit-xxxxxxxx`` or
``/.edit-xxxxxxxx.old`` (eight lowercase hexadecimal digits).

SD downloads (including text previews) still pause sampling. They close
early after a 3-second write stall or 10 seconds total. Check the received
length before using a download. For bulk log imports, use ``/xfer/`` on the
separate transfer build. It returns 409 for an authenticated ``POST /edit``
while a transfer is active. Release firmware has no ``/xfer/`` route.

Protected files
---------------

To prevent accidental damage:

* ``config.txt`` is managed through **Setup** and :doc:`backupRestore`.
* Internal files under ``/iotawatt/`` (data logs, message logs,
  ``config.a``/``.b``, ``auth.a``/``.b``, ``trust.a``/``.b``) cannot be
  overwritten from the file manager, and ``/iotawatt`` cannot be deleted.

Built-in editor
---------------

The editor is embedded in firmware and works offline with line numbers and
syntax highlighting for JSON, HTML, JavaScript, and CSS. **Save** (``Ctrl+S``)
writes changes; **Discard changes** reloads the saved file. Saving a ``.json``
file or ``config.txt`` validates JSON syntax first and reports line numbers on
errors. Leaving with unsaved edits prompts before discarding.

Text files larger than 10 KB (including ``iotamsgs.txt``) open read-only
showing the last 10 KB so saving cannot truncate the rest of the file. Download
large files to view or edit them locally.
