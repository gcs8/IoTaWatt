Developing themes (draft)
=========================

A theme is a static site that runs in the browser. The firmware serves its
files and answers API calls. It does not load theme code or interpret the
manifest. This draft describes the author contract. It does not change the
firmware or replace the current UI.

Try the example
---------------

From the repository root, with Python 3.12::

    cp -R themes/_template themes/workshop
    # Change the id in themes/workshop/theme.json to workshop.
    python3 tools/theme-dev/serve.py themes/workshop --scenario mains-72

Open the loopback address it prints. Edit a file and reload. Use ``--scenario
single`` for discovery with ``/status`` polling. ``mains-72`` also simulates
future ``live`` and ``meta`` support. Use ``--scenario legacy-fw`` for a
meter without the v1 API or ``--scenario three-wye`` for derived references.
The preview serves ``/recovery`` from the ``recovery`` folder. Its history
replies omit ``measuredSeconds``.

* ``--fault busy`` returns 503 on every third poll. ``offline`` closes the
  connection and ``restricted`` models a script fault. Outputs are null,
  series discovery works and history queries return 503. Use the direct
  theme URL to inspect a restricted boot after the dispatcher falls back.
  ``corrupt-theme`` and ``broken-sdwebui`` add damaged files for Recovery.
  ``low-memory`` refuses the larger replies until a restart. ``--fault files``
  adds logs set aside and a folder with 101 entries.
* ``--digest USER:PASS`` enables a browser Digest challenge for admin
  requests. Use throwaway values only. Command lines are visible to other
  processes. ``--bucket`` starts with ten requests and replenishes one
  every 400 ms. ``--fast`` skips simulated latency.
* Writes affect memory only. ``--record out.jsonl`` creates a private file
  with request paths, config hashes and submitted configs. Keep it outside
  the repository. The mock does not run scripts or recompute power.
* ``--device`` replaces fixture data with reads from a unit you own. It
  accepts a private HTTP IPv4 origin. Only GET requests to ``/status``,
  ``/query``, ``/tables.txt`` and v1 data routes pass by default. The
  optional ``--allow-writes`` permits real changes and config reads. Do
  not use it with untrusted code. The proxy does not relay browser logins.

On firmware without a dispatcher a plain copy of the starter can run from an
SD directory with its own ``index.htm``, JavaScript and CSS. Use a direct
directory URL with a trailing slash. Current folder permissions still apply.
The built-in UI comes from ``SD/`` in the source tree. Open it at
``/?ui=classic``. An older firmware release can require
login even for reads. The preview is the safer place to try configuration changes.

Selection, installation and trust
---------------------------------

The plan is to ship Board as the default, with Instrument, Loadcenter,
Home and optional Classic on SD. Classic is never the theme default. A
small ``Basic`` view in flash will show live inputs, outputs, phases and health
read-only. Recovery already lives in flash so a broken theme cannot block
repairs. The combined target is 20 to 25 KiB compressed.

A first-run picker will offer live previews. Any viewer may select a theme
for this browser with ``/?theme=workshop``. An empty value clears the
``sf_theme`` cookie. The cookie takes priority over ``device.theme``.
Only an admin can change the device default on a protected unit. ``/``
redirects to ``/themes/<id>/`` or reports why it fell back. ``/recovery``
works independently of the selected theme.

Install a zip from ``package.py`` under **Recovery -> Themes**. The browser
checks the file list and every hash, uploads the entry page last, reads each
file back and then removes files the new version does not ship. A gallery
with one-click installation is planned, and official themes will carry a
**signed** badge. Unsigned themes are allowed. Today none are signed. A signature identifies the publisher;
it does not make code safe.

A theme runs with the viewer's authority. With an admin session it can
change passwords, overwrite configuration or delete logs. The firmware
still rejects unsigned firmware images. Install only code you trust.
Keep secrets out of user-readable theme directories. Keep SD backups in
admin-only ``/backup/``, never ``/user/``. Treat downloaded configs as
private. A content security policy is not a sandbox.

Access and requests
-------------------

