=========================
HTTP API for integrations
=========================

This page is for people connecting other software to IoTaWatt Reimagined: Home Assistant, Node-RED,
Telegraf, scripts. It describes what the firmware promises to keep stable.

-----------------------------
Data plane and control plane
-----------------------------

The device's HTTP server has two kinds of endpoints:

**Data plane**: read-only access to the measurements and to the device's status. This is the API for
integrations, and the endpoints below are the complete list. They never return the configuration,
passwords, API keys or files.

**Control plane**: everything the web interface uses to configure and manage the device (the
configuration file, the file manager, passwords, commands, firmware updates). These endpoints are not
an integration API: they can change without notice. Use the web interface.

The two planes follow the device's two logins:

* **user**: the data plane. Give integrations a user login.
* **admin**: both planes.

Logins use HTTP Digest authentication (``qop=auth``). With no admin password set, there is no login
at all and both planes are open to anyone on the network; setting an admin password (Setup,
Passwords) is strongly recommended, and a separate user password for integrations keeps the admin
password out of them.

----------------------
Data plane endpoints
----------------------

All are ``GET`` requests. Responses are JSON unless stated otherwise.

/status
.......

Current state. Each section is included when its parameter is present (any value, e.g.
``/status?inputs&outputs`` or ``/status?wifi=yes``):

``stats``
    ``version`` (firmware, e.g. ``01_00_00``), ``product`` (``IoTaWatt Reimagined``), ``starttime``,
    ``currenttime``, ``runseconds``, ``stack`` (free memory, bytes), ``frequency`` (Hz),
    ``cyclerate``, ``chanrate``, ``lowbat`` (RTC battery low), ``wifi_restarts`` (radio restart attempts since boot).
``inputs``
    An array of the active inputs: per input ``channel``; for a voltage input ``Vrms``, ``Hz`` and
    ``phase``; for a power input ``Watts`` (a string, whole watts), ``Pf``, ``phase``, ``lastphase``,
    and ``reversed`` when its CT is reversed.
``outputs``
    An array: per output ``name``, ``units``, ``value``.
``wifi``
    ``connecttime``, ``SSID``, ``IP``, ``setupIP`` (hotspot address for this LAN), ``channel``, ``RSSI``, ``mac``.
``datalogs``
    An array: per log (``Current``, ``History``, integrators) ``id``, ``firstkey``, ``lastkey``
    (UNIX times), ``size`` (bytes), ``interval`` (seconds).
``uploaders``
    An array: per uploader ``id``, ``status`` (``running`` or ``stopped``), ``lastpost`` (UNIX time),
    and ``message`` when there is one.
``device``
    ``name``, ``timediff`` (minutes from UTC), ``allowdst``, ``update``.
``passwords``
    Whether ``admin`` and ``user`` passwords are set, and ``localAccess``: flags only.

/query
......

Historical data from the data logs, as a table in JSON or CSV. The parameters are described in
:doc:`query` (``show=series`` lists what can be selected; ``select`` returns values). In this firmware
a query is ended after 60 seconds, so it can't stall the device: the response then ends early with
``"limit":<time>`` and ``"timeout":true`` (JSON with ``header=yes``) or with
``Limit exceeded at <time> (time limit)`` (CSV), and the client continues from that time. A JSON
query without a header can't carry that marker, so it is cut off instead (the client sees an error).
A query selects at most 64 series (``select``, time included); more are refused with ``400``
(``Too many columns selected``). ``group`` is at least 5 seconds (``10s``, ``1m``, ...): ``group=1s`` … ``group=4s`` are refused with
``400``, as ``group=3`` always was. They used to answer ``200`` with one row and an unterminated
array.

/feed/list.json and /feed/data.json
...................................

The Emoncms-compatible interface (used by Emoncms-style graph apps). ``list.json`` returns the feeds:
per input or output ``id`` (``IV``, ``IP`` or ``IE`` plus the name: voltage, power, energy), ``tag``,
``name``. ``data.json?id=<id>[,<id>...]&start=<ms>&end=<ms>&interval=<s>`` (or ``mode=daily|weekly|monthly|yearly``) returns one array per interval, from ``start``, with a value per id in the order
asked (at most 64 ids; the rows carry no time). Times outside the
data log (before its start, or past its last entry, such as the last point of a range ending now) give
``null``: the original firmware repeated the last value there. A request with neither ``interval`` nor a
recognised ``mode`` is refused (400): the original firmware reused the previous request's interval.
``start`` and ``end`` are read as unsigned, so times after 2038 work.

Both endpoints use the heavy request limit. The feed list streams as a JSON array.
For data, request at most 64 ids (2048 bytes in the decoded ``id`` argument), 2001 rows
including the start, and 8192 values (rows times ids). Split larger requests into smaller
windows or select fewer ids. Oversized requests return ``400``. If the device cuts off a
long response, discard the partial result and retry a shorter range.

-----------------
Errors and limits
-----------------

``400``
    A bad request; ``/query`` answers ``{"error":"..."}``.
``401``
    A login is needed (Digest challenge in ``WWW-Authenticate``). The login is normally checked as
    soon as the request's headers arrive, before its body is read: a request that carries a body and has
    no valid login gets its ``401`` at once, and the connection is closed. (If a client's headers arrive
    in more than one packet, the check happens after the body, as in the original firmware.)
``413``
    A request body too large to hold in memory (file uploads aside): over 1 KB on data plane paths
    (none of them takes a body) or about 24 KB on the others, or sent with
    ``Transfer-Encoding: chunked``. Refused before the body is read, and the connection is closed.
``503``
    Busy: the device is low on memory, or this caller sent data requests faster than it can serve
    them. Wait for the ``Retry-After`` seconds and repeat. Each caller (IP address) may send 10 heavy
    requests (``/status``, ``/query``, ``/feed/*``) back to back, then one more every
    0.4 seconds; other callers aren't affected. Only a request whose login succeeded counts: a Digest
    challenge (``401``) is free.

-------------
Compatibility
-------------

The data plane stays compatible: fields are added, never renamed or removed, and these endpoints keep
their parameters. The firmware's host tests pin the requests Home Assistant makes (``/status?wifi``,
``/status?inputs&outputs``, and its ``/query`` forms). If an integration of yours depends on something
not listed here, open an issue so it can be added and kept.
