=========
Query API
=========

Overview
--------

The Query API returns historical data from the SD card data logs over HTTP in
JSON or CSV format. Table columns can include timestamps, input channels, and
configured outputs. Rows group measurements by fixed intervals or calendar
periods (days, weeks, months, years) honoring daylight saving rules, month
lengths, and leap years.

In this fork, ``/query`` streams responses cell by cell to bound heap use,
uses an in-memory FAT checkpoint table to bound backward seeks on large logs,
and validates every log read instead of returning stale or fabricated values.

Query types
-----------

* ``show``. Lists all inputs and outputs available to ``select``. Once
  configuration is loaded, ``show=series`` works even without valid time or an
  open log.
* ``select``. Returns a table of values for a selected time range and grouping.

``/query?show=series``
----------------------

Example request::

    http://iotawatt.local/query?show=series

Always returns JSON listing each input and output name with its primary unit::

    {"series":[{"name":"voltage","unit":"Volts"},{"name":"mains1","unit":"Watts"},
    {"name":"mains2","unit":"Watts"},{"name":"solar","unit":"Watts"},
    {"name":"heat_pump","unit":"Watts"},{"name":"mains","unit":"Watts"},
    {"name":"used","unit":"Watts"}]}

``/query?select=...``
---------------------

``select=[<series1>[,<series2>...]]``
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Required. Selects up to 64 columns (including ``time``). The ``select``
argument is limited to 4,096 bytes total and 128 bytes per element. Three
series types are supported:

* ``time[.local|.utc][.iso|.unix]``. Start timestamp of each group. Defaults
  are ``.local`` and ``.iso``.
* ``<voltage input or output>[.volts|.hz][.d<n>]``.
* ``<power input or output>[.watts|.amps|.wh|.va|.var|.varh|.pf][.d<n>]``.

Inputs default to volts or watts. Outputs default to their configured unit.
An explicit unit overrides the default. ``.d<n>`` overrides decimal places.

Example::

    select=[time.local.unix,mains.watts.d0,solar.wh.d1]

For a Watts output with constants, ``.wh`` evaluates the power expression
on the group averages and multiplies by the logged hours. A 600 W offset
adds 100 Wh in ten logged minutes. A multiplier stays a multiplier.
For nonlinear operations such as absolute value, the result can still
depend on grouping. This does not integrate each sample separately.

Combined outputs use the same estimated VA for ``.va`` and the denominator
of ``.pf``. For each input, ``.var`` estimates reactive magnitude from the
group's average VA and signed watts. ``.varh`` uses the corresponding VAh
and Wh totals. Neither records reactive direction. Import and export can
cancel in watts but not VA, so even a unity power factor load that reverses
direction can give a nonzero estimate over the group.

``begin=<time specifier>`` and ``end=<time specifier>``
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Required. ``end`` must be greater than ``begin``. See `Time specifiers`_.

``group={auto|all|<n>{s|m|h|d|w|M|y}}``
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Optional. Controls how log records (5-second Current Log, 60-second History
Log) are grouped into rows:

* ``auto`` (default). Chooses a fixed interval yielding roughly 360 rows
  (``resolution=low``) or 720 rows (``resolution=high``). If the range
  starts before the Current Log, the interval is at least one minute.
* ``all``. Treats the whole range as one group (average for instantaneous
  units, total for ``wh`` and ``varh``).
* ``<n>{s|m|h|d|w|M|y}``. Explicit interval such as ``10s``, ``5m``, ``1h``,
  or ``1M`` (``m`` is minutes, ``M`` is months). The smallest valid group is
  5 seconds; ``group=1s`` through ``group=4s`` return HTTP 400.
  Day, week, month and year boundaries use local midnight. If a clock
  change skips midnight, the boundary is the first valid time that day.

``format={json|csv}``
^^^^^^^^^^^^^^^^^^^^^

Optional. Default is ``json``. With ``header=no``, JSON returns a bare array of
rows; with ``header=yes``, JSON returns an object containing ``range``,
``labels``, and ``data``.

``header={no|yes}``
^^^^^^^^^^^^^^^^^^^

Optional. Default is ``no``. Adds a column header row for CSV, or ``labels``
and ``range`` (10-digit Unix timestamps) for JSON.

``coverage=yes``
^^^^^^^^^^^^^^^^

Optional. Only JSON with ``group=all&header=yes&coverage=yes`` adds
``measuredSeconds`` alongside ``data``. This is the difference between the
same two logged hour counters used for the total, rounded to seconds. A new
log counts no time before its first record. Zero means the counter did not
advance. An empty range, time-only selection, rounded History boundary or
invalid duration gives ``null``. Older firmware omits the field.

If History ends before Current starts, a total beginning in that gap
counts from Current's first record, even if an integrator has earlier
readings. The time column still shows the requested start. For example,
if Current starts at noon and the meter logs the next hour, a request
from midnight to 1 pm reports 3,600 measured seconds.

A total spanning both logs requires the same logged hours and running
totals on both sides of the gap. If they
differ, both the values and coverage are ``null``, even with ``missing=zero``.
A total starting before the last History record and ending inside the gap
returns ``null`` for both the values and coverage.

Compare it with ``range[1] - range[0]`` in UTC, not a fixed day length.
A restart or forward clock step can leave less logged time. A delayed write
can catch up, and a clock setback can leave more. The counter is shared:
it cannot identify an input fault or tell when a gap occurred. An integrator
has its own log, which can start later. Do not scale the energy to fill the
range.

