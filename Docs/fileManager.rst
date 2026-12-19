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

The meter pauses sampling during legacy transfers. ``POST /edit`` accepts a
single named multipart file with a Content-Length. The upload limit is 1 MiB
(16 KiB for configuration). Allow 10 seconds per upload or SD file download,
including the text preview. Oversized uploads return 413. A timeout before
streaming returns 503. A slow download closes early if a write stalls for
3 seconds or the total budget runs out. Check the received length before
using a download. For bulk log imports, use ``/xfer/`` on the separate
transfer build. That route is not available on release firmware.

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