With no admin password, the device is open for all operations, including
theme installation. With a password, show readings first and require an
admin login for every write, including commands, file operations, updates
and theme changes on the device. Do not fetch config just to discover
permissions. Offer **Log in as admin** before opening the editor. The
browser handles Digest. Close the browser to clear a cached login. A
skippable first-login password prompt and a public ``Basic`` status switch are
planned. UI checks do not replace server authorization.

Start with ``GET /api/v1/info``. Check ``api_min``, ``api``, ``caps`` and
``level``. A 404 means API 0 and no capabilities. Other failures do not
mean API 0. For a viewer or an older unit, read ``/status?passwords``.
Only an explicit false ``passwords.admin`` means no password. If the
answer is missing, stay read-only. The starter requests the admin-only
config after a login click. If ``caps`` has ``themes``, navigate to
``/recovery/login?to=<path>`` instead. The browser asks and then returns to
that path. Existing firmware restrictions still apply, including
real admin authentication for signed updates and integration resets.

Use these routes. See :doc:`api` and :doc:`query` for current details.

* Fetch ``/api/v1/live?meta=1`` when live data and metadata are available.
  Poll ``/api/v1/live`` and refresh metadata when ``cfg`` changes. Inputs
  are rows of channel, volts and Hz for a VT, or channel, watts and VA for
  a CT. A fault code may follow. Output values follow config order. Null
  means unavailable. Ignore unknown fields and extra trailing elements.
* Otherwise use ``/query?show=series`` and ``/status?inputs&outputs``.
  Request ``/status?stats`` at most every five minutes, and again after a
  restart of the meter. Other status flags are
  ``wifi``, ``datalogs``, ``device``, ``passwords``, ``integrations`` and
  ``uploaders``. Show the network name
  and addresses to an admin only. Refresh uploaders only while
  visible and at most once every 30 seconds, a little faster for 10 seconds
  after a save. Use ``/tables.txt`` for models.
* Keep history queries to 300 rows and eight columns. For a total split
  across requests, use JSON with ``group=all``. On the first request add
  ``header=yes&coverage=yes``. Reuse both UTC endpoints from ``range`` as
  ``begin`` and ``end`` for every other part. A null ``measuredSeconds``
  means unknown coverage. An absent field means no coverage report. See
  :doc:`query`.
* Serialize requests per origin. Stop polling hidden pages. Honor
  ``Retry-After`` on 503 and back off on other failures. Never retry an
  uncertain write automatically.
* Send ``X-IotaWatt-Request: 1`` on same-origin requests. Theme HTML uses
  ``connect-src 'self'``. Planned cross-origin peer fetches (F6/F7) need
  their own policy. Only ``/api/v1/summary`` is planned for peer reads,
  without credentials or custom headers. Discover peers through
  ``/api/v1/peers`` if advertised.
* Admin routes include ``/config.txt``, ``/edit``, ``/api/v1/remove``, ``/list``, ``/command``,
  ``/vcal``, ``/auth``, ``/wifi``, ``/wifi/scan`` and the three update
  routes ``/update/upload``, ``/update/mode`` and ``/update/sd``. Limit
  message reads to ``/iotawatt/iotamsgs.txt?textpos=-10000``. For older ones ask
  for a longer tail and close the connection where the known part begins. Burden data
  lives at ``/esp_spiffs/config/device/burden.txt``. Calibration and phase
  checks run only on request. Do not use diagnostics, compatibility feeds,
  metrics, lab import routes or undocumented flags.

Frozen responses stay unchanged. Within v1, additions must not remove or
retype existing data. A breaking change requires a new major. The plan is
to keep both versions for at least 24 months and four releases, announce
retirement a release ahead and report deprecations in ``info.deprecated``.

Saving configuration
--------------------

