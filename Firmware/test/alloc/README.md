# Host allocation tests

From `Firmware`, run `pio test -e native -f 'alloc/*'`. Build `core3` first
for the 30 KiB arena. Without the ESP8266 SDK only the arena case is ignored.
CI sets `IOTA_CORE_TEST=1`, making the pinned 3.1.2 sources mandatory.
The allocator is MIT licensed (Ralph Hempel, see [notices](../../../THIRD-PARTY-NOTICES.md#umm_malloc)).

Put a Unity program under `test/alloc/test_<name>/` and include `host_alloc.h`.
PlatformIO compiles the common parent sources only for these suites. GNU ld
wraps C malloc/realloc/free calls from linked objects, not shared-library
internals. The C++ overrides cover ordinary scalar and array new, including
nothrow. Avoid other allocator overrides in the same program.

* `Alloc::Counter service; auto next = service.dispatch(sb);` measures a
  `serviceBlock` by reference. Use a separate counter per service. Check
  `service.last` on **every** steady dispatch, not just net heap change.
  `total`, `failures` and `panics` accumulate. Warm up test doubles first:
  their strings, SD pages and recording vectors also use the host heap.
* `Alloc::Scope scope(counter, k, limit);` fails attempt `k` once (1-based;
  0 disables it) and every request strictly above `limit` (default unlimited).
  Free and zero-size calls are not attempts. For a throwing-new failure the
  hook records `panicBytes` and throws `Alloc::Panic` ("OOM") instead of
  returning null. Catch it outside the scope. This models a reset boundary,
  not firmware exception recovery. Use one scope at a time, single-threaded;
  make Unity assertions after scope exit because failures use longjmp.
* With `IOTA_TEST_UMM`, `Alloc::Arena heap;` routes each allocation through
  real UMM, independently of counting. Pass `heap.freeBytes()` and
  `heap.maxBlock()` to the policy under test; `heap.fragmentation()` reports
  the core metric. The ESP shim's manual knobs are separate. UMM determines
  placement, resizing, failure and coalescing; ASan owns a matching, aligned
  host payload. Host object sizes can differ from Xtensa. Free all outstanding
  reservations before starting another arena (even if the scope has ended).

`test_transport` builds the vendored uploader transport (`lib/ESPAsyncTCP`,
`lib/asyncHTTPrequest`, see `lib/PATCHES.md`) and the PVOutput, Emoncms and
InfluxDB 1 and 2 uploaders over a fake raw lwIP in `test_transport/fake/`: heap
PCBs and pbufs, `tcp_abort()`
calling the error callback, deferred frees inside callbacks, and DNS answered
when the test says. `scripts/alloc_test.py` adds the include paths.