``missing={null|skip|zero}``
^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Optional. Controls how empty groups (periods with no recorded data, including
future ranges) are represented: ``null`` (default), ``zero``, or ``skip``
(omits the row). A group shorter than a minute is empty if either endpoint
had to be rounded down to a minute in the History Log.

A group wholly within the gap between History and Current is empty. If
one endpoint is inside the gap and the other extends into logged time,
the row stays in the result with ``null`` values, even with ``missing=zero``
or ``missing=skip``. The exception is a ``group=all`` total starting in the
gap, as described above.

Unreadable SD sectors never produce fabricated zeros, even with
``missing=zero``. A failed log boundary invalidates both adjacent groups and
emits ``null``. Three consecutive bad groups abort the stream without a final
HTTP chunk so clients reject truncated output. Non-finite script results also
emit ``null``.

``resolution={low|high}``
^^^^^^^^^^^^^^^^^^^^^^^^^

Optional. Selects target row count when ``group=auto`` (default ``low``).

``limit={<n>|none}``
^^^^^^^^^^^^^^^^^^^^

Optional. Caps output rows (default 1,000). Queries block sampling while
running, so start with short ranges.

If the row limit is reached, output stops cleanly on a row boundary and appends
``"limit":<UTCtime>`` (JSON with ``header=yes``) or
``Limit exceeded at <UTCtime>`` (CSV).

Streaming deadlines and 10-second budget
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

The 10 seconds cover setup, log reads and writes to the client, even with
``limit=none``. The meter reserves 200 ms for the first and final frames.
If setup takes 9.8 seconds or more, it returns HTTP 503 with ``Retry-After``
before starting the stream. Wait that many seconds, then try a smaller range
or a coarser ``group``. Once streaming starts, the meter stops adding rows
early to leave time for a continuation marker.
The timestamp is the next group's start: pass it as ``begin``. JSON with
``header=yes`` includes ``"limit":<UTCtime>`` and ``"timeout":true``, and CSV
appends ``Limit exceeded at <UTCtime> (time limit)``. Headerless JSON has no
continuation field and aborts incomplete; use ``header=yes`` or CSV for long
queries.

Streaming writes also enforce a 3-second per-chunk stall timeout (reset on
every completed write). If a write fails or the total budget expires before
completion, the connection closes without a final HTTP/1.1 chunk. Discard
that response, even if the last CSV line looks complete. Retry a shorter range.

Use HTTP/1.1 and a client that checks chunk framing for CSV exports. In
HTTP/1.0 a streaming query has no Content-Length or final chunk. A normal
close and a hard timeout can look identical, even at a row boundary. A 200
status or the absence of a continuation line does not prove completeness.
If you must use HTTP/1.0, request a short fixed range and verify the expected
timestamps and row count independently. Discard any unverified result.

Time specifiers
---------------

Three formats are accepted:

* **Unix time.** 10-digit seconds or 13-digit milliseconds since 1970-01-01
  UTC, rounded to a multiple of 5 seconds.
* **ISO time.** ``YYYY[-MM[-DD[Thh[:mm[:ss[Z]]]]]]`` (4-digit year required;
  trailing ``Z`` selects UTC instead of local time). Examples: ``2026-01-01``
  and ``2026-04-15T11:42:15``.
* **Relative time.** Base plus optional ``{+|-}[n]{y|M|w|d|h|m|s}`` offsets.
  Date bases start at ``00:00:00`` local time (``y`` Jan 1, ``M`` first of
  month, ``w`` Sunday of current week, ``d`` current day). Time bases are
  ``h`` (start of hour), ``m`` (start of minute), and ``s`` (current 5-second
  boundary).

Common relative ranges:

.. list-table:: Relative range examples
   :header-rows: 1

   * - ``begin``
     - ``end``
     - Period
   * - ``d-1d``
     - ``d``
     - Yesterday
   * - ``M-1M``
     - ``M``
     - Last month
   * - ``d``
     - ``s``
     - Today to date
   * - ``s-12h``
     - ``s``
     - Last 12 hours
   * - ``w-1w+2d``
     - ``w-1w+3d``
     - Tuesday of last week
   * - ``y``
     - ``s``
     - Year to date

Responses
---------

* **200 OK.** Query succeeded and streamed in JSON or CSV.
* **400 Bad Request.** Invalid parameter or syntax; body is
  ``{"error":"..."}``.
* **503 Service Unavailable.** Returned with ``Retry-After`` when free heap or
  largest free block is below the admission limit, per-IP rate limits trigger,
  setup times out, the unit is in safe mode tier 1, or configuration, clock,
  log, or requested endpoints cannot be read (including a stalled log).

Example CSV query and response::

    /query?select=[time.iso,Heat_Pump,misc]&begin=d-1d&end=d&group=h&format=csv&header=yes

    Time, Heat_Pump, misc
    2026-10-16T00:00:00, 333, 125.5
    2026-10-16T01:00:00, 332.2, 121.4

Example JSON query and response::

    /query?select=[time.iso,Heat_Pump,misc]&begin=d-1d&end=d&group=h&format=json&header=yes

    {"range":[1792123200,1792209600],
    "labels":["Time","Heat_Pump","misc"],
    "data":[["2026-10-16T00:00:00",333,125.5],
    ["2026-10-16T01:00:00",332.2,121.4]]}
