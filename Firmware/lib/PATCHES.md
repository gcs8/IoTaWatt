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

Each change carries a `STEADFAST P0-6` comment at the changed lines.

_None yet (import only)._
