=========================
HTTP API for integrations
=========================

This page documents the read-only HTTP endpoints used by Home Assistant,
Node-RED, Telegraf, and custom scripts.

Data plane and control plane
----------------------------

The HTTP server separates two endpoint groups:

* **Data plane.** Read-only endpoints for measurements and device status
  (``/status``, ``/query``, ``/feed/list.json``, ``/feed/data.json``). These
  never return configuration secrets, passwords, API keys, or arbitrary files.
* **Control plane.** Configuration, file manager, passwords, commands, and
  firmware update endpoints used by the web UI. Control-plane routes are not a
  stable integration API and reject cross-site browser requests via
  ``Sec-Fetch-Site``.

Authentication uses HTTP Digest (``qop=auth``) over plain HTTP:

* ``user`` accesses the data plane only. Give integrations a ``user`` login.
* ``admin`` accesses both planes.

With no admin password set, both planes are open to the network. Set an admin
password and a separate user password under **Setup -> Passwords** (see
:doc:`passConfig`).

Data plane endpoints
--------------------

All data-plane endpoints accept ``GET`` requests and return JSON unless noted.

``/status``
^^^^^^^^^^^

Streamed in 256-byte chunks. Include one or more query parameters to request
sections (for example ``/status?inputs=yes&outputs=yes`` or
``/status?wifi=yes``):

* ``stats``. Firmware ``version`` (``26_12_00`` for the first release), ``build`` (git
  commit hash), ``product`` (``IoTaWatt Steadfast``),
  ``starttime``, ``currenttime``, ``runseconds``, ``stack`` (free heap bytes),
  ``frequency``, ``cyclerate``, ``chanrate``, ``spi_skips``, ``sample_skips``,
  ``wifi_restarts``, ``lowbat``, ``rtc_ok``, ``rtc_lowbat``, ``time_valid``,
  ``ntp_synced``, ``time_source``, ``time_conflict``, ``time_step``,
  ``log_ahead``, ``sd_ok``, ``log_failed``, ``log_pending``, ``log_age_s``,
  ``safe_mode``, ``tier``, ``crash_streak``, ``uptime_ms``, ``min_heap``,
  ``min_block``, ``reset_reason``, ``restart_tag``, ``prior_trace``, and
  ``previous_boot`` (when a valid warm-boot snapshot exists). Requesting
  ``stats``, ``update``, or bare ``/status`` also includes top-level update
  trust fields (``update_mode``, ``update_release_key``,
  ``update_persistent_unsigned``, and optional ``update_warning``,
  ``update_window``, ``update_pin``, ``update_also_release``).
* ``inputs``. Array of active inputs in channel order. Includes ``channel``
  plus voltage fields (``Vrms``, ``Hz``, ``phase``) or power fields (``Watts``
  string, ``Pf``, ``phase``, ``lastphase``, optional ``reversed``). Includes
  ``sample_fault`` (``2`` to ``6``) only while a fault is active; omitted on
  healthy channels.
* ``outputs``. Array of ``name``, ``units``, and ``value`` (``null`` in safe
  mode tier 1).
* ``wifi``. ``connecttime``, ``SSID``, ``IP``, ``setupIP`` (chosen non-LAN
  hotspot gateway IP), ``channel``, ``RSSI``, and ``mac``.
* ``datalogs``. Array of ``id`` (``Current``, ``History``, integrators),
  ``firstkey``, ``lastkey``, ``size``, and ``interval``.
* ``integrations``. Request ``/status?integrations=yes`` for the ``name``,
  ``state`` (``ok``, ``backoff``, ``recovering``, or ``quarantined``),
  consecutive integration log ``failures``, and ``last_error_age_s`` for each
  integrator. The age is in seconds, or ``null`` before the first failure
  since startup. See :doc:`integrators` for recovery instructions.
* ``uploaders``. Array of ``id``, ``status`` (``running`` or ``stopped``),
  ``lastpost``, and optional ``message``.
* ``device``. ``name``, ``timediff``, ``allowdst``, and legacy ``update``
  (always ``NONE``).
* ``passwords``. Boolean flags ``admin``, ``user``, and ``localAccess``.

``/query``
^^^^^^^^^^

Returns historical data in JSON or CSV. See :doc:`query` for all parameters.
Key limits and protections:

* Maximum 64 columns, 4,096-byte ``select`` argument, 128 bytes per selector.
* Minimum ``group`` is 5 seconds (``group=1s`` to ``4s`` return ``400``).
* Streamed with a 3-second per-chunk stall timeout and a 60-second soft budget.
* Unreadable endpoint reads, missing clock/log, or safe mode tier 1 return
  ``503`` with ``Retry-After``. Unreadable mid-stream boundaries emit ``null``
  and abort without a final chunk after three consecutive bad groups.

``/feed/list.json`` and ``/feed/data.json``
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Emoncms-compatible feed endpoints kept for external clients (Graph+ was removed
from the web UI, not these APIs):

* ``/feed/list.json`` streams the feed catalog (``id`` with ``IV``, ``IP``, or
  ``IE`` prefix, ``tag``, ``name``) and aborts the connection without a final
  chunk if JSON allocation fails.
* ``/feed/data.json?id=<id>[,<id>...]&start=<ms>&end=<ms>&interval=<s>`` (or
  ``mode=daily|weekly|monthly|yearly``) validates bare and bracketed ID lists
  before allocating (empty entries, malformed brackets, and invalid prefixes
  return ``400``; unknown names with valid prefixes yield ``null``). Bounds:
  at most 64 IDs, 2,048 decoded ID bytes, 2,001 inclusive rows, and 8,192
  values (rows times IDs). Larger requests return ``400``. Times are unsigned
  (past 2038 safe), out-of-range points return ``null``, and missing
  ``interval``/``mode`` returns ``400``.

Both feed routes enforce heavy-request memory and per-IP rate admission.

Errors and admission limits
---------------------------

* ``400``. Bad request or exceeded query/feed parameter limits.
* ``401``. Login required (Digest challenge in ``WWW-Authenticate``). Unauthenticated
  requests with bodies are rejected before reading the body and closed.
* ``413``. Request body too large (over 1 KB on data-plane paths, over 16 KiB
  for config uploads, about 24 KB on other non-upload routes, or chunked body).
* ``503``. Busy or unavailable. Wait for ``Retry-After`` seconds and retry.

  * **Light admission** (``/query`` and ``/status`` without ``stats``).
    Requires free heap above the 6,000 B floor and a largest free block of at
    least 2,048 B.
  * **Heavy admission** (``/status?stats``, ``/feed/*``, directories,
    multipart uploads). Requires at least 10,000 B free heap and a 4,096 B
    largest block.
  * **Recovery hold.** Admission reopens after 3 seconds continuously above the
    active thresholds.
  * **Per-IP rate limit.** Each caller IP may send 10 heavy requests back to
    back, then 1 per 400 ms. ``401`` Digest challenges do not spend tokens.

Compatibility
-------------

The data plane preserves existing field names and shapes. Native host tests pin
Home Assistant's exact requests (``/status?wifi``, ``/status?inputs&outputs``,
``/query?show=series``, and its ``/query?select=...`` shapes) and verify
byte-identical response bodies.
