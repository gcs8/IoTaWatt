=======================
File manager and editor
=======================

File systems
------------

Steadfast uses two file systems:

* **SD card (FAT32).** Stores configuration slots, auth and update trust slots,
  data logs, message logs, and user files.
* **Onboard flash (SPIFFS).** Holds device settings and a configuration
  mirror under ``/esp_spiffs``. The meter can finish a recognizable
  interrupted cleanup. If it cannot identify the contents, it leaves them
  alone. Check :doc:`messageLog` for warnings.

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

**Tools -> Files** in Board shows the same card. The meter's list has no sizes, so
Board asks for them one by one, for up to 60 files at a time.

* Text files of up to 32 KB open in the editor. Of a larger one you see the last
  10,000 bytes, and it can't be edited.
* Before a save Board reads the file again. If someone else changed or deleted
  it, Board asks. After a save it reads the file back and compares it.
* After an upload of more than 128 KB Board looks whether the meter shows a new
  version of that size. If the meter doesn't show that, for example because
  there is a ``.gz`` file next to it, Board says that it couldn't check.
* Board protects ``/esp_spiffs``, ``/themes``, the root configuration files,
  the built-in pages and most of ``/iotawatt``. You can edit ``tables.txt``
  but cannot delete it.
* A new folder can't have a point in its name or above it. The meter would make
  a file instead.

.. _set-aside-logs:

Logs set aside
--------------

In Board, open **Tools -> Files**. Look for copies of ``iotalog.log``
(Current) and ``histlog.log`` (History) in ``/iotawatt`` and of integration
logs in ``/iotawatt/integrations``. The meter adds ``.damaged-`` and a
numeric timestamp to each name. It never removes these copies automatically.
Board lets you delete them. Folders, live logs and ``.ahead-`` copies stay
protected.

Download and verify your copy before deleting anything. For large files,
power off the meter and use a card reader.

Downloads
---------

Board checks the file length. Its download limit is 8 MiB for all files.
Stay in Files. Leaving the page stops the download. Allow up to
two minutes for a large static file. The meter can sample between bursts,
though other web requests have to wait. Live logs still have a ten-second
limit. See :doc:`api` for which downloads qualify.

Uploading and creating files
----------------------------

Click **Upload** (or drop a file on the toolbar or a folder) to upload into the
current folder. Overwriting an existing file requires confirmation. **New
file** and **New folder** create entries in the current folder.

Upload one file at a time, up to 1 MiB (16 KiB for configuration). Other
web requests wait during an upload. If the connection breaks, check the
folder before trying again. An unfinished upload can leave a ``.part`` file.
A complete upload that could not take its name can also remain there until
the next upload under that name. See :ref:`edit-deadline` for time limits.

Uploads to ``/esp_spiffs/`` do not require a writable SD card. Flash must
have room for **both the old and new copies** plus filesystem overhead.
While the new file takes its place, the old one waits as ``/~/<its name>``.
After a power cut the next boot puts it back. A file can be replaced only if
its path on flash has at most 29 characters. The boot also checks up to 32
names starting with ``/.edit-`` on flash and removes staging files named
``/.edit-xxxxxxxx`` (eight lowercase hexadecimal digits). Both kinds of name
are reserved.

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
