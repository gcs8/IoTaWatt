# Time-warp traces

From `Firmware/` on Linux, run `pio test -e native -f test_timewarp`.
The suite forks before each trace so `dataLog` starts cold without adding
reset hooks to firmware. A crash, sanitizer exit or 30-second timeout fails
the trace. By default, only the known outputs for #64 and #65 are ignored.
Any change to either signature fails CI, even a fix. Remove that gate in
the fixing PR and keep the strict assertions. Set `TIMEWARP_STRICT=1` to
run those assertions now. The 2036 rollover, lone-peer RTC trim and March
restart run unconditionally.

Include `timewarp.h` first after Unity. `Warp::isolated` starts both low
words ten minutes before wrap. `start(uptimeMs, millisNow, microsNow)`
changes the three origins. `advance(ms)` changes clocks only. `at(ms)`
runs one production `loop()` at an absolute uptime; repeat a timestamp
to dispatch another due service. `visitMs` is spent inside the sampler
before `setPower`. `step` injects trusted UTC. For acquisition tests,
feed PCF8523 register snapshots before reads, or schedule `timeSync` and
use `reply` with the service at the head of the queue. The build epoch
is overridable with `IOTAWATT_BUILD_UTC` (default 2026-12-12).

This is a cooperative-loop test. The fake ticker records arms but does not
fire interrupts. The ten-year trace takes one sample per half hour on a
one-hour Current ring. It tests deadlines, wrapping and cumulative totals,
not continuous operation through a scheduled reboot or an ADC benchmark.

## Compile-only firmware variant (also built in CI)

`pio run --project-conf test/timewarp.ini -e core3_timewarp` builds in a
separate workspace. Its project-only `IOTAWATT_TIME_WARP` header offsets
`millis()` and `micros()` by ten minutes so they wrap early. It leaves
`micros64()`, Ticker and framework compilation alone. Never put the header
in global `build_flags`, sign this image or distribute it as a release.
