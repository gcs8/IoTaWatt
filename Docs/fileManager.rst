=======================
File manager and editor
=======================

File systems
------------

Steadfast uses two file systems:

* **SD card (FAT32).** Holds settings, logs and your files.
* **Onboard flash (SPIFFS).** Look under ``/esp_spiffs`` for device settings
  and a backup configuration. A failed mount does not format flash. Check
  :doc:`messageLog` for warnings.

The built-in pages and Recovery run from firmware flash. Board and
Instrument need the card. See :doc:`devConfig` for the optional SD override.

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

Confirm before deleting a folder. The meter checks the whole folder first.
It allows up to 100 entries across all levels, counting files and subfolders.
The selected folder is level one of six. If the check fails, nothing is
deleted. If deletion starts and then fails, check what remains before retrying.

Files in the Board theme
------------------------

Board checks the sizes of up to 60 files at a time.

* Edit text files up to 32 KB. Larger files open read-only at the last
  10,000 bytes.
* Board warns if a file changed before you saved it. It checks the saved
  copy against your edits.
* For uploads over 128 KB, Board checks the size. A matching ``.gz`` file
  can prevent that check.
* Board protects ``/esp_spiffs``, ``/themes``, the root configuration files,
  the built-in pages and most of ``/iotawatt``. You can edit ``tables.txt``
  but cannot delete it.
* Avoid dots anywhere in a new folder's path. The meter would create a file.

.. _set-aside-logs:

Logs set aside
--------------

In Board, open **Tools -> Files**. Look for copies of ``iotalog.log``
(Current) and ``histlog.log`` (History) in ``/iotawatt`` and of integration
logs in ``/iotawatt/integrations``. The meter adds ``.damaged-`` and a
numeric timestamp to each name. Board lets you delete these copies.
Folders, live logs and ``.ahead-`` copies stay protected.

Save a copy and check it before deleting anything.

Downloads
---------

Board checks the file length and limits every download to 8 MiB. For
larger files, power off the meter and use a card reader.

Stay in Files until the download finishes. Allow up to two minutes for a
large file. The meter can keep sampling while sending a saved copy. Other
web requests wait. Live logs still have a ten-second limit. See :doc:`api`.

Uploading and creating files
----------------------------

Click **Upload** (or drop a file on the toolbar or a folder) to upload into the
current folder. Overwriting an existing file requires confirmation. **New
file** and **New folder** create entries in the current folder.

Upload one file at a time, up to 1 MiB (16 KiB for configuration). Other
web requests wait during an upload. If the connection breaks, check the
folder before trying again. An unfinished upload can leave a ``.part`` file.
A complete upload that could not take its name can also remain there until
the next upload under that name.

To replace a file in ``/esp_spiffs/``, leave room for both copies. The
path after ``/esp_spiffs`` can use 29 bytes (29 ASCII characters). Count
the slash before the first name. If power fails during replacement, the
meter tries to restore the old file at startup. See :ref:`edit-deadline`.

Use **Setup** or :doc:`backupRestore` to change ``config.txt``. The file
manager cannot overwrite the meter's own files in ``/iotawatt`` or delete
that folder.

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
