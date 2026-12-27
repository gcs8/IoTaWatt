# Host allocation tests

From `Firmware`, run `pio test -e native -f 'alloc/*'`. Build `core3` first
for the 30 KiB arena. The arena checks need the ESP8266 SDK.
CI sets `IOTA_CORE_TEST=1`, making the pinned 3.1.2 sources mandatory.
The allocator is MIT licensed (Ralph Hempel, see [notices](../../../THIRD-PARTY-NOTICES.md#umm_malloc)).

Put a Unity program under `test/alloc/test_<name>/` and include `host_alloc.h`.
PlatformIO compiles the common parent sources only for these suites. GNU ld
wraps `malloc`, `calloc`, `realloc`, `free` and `strdup` from linked objects.
Direct `posix_memalign`, `aligned_alloc` and libc-internal calls are outside
this model. Scalar and array new/delete cover nothrow, sized delete and
C++17 aligned forms. The registry checks C vs scalar vs array and alignment
before release or realloc, even outside a scope. Mismatches abort. The Linux
negative control runs in child processes. Payloads keep ASan red zones;
other suites retain their normal sanitizer/allocator setup. Do not combine
with a second allocator override.

* `Alloc::Counter service; auto next = service.dispatch(sb);` measures a
  `serviceBlock` by reference. Use a separate counter per service. Check
  `service.last` on **every** steady dispatch, not just net heap change.
  `total`, `failures` and `panics` accumulate. Warm up test doubles first:
  their strings, SD pages and recording vectors also use the host heap.
* `Alloc::Scope scope(counter, k, limit);` fails attempt `k` once (1-based;
  0 disables it) and every request strictly above `limit` (default unlimited).
  A nonzero shrink or same-size realloc counts but cannot be faulted. The
  Linux ASan payload size is the comparison point, not UMM block padding.
  Free and zero-size calls are not attempts. `realloc(p,0)` releases `p`.
  C and nothrow zero requests return null. Core 3.1.2 also returns null for
  throwing new at zero; C++ host code gets a non-null, deletable token,
  with no UMM charge. Do not use its nullness to infer device behavior.
* On a nonzero throwing-new failure the hook records `panicBytes` in the
  active counter, increments `Alloc::panicCount()` even without a scope,
  and throws `Alloc::Panic`, not `std::bad_alloc`. Catch it outside the scope.
  This models a reset, not firmware recovery. A catch-all can still intercept
  it: compare the tally before and after. Use one scope at a time, single-
  threaded; assert after scope exit because Unity failures use longjmp.
* With `IOTA_TEST_UMM`, `Alloc::Arena heap;` routes each allocation through
  real UMM, independently of counting. Pass `heap.freeBytes()` and
  `heap.maxBlock()` to the policy under test; `heap.fragmentation()` reports
  the core metric. The ESP shim's manual knobs are separate. UMM determines
  placement, resizing, failure and coalescing; ASan owns a matching, aligned
  host payload. Host object sizes can differ from Xtensa. Free all outstanding
  reservations before starting another arena (even if the scope has ended).
  Objects created before the arena do not occupy it unless grown inside it.
* The default starts **empty**, with 30,704 bytes free after sentinels. It
  does not reconstruct a booted device. `Alloc::Arena heap(Alloc::Arena::Occupied);`
  reserves two 2 KiB extents around a freed 8 KiB temporary: 26,608 bytes
  free, largest block 18,416. This synthetic profile approximates the running
  free-heap budget in `size_check.py`, not a captured allocation map. A
  20,000-byte request fails despite enough total space.

`test_transport` builds the vendored uploader transport (`lib/ESPAsyncTCP`,
`lib/asyncHTTPrequest`, see `lib/PATCHES.md`) and the PVOutput, Emoncms and
InfluxDB 1 and 2 uploaders over a fake raw lwIP in `test_transport/fake/`: heap
PCBs and pbufs, `tcp_abort()`
calling the error callback, deferred frees inside callbacks, and DNS answered
when the test says. `scripts/alloc_test.py` adds the include paths.
