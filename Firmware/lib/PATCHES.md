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
| A5 | `_onData()`: a response may hold at most `HTTP_DEFAULT_RX_LIMIT` (4096) bytes unread: its parsed headers, the body the caller hasn't read, and chunked data not yet unframed (`_rxHeld()`). `setRxLimit()` changes it per request; with no argument it restores the default. Past it: `HTTPCODE_TOO_LESS_RAM`, close at once (lwIP resets the unread connection), done. A reply that already finished keeps its code. A caller that reads from `onData()` can therefore stream a longer body (Emoncms, below); one that doesn't is bounded as before. | F-H10: every byte was buffered inside the lwIP callback before the caller could apply a limit; a 64 KiB page ended in the core's OOM panic. Sizes: see *Reply sizes* below. | `test_error_body_is_capped` (64 KiB page, 30 KiB UMM arena), `test_rx_limit_boundary_and_override`, `test_emoncms_resumes_from_a_large_node` |
| A6 | Match `Connection: close` (was `disconnect`, which no server sends) and close at once, once a body with a length (or chunked) is complete. | The connection a server was closing could be reused by the next request. | `test_chunked_body_and_connection_close` |
| A11 | `_collectHeaders()`, `_onData()`: a response with neither `Content-Length` nor chunked encoding is close-delimited (RFC 9112 6.3): done on the server's FIN (`_onDisconnect`), under the same limit and the uploaders' deadline. 1xx, 204 and 304 have no body and are done at once. A reset before the FIN is an error, as before. | `_contentLength` defaulted to 0, so such a reply was done on its header packet: an empty 200, the rest refused. Behind an HTTP/1.0 proxy InfluxDB 1's query came back empty and the uploader skipped its backlog. | `test_close_delimited_body`, `test_influx1_close_delimited_query` |
| A12 | `_processChunks()`: a chunked body is complete only after the zero-size chunk and the blank line that ends it (trailer fields are skipped); `_onDisconnect()` reports a FIN before that as `HTTPCODE_CONNECTION_LOST`. A size line that isn't hex is `HTTPCODE_ENCODING`. | The disconnect check compared bytes only with the chunk sizes seen so far, so a FIN after any whole chunk passed as a complete 200; `strtol` read a non-hex size as 0, the last chunk. A keep-alive connection could be reused before its terminator was read. | `test_chunked_framing` |
| A7 | `delete[]` for the `new[]` send buffer. | Mismatched delete. | all sending tests (ASan) |
| A8 | `abort()`: finish the request in any state; detach a client still resolving; `HTTPCODE_TIMEOUT` if nothing else reported. | The uploaders' deadline (`IotaWatt/uploaders/httpDeadline.h`) uses it. `abort()` did nothing during a lookup. | `test_reopen_during_lookup`, `test_pvoutput_deadline_releases_token` |
| A9 | `_processChunks()`: skip the CRLF that ends a chunk's data. | It was read as a chunk size of 0, so a multi-chunk reply ended after its first chunk. | `test_chunked_body_and_connection_close` |
| A10 | `responseText()`: no `abort()` through a null client. | After A6 a closed connection has no client. | (guard) |
| X1 | `xbuf::addSeg()`: size the segment header with `sizeof(xseg)`. | Identical on the ESP8266 (17 words); the 64-bit host tests overflowed by 4 bytes. | every test (ASan) |

Uploader-side changes (first-party, in `IotaWatt/uploaders/`) are in the same PR: an absolute
60 s deadline per transaction in `Uploader` and `PVoutput_uploader` that aborts the request and
releases the HTTP token, PVOutput's 10 ms wait poll, its checked `send()` and `nothrow` reply copy.
`Uploader::handle_HTTPpost_s()` restores the default limit and removes any `onData()` reader before
every request (the request object is reused for queries and writes). Emoncms reads its query reply as
it arrives (`emoncmsResume.h`); InfluxDB 2's query returns one row; PVOutput holds `_HTTPtoken` only
while it owns the token and gives it back if deleted while waiting.

### Reply sizes

The limit is on unread bytes, so it has to cover the largest reply a protocol reads whole, headers
included. Sizes from the protocols' documentation and source, and from a local InfluxDB 2.7.11; no
live servers of the users'.

| Reply | Largest | Handling |
|---|---|---|
| Emoncms `/input/get?node=` (resume) | No bound: [every input on the node](https://github.com/emoncms/emoncms/blob/652b685bdffab1e4098d0dd898bf0b5c4b921276/Modules/input/input_controller.php#L189-L203), with description and process list; 60 plain inputs are 4.7 KB | Read from `onData()` as it arrives; it holds headers plus one segment (at most one TCP MSS, 1460 B). |
| Emoncms `/input/bulk` | `ok`, or a 44-character HMAC (encrypted) | default |
| InfluxDB 1 `/query` (`SELECT LAST`) | One series, one row: about 150 B plus the names | default |
| InfluxDB 2 `/api/v2/query` | One row, `_time` only: `last()`, then `group()`, `keep()`, `sort()`, `limit(n: 1)`. 46 B on 2.7.11 where the previous query returned 4,265 B (151 rows) for 150 tag values in one measurement. No names in the reply: it's split on every comma, and InfluxDB quotes a name that holds one | default |
| InfluxDB 1 and 2 writes | 204, or a short JSON error | default |
| PVOutput | `addbatchstatus` for 100 entries is 1,699 B ([API](https://pvoutput.org/help/api_specification.html#add-batch-status-service)); `getsystem`, `getstatus` under 200 B | default |
| Error pages, captive portals | Any | capped at the default |

**Not changed.** Everything else, including the 3 s inactivity timeout (it still needs a PCB) and the
throwing allocations inside the libraries: an allocation failure there is still the core's OOM panic.
P2-2 replaces both libraries.