On a blank card, ``/config.txt`` returns 200 with a zero-byte document and
its ``X-configSHA256``. Offer built-in setup instead of parsing empty JSON.
On a configured unit, read the whole tree and its hash. Preserve unknown keys,
including keys inside arrays, output scripts and other themes' settings.
Warn about affected Home Assistant entities before renaming inputs or
outputs. Keep shared tariff, cadence and color settings in ``ui``. Limit
``ui.t.<id>`` to 256 bytes and ``ui`` to 2 KiB. ``ui.tariff`` holds a flat
price: ``rate`` and optionally ``export``, both numbers per kWh, and
``currency``, a code such as ``USD``. Apply the rate to net kWh before display
rounding. Show no cost without the applicable rate. Store browser preferences
under ``sf.<id>.``. Do not put credentials there.

Download a backup first. Re-read before saving. Post one multipart file
named ``/config+1.txt`` to ``/edit`` with the original hash header. A 409
means the config is stale or a restart is pending. Reload rather than
forcing a write. A 413 means the config exceeds 16 KiB. Read the result
back before reporting success. The starter implements this locally. The
optional client module below also keeps backups. Official themes share the
editors and the save path in ``themes/_kit``. Its README describes them.

Client module
-------------

Import what you need from ``/steadfast-api.v1.js``. Firmware without it returns
404, so load it with a dynamic ``import()`` if you support older units. It has
no dependencies and changes only by addition within v1. Every request is
same-origin, runs one at a time and carries ``X-IotaWatt-Request``. The module
never sees a login.

* ``info(fresh)`` returns ``/api/v1/info``, or ``{api: 0, caps: []}`` on older
  firmware. ``auth()`` returns the caller's level. ``login()`` leaves the page
  for the browser's prompt and comes back.
* ``get(url, {signal})`` returns parsed JSON. ``send(url, init)`` returns
  ``status``, ``headers``, ``text`` and ``data``. Errors have ``kind`` (``auth``,
  ``forbidden``, ``busy``, ``conflict``, ``too_large``, ``offline``,
  ``cancelled`` or ``http``), ``status`` and ``retryAfter``. A read refused as
  busy is repeated. A write or a ``/command`` never is.
* ``scope.signal`` applies to every request and ``sleep(ms)`` without a signal of
  its own. Abort it to stop whatever the page is doing.
* ``poll(source, ms, onData, onError)`` takes a URL or a function. It pauses
  while the page is hidden, backs off up to 30 seconds and returns ``stop()``.
  It stops by itself when access is denied.
* ``live()`` returns ``cfg``, ``meta``, ``in`` and ``out`` from live data or
  from the legacy routes. Legacy frames have ``legacy: true``.
* ``loadConfig()`` returns ``text``, ``json`` and ``sha``. ``json`` is ``null`` on
  a blank card and ``undefined`` if the text does not parse.
* ``saveConfig(next, {prevSha})`` checks for a conflict, copies the old config
  to ``/backup/`` on the card, saves and reads back. Then it removes all but the
  five newest copies. If that fails the save still counts, and the next one
  tries again. No copy stays in the browser. An object is merged: keys you leave out
  stay, and a key set to ``undefined`` is removed. List members pair by
  ``channel``, then ``name``, then position if the length is unchanged. Each
  stored member is used once. A string is stored exactly.
  A failure carries ``backup`` and ``saved`` once those steps are done.
* ``upload(path, blob)``, ``remove(path)`` and ``list(dir)`` manage files under
  ``/themes/``, ``/backup/`` and ``/user/``. Pass ``{unsafe: true}`` to write
  elsewhere. ``remove`` sends POST if ``caps`` has ``remove``, otherwise DELETE.

Importing the module starts a watchdog. Call ``window.sf.ready()`` once the
page works. Otherwise it shows links to Recovery after ten seconds.

Services and references
-----------------------

Without ``device.service`` the phase display is off. ``single`` has A only
and needs no leg selection. ``split`` has A, B and the 240 V pair AB.
``three`` means four-wire wye with a neutral. ``three_delta`` means
three-wire delta without one. Both use A, B, C and line pairs AB, BC, CA.
A voltage reference on delta spans two lines, so give it a pair.
Store canonical tags, not display names. ``device.phase_labels`` defaults
to L1, L1/L2 or A/B/C. Three-phase owners can use L1/L2/L3 instead.

