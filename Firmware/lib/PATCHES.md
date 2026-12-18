# Vendored uploader transport

The uploaders (InfluxDB 1 and 2, Emoncms, PVOutput) send HTTP through two unmaintained libraries.
They are vendored here so the firmware rebuilds without the PlatformIO registry or GitHub, and so
the defects below can be fixed in place. Phase 2 (P2-2) replaces both with a small single-slot
client; until then, keep the changes here minimal.

| Directory | Upstream | Pinned as | License |
|---|---|---|---|
| `ESPAsyncTCP/` | registry `me-no-dev/ESPAsyncTCP@2.0.0` (repository `ESP32Async/ESPAsyncTCP`) | tree SHA-256 `8bffede8…` as installed by PlatformIO | LGPL-3.0 (`ESPAsyncTCP/LICENSE.txt`) |
| `asyncHTTPrequest/` | `https://github.com/boblemaire/asyncHTTPrequest` at `d47d6034a5a4112accaa60d1f74788646991a958` (1.2.2) | tree SHA-256 `e7a907d6…` | GPL-3.0 (`asyncHTTPrequest/LICENSE`; `library.json` says LGPL-3.0) |

**Import.** The files were copied unchanged from the PlatformIO installs that the previous
`dependencies.lock` verified (the tree hashes above): `src/`, the licence, `README.md`,
`library.json` and `library.properties`. Examples, CI files and ESPAsyncTCP's `ssl/` test key
were left out; nothing in them is built. The import commit is byte-identical to upstream, so
`git log -p -- Firmware/lib` shows every change since.

**Lock.** `dependencies.lock` records each directory's tree hash under `vendored`
(`scripts/lock_check.py`). Any change here fails the build until it is recorded:

    IOTAWATT_LOCK_UPDATE=1 pio run -e core3 -t envdump

**Warnings.** `scripts/device_check.py` maps `lib/ESPAsyncTCP/` and `lib/asyncHTTPrequest/` to
`vendor/…` like any other third-party library. Their warnings are listed in
`scripts/warnings.txt` for information but never fail CI; only `IotaWatt/` is gated.

**Host tests.** The `native` environment ignores both libraries (`lib_ignore`); the uploader suites
use a recording fake. `test/alloc/test_transport` compiles the real sources here against a fake
raw lwIP (`test/alloc/test_transport/fake/`).

## Patches

Each change carries a `STEADFAST P0-6` comment at the changed lines. Tests:
`test/alloc/test_transport` (real sources, fake lwIP, ESP8266 allocator arena) unless noted.
Findings are from `research/remediation-plan-20261218.md`.

### ESPAsyncTCP

| # | Change | Why | Test |
|---|---|---|---|
| E1 | `release()`: clear every callback and delete the client, or, while a DNS lookup still holds its pointer, let `_dns_found()` delete it when the lookup returns. `dnsOrphans()` counts clients waiting. | F-H8: an owner deleted during a lookup left a live client wired to freed memory; DNS then connected for it and called into it. | `test_lookup_answered_after_delete` |
| E2 | `_dns_found()`: a `connect()` that fails after the lookup (no free PCB, no route) is reported like a failed lookup (error, then disconnect). | F-H9: nothing reported it, there was no PCB to poll, and the request waited for ever holding the uploaders' only HTTP token. | `test_connect_failure_after_lookup_finishes_request` |
| E3 | `connect(IPAddress)`: free the PCB when `tcp_connect()` fails. | The CLOSED PCB leaked from lwIP's small pool. | same |
| E4 | `abort()`: clear `_pcb` and set the close error before `tcp_abort()`. | `tcp_abort()` runs the error callback, where an owner may delete the client; the members were written after it (heap-use-after-free, seen under ASan). | `test_abort_connected_request` |
| E5 | `connect(IPAddress)`: record the connecting PCB in `_pcb`. | It was only recorded on connect, so `close()`, `abort()` and the destructor missed a connection in SYN_SENT; lwIP later called back into a deleted client. | `test_lookup_answered_after_delete` |
| E6 | `connect(host)`: refuse while a PCB or a lookup exists. | One connection and one lookup per client; a second lookup would connect over the first. | (guard; E1, A2 make it unreachable from asyncHTTPrequest) |

### asyncHTTPrequest

| # | Change | Why | Test |
|---|---|---|---|
| A1 | Destructor: `_client->release()` instead of `close(true)`. | F-H8: `close(true)` does nothing without a PCB. | `test_lookup_answered_after_delete` |
| A2 | `_connect()`: release a client that isn't connected before reusing it. | A client still resolving or connecting belongs to an abandoned attempt; its answer must not reach the next one. Keep-alive reuse is unchanged. | `test_reopen_during_lookup`, `test_keep_alive_is_reused` |
| A3 | `_onError()`: finish the request when the client has no PCB. Keeps the error code (`-55` for a failed lookup). | F-H9: don't depend on a disconnect callback to follow. | `test_dns_failure_finishes_request` |
| A4 | `available()`: 0 when there is no response buffer. | A request finished without connecting dereferenced a null buffer (UBSan). | `test_dns_failure_finishes_request` |
| A5 | `_onData()`: at most `HTTP_DEFAULT_RX_LIMIT` (4096) bytes per response, headers included, `setRxLimit()` per protocol. Past it: `HTTPCODE_TOO_LESS_RAM`, close at once (lwIP resets the unread connection), done. A reply that already finished keeps its code. | F-H10: every byte was buffered inside the lwIP callback before the caller could apply a limit; a 64 KiB page ended in the core's OOM panic. Estimated from the request shapes, not measured against live servers: the largest expected reply is InfluxDB 2's batched last-time query, whose 768-byte filter covers about 15 measurements (roughly 1 KiB of CSV). | `test_error_body_is_capped` (64 KiB page, 30 KiB UMM arena), `test_rx_limit_boundary_and_override` |
| A6 | Match `Connection: close` (was `disconnect`, which no server sends) and close at once. | The connection a server was closing could be reused by the next request. | `test_chunked_body_and_connection_close` |
| A7 | `delete[]` for the `new[]` send buffer. | Mismatched delete. | all sending tests (ASan) |
| A8 | `abort()`: finish the request in any state; detach a client still resolving; `HTTPCODE_TIMEOUT` if nothing else reported. | The uploaders' deadline (`IotaWatt/uploaders/httpDeadline.h`) uses it. `abort()` did nothing during a lookup. | `test_reopen_during_lookup`, `test_pvoutput_deadline_releases_token` |
| A9 | `_processChunks()`: skip the CRLF that ends a chunk's data. | It was read as a chunk size of 0, so a multi-chunk reply ended after its first chunk. | `test_chunked_body_and_connection_close` |
| A10 | `responseText()`: no `abort()` through a null client. | After A6 a closed connection has no client. | (guard) |
| X1 | `xbuf::addSeg()`: size the segment header with `sizeof(xseg)`. | Identical on the ESP8266 (17 words); the 64-bit host tests overflowed by 4 bytes. | every test (ASan) |

Uploader-side changes (first-party, in `IotaWatt/uploaders/`) are in the same PR: an absolute
60 s deadline per transaction in `Uploader` and `PVoutput_uploader` that aborts the request and
releases the HTTP token, PVOutput's 10 ms wait poll, its checked `send()` and `nothrow` reply copy.

**Not changed.** Everything else, including the 3 s inactivity timeout (it still needs a PCB) and the
throwing allocations inside the libraries: an allocation failure there is still the core's OOM panic.
P2-2 replaces both libraries.
