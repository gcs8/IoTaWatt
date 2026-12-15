# ESP8266 bench image

For a spare 4 MiB ESP8266 with no peripherals. Do not sign, distribute or install on a meter. This image reports synthetic readings, not consumption. It disables SD mounting, **not** the usual SDK Wi-Fi, setup portal, settings or boot ledger. Disconnect storage. Treat the device as a normal network participant. CI compiles this environment in the existing job and uploads nothing. `pio run` still selects only `core3`.

From `Firmware`, run `pio run -e core3_bench` (80 MHz) or `pio run -e core3_bench_160` (160 MHz). Flash the selected environment's `firmware.bin` at address 0 in DIO mode with the board's approved flasher. Capture at 115200 baud and reset. Restore `core3` after testing. No command, test endpoint or change to the release configuration is needed.

## Reading a run

The report runs once per boot, before the service loop. Ignore unrelated boot lines. CSV format:

```text
BENCH_BEGIN,format_version,build_id,cpu_MHz
BENCH,operation,repetitions,total_cycles,min_free_heap,min_largest_block,max_fragmentation_percent,min_free_cont_stack,ok
CADENCE,Hz,accepted,interrupted,total_accepted_pairs,min_pairs,max_pairs
BENCH_END,row_count,failed_rows
```

`SIGNAL` reports the synthetic readings. `OUTPUT` gives byte counts for the last response of each stream. Reject interrupted reports, mismatched row counts, any `ok` other than 1 or nonzero `failed_rows`. Divide total cycles by repetitions for cycles/op, then by CPU MHz for microseconds/op. Compare repeated resets under the same network conditions. These are means, not worst-case latency guarantees.

- Each operation gets an untimed warmup, then unsigned cycle-counter deltas per call. Timing includes result checks, production yields and interrupts, but excludes the harness's serial output, fixture generation and memory walks. No empty-loop subtraction.
- Heap metrics (bytes except fragmentation) are sampled before and after warmup, at output boundaries during warmup and after each timed call. `getHeapStats` returns free bytes, largest block and fragmentation together. Shorter allocation peaks may be missed. The cont stack is repainted per row and its free watermark includes harness frames and between-call yields. Synthetic fixtures consume RAM too.
- `sampleCycle` replays a precomputed 640-pair, 60 Hz waveform with a phase lag, third harmonic, ADC bias and a half-sample offset. SPI wait time is absent. The ADC clock supplies the crossing interval, while the scheduler still gets the actual end time. Voltage and power rows include acquisition, reference and conversion through `samplePower`; do not add these rows together. After the report the normal loop samples 15 inputs and runs the web server and stat service. No SD-backed configuration, uploads or logging.
- `CADENCE` is separate from the 15 `BENCH` rows. Each rate gets 32 attempts. Divide total accepted pairs by accepted cycles. The real acquisition loop sees a wall-time waveform, not fixed samples/cycle. Its simulated FIFO takes 19 clocks at 2 MHz per conversion (9.5 us), overlapping loop work. Only at 160 MHz do production and this model enforce 12 us between conversion starts (24 us per pair). At 80 MHz, SPI and loop overhead determine the spacing. The model omits physical register access. Only prime/reference reads use 24 bits. Model overhead, interrupts and the 640-point lookup table affect results. This does not measure physical SPI, phase accuracy or metering accuracy. A missing rate, zero good cycles, unexpected fault or capacity violation invalidates the report.
- `log.write`, `log.readSerial` and `log.readKey` use the fixed 256-byte record layout and real IotaLog methods. A bounded RAM file substitutes for FAT, with preformat off. The 17-record fixture crosses a 4 KiB boundary. No SD latency, durable sync or recovery is measured.
- `status.inputs` measures `handleStatus` including device, stats, 15 inputs and HTTP framing. The null sink is active only during this boot test. `query.16x4` and `query.series` drain the production `CSVquery` JSON generator in 256-byte chunks without HTTP admission, framing or TCP. The former selects time, volts and two power columns for 16 intervals.
- `influx.point` formats one tagged field with substitutions and escaping. Digest rows process 1024 bytes of waveform samples with the settings CRC, config SHA-256 and OTA image hash (including stamp scan and CRC). Hashing is not signature verification or a flash operation.

For binary comparisons pin both `SOURCE_DATE_EPOCH` and the Git build ID, including its dirty marker. The firmware embeds both. Use clean builds and `cmp`, not just size comparisons.