Channel 0 is the unit's reference VT. Assign a phase to each additional
VT too. A CT selects a VT by ``vchan``. Show its channel, ``vphase`` in
degrees and effective ``vmult``. A tag describes wiring; changing it must
not silently change a measurement. For example, a CT on B can use VT A
with a +120 degree shift, or VT B directly with zero shift. Let the owner
apply a derived shift separately. Reject missing references, conflicting
labels and unsupported tags. Ask for an explicit tag when inference fails.

.. important::

   Store conductor tags in ``phase_tag``, even when the input has no
   calibration. Firmware uses ``phase`` for numeric sensor calibration in
   degrees. Never change it when assigning tags. This preserves existing
   configurations and Home Assistant compatibility. Firmware 26_12_00 and
   later accepts ``vphase`` up to ±360 degrees. Older firmware replaces a
   shift beyond ±90 degrees with 0. The starter blocks new shifts outside
   that range unless the meter reports ``phases``.

An explicit tag wins. Selecting **None (infer)** removes ``phase_tag``.
The starter's **Apply** suggestion can change scale alone. A tag cannot
establish clamp direction. When correcting scale, preserve a shift within
12 degrees of a half-turn from the suggested phase. The starter skips
uncertain changes involving Reverse or a negative scale. Board checks wiring
separately in ``themes/_kit/setup-phases.js``.

Without a tag, split ``double`` means AB. For other CTs, start at the
selected VT's tag P.
Normalize the shift modulo 360 and snap to 30-degree steps within 12
degrees. A missing VT tag, unsupported scale or unmatched shift means
``unknown``. On delta every CT without a tag is ``unknown``. The starter uses an absolute scale tolerance of 0.02 after
doubling.

* At scale 1, split shifts of 0 and 180 select P and the opposite leg.
  On three-phase wye, 0, 120 and 240 select P and the next two lines
  in cyclic order. Shifts of 180, 300 and 60 reverse sign on those same
  lines. Neither ``reverse`` nor automatic ``reversed`` changes a tag.
* At scale 1.732, shifts of -30, +90 and -150 select AB, BC and CA when
  the reference is A. Rotate the pairs for B or C.
* Planned live metadata carries ``svc``, ``ph_labels`` and each input's
  ``ph`` and ``ph_src`` (explicit, inferred or unknown). Peer summaries
  use ``svc``, ``V`` and ``phW`` keyed by tag. Omit unknown values rather
  than reporting zero. Discovery advertises ``svc`` and channel 0 ``ph``.

Render one, two or three lines. Count only ``grid`` CTs in service totals,
not ``subfeed``, ``solar``, ``circuit`` or ``none``. Split line-to-line
watts equally and mark the result approximate. Count unknown and unassigned
CTs separately. Only tagged VTs measure voltage. Label derived values as
assumed equal. A loose-neutral warning needs at least two measured phases.

Hide balance for single phase. Otherwise show imbalance only when every
line exceeds 50 W. Divide the largest absolute deviation from mean power
by that mean and display a percentage. Label neutral current an estimate:
the absolute current difference for split, or the magnitude of the vector
sum at 0, -120 and +120 degrees for wye. Hide it for single and delta.

Submitting a theme
------------------

Run ``python3 tools/theme-dev/check.py themes/workshop``. The schema lists
the accepted SPDX licences, feature names and paths. The ID ``classic``
is reserved for the official ``themes/classic`` directory. Use lowercase names,
at most one subdirectory and no parent segments. ``files`` and ``size``
are for generated manifests only. File hashes and file sizes describe
stored bytes, including compression. Totals exclude the manifest in its
own size fields. CI counts the manifest against the device budget.

Use relative assets and external script files on the same origin. Do not
use CDNs, dynamic evaluation or inline scripts. Keep a literal Recovery
link in the entry. Declare routes as hash paths, for example
``setup.inputs`` at ``#/setup/inputs``. Mark partial themes incomplete.
Recovery then says that some pages are only in the built-in UI.
Check phone widths, keyboard navigation and both color schemes. The static
checks do not prove that a page works or that a theme is trustworthy.
