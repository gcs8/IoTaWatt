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
A folder with more than 100 files and folders in it, or more than six levels,
is not deleted. Delete parts of it first, or use a card reader.

Files in the Board theme
------------------------

**Tools -> Files** in Board shows the same card. The meter's list has no sizes, so
Board asks for them one by one, for up to 60 files at a time.

* Text files of up to 32 KB open in the editor. Of a larger one you see the last
  10,000 bytes, and it can't be edited.
* Before a save Board reads the file again. If someone else changed or deleted
  it, Board asks. After a save it reads the file back and compares it.
* After an upload of more than 128 KB Board looks whether the meter shows a new
  version of that size. If the meter doesn't show that, for example because
  there is a ``.gz`` file next to it, Board says that it couldn't check.
* These are locked: everything in ``/iotawatt``, ``/esp_spiffs`` and
  ``/themes``, the configuration files in the main folder, and the pages of the
  built-in UI. ``tables.txt`` can be edited, but not deleted. This is stricter
  than the meter itself, which would delete an integration log.
* A new folder can't have a point in its name or above it. The meter would make
  a file instead.

Uploading and creating files
----------------------------

Click **Upload** (or drop a file on the toolbar or a folder) to upload into the
current folder. Overwriting an existing file requires confirmation. **New
file** and **New folder** create entries in the current folder.

``POST /edit`` accepts one named multipart file with a Content-Length and a
boundary of at most 70 characters. The file limit is 1 MiB (16 KiB for
configuration). The request line and headers must arrive within 2 seconds of
the first byte, as for any request (see :doc:`api`), or the connection closes
without a reply. From the first byte the meter allows 10 seconds to store a
block (1,536 bytes or the rest of the file). Each block starts that clock
again, up to 20 seconds total. Both limits include 300 ms for the reply and
close. Oversized uploads return 413. A timeout after the headers returns
503 if the connection still works.

The server does not send ``100 Continue``. With ``Expect: 100-continue``,
curl normally waits a second before sending data, using part of the budget.

Once the headers have arrived, the meter processes buffered data
without waiting for another packet. Each pass reads at most 6 KiB and stops
when 1.5 ms or less remains before sampling. A single card operation, flash
erase or settings validation can still delay a sample. Other HTTP requests
wait for this upload to finish. A disconnect or timeout before publication
cancels the staged upload. A failed or removed card can leave a ``.part``
file; the meter does not remove it from a replacement card. If the complete
new file can't take its name, the reply is 500 and the file stays on the card
as ``<name>.part`` until the next upload under that name. If the reply is
lost, check the destination before retrying.

Uploads to ``/esp_spiffs/`` do not require a writable SD card. Flash must
have room for **both the old and new copies** plus filesystem overhead.
While the new file takes its place, the old one waits as ``/~/<its name>``.
After a power cut the next boot puts it back. A file can be replaced only if
its path on flash has at most 29 characters. The boot also checks up to 32
names starting with ``/.edit-`` on flash and removes staging files named
``/.edit-xxxxxxxx`` (eight lowercase hexadecimal digits). Both kinds of name
are reserved.

Large static SD downloads (``?download=true``), including logs set aside as
``.damaged-…``, let the meter sample between bursts. They close after 3 seconds
without progress or 2 minutes total. Other web requests wait in the meantime.
Board checks for ``download-pieces`` in the ``caps`` of ``/api/v1/info``.
It allows up to 16 MiB on this path and 8 MiB otherwise. On older firmware
it can resume text downloads at a line boundary. For larger files use a card
reader. Leaving Files stops a download.

Live logs, previews, theme files and gzip files still pause sampling and keep
the 10-second limit. Check the received length before using a download.
For bulk log imports, use ``/xfer/`` on the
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
