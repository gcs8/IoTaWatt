# Steadfast themes

A theme is a folder of static files. The firmware serves them. Your browser
runs them and talks to the Theme API. This tree is for development. It does
not change the UI on a device.

Start with the [zero-build example](_template/README.md), read the
[author contract](../Docs/themes.rst), or browse the
[offline scenarios](_fixtures/SCHEMA.md). From the repository root:

```sh
python3 tools/theme-dev/serve.py themes/_template --scenario mains-72
python3 tools/theme-dev/check.py
```

Use Python 3.12. The preview listens only on loopback and uses local files
unless you explicitly pass `--device`. `/?ui=classic` opens the built-in UI from
`SD/` on the same simulated meter. The Python-only static check accepts
licence URLs in leading JS comments. For mid-file comments and the full gate
tests, install the locked tools below. CI uses Acorn to distinguish comments
from strings, templates and regular expressions without executing the code.

[Board](board/README.md) is a preview with graphs and setup, and the planned default.
[Instrument](instrument/README.md) is a read-only preview, built around a
channel table. Loadcenter, Home and Classic will also be SD themes. Classic is
optional. [Recovery](../recovery) and the optional client module live in flash.
A small read-only `Basic` view will too.

## Reproduce theme CI

Use Node 22 and Python 3.12. CI uses the checked-in npm lock, disables
install scripts and verifies the Chromium headless shell archive before
unpacking it. For Linux x64 use the download and checksum in
[themes.yml](../.github/workflows/themes.yml), then run from the repo root:

```sh
npm ci --prefix tools --ignore-scripts --engine-strict
/usr/bin/python3 -B tools/theme-dev/package.py
CHROMIUM_PATH=/path/to/chrome-headless-shell node tools/theme-dev/smoke.mjs
```

- **C2:** Use Ubuntu 24.04's system CPython 3.12.3 on Linux with runtime
  zlib 1.3. `package.py` prints and enforces this compressor for both direct
  builds and CI. Fixed timestamps alone do not stabilize the gzip header or
  deflate bytes across versions. To change the pin, review the new archive
  hashes and rebuild all official `dist/` trees together.
  The check builds each zip twice in separate processes. To keep
  one, pass the theme and a new output filename, e.g. `themes/_template starter.zip`.
  The manifest lists the stored gzip sizes and hashes. Official themes use
  `src/app.js` bundled with esbuild, plus static assets from `public/`.
  Code reached through `import('./page.js')` becomes a file of its own, and
  modules that both need go into a shared one. Both get a hash in their name.
  Unpack their zip into a clean `dist/` and commit that directory. CI checks
  every output byte, not just paths Git already tracks.
- **C6:** The smoke test opens each declared route at two viewport sizes in
  light and dark modes, against eight loopback scenarios. Signal completion
  with `window.sf?.ready?.()` after rendering. Keep a visible `/recovery`
  link. Set `THEME_SCREENSHOTS` to a directory outside the source tree to
  save PNGs. Matching filenames under the theme's `screenshots/` are compared
  for information only.
- **C7:** Every setup theme must exercise the input rename and unchanged
  output save. The starter uses its raw JSON editor for both. Add an editor
  adapter in `smoke.mjs` when introducing different controls. Themes with the
  shared Setup pages use `setupTrip`, which also covers a conflicting save, a
  lost answer and a viewer. Run it alone with `node tools/theme-dev/smoke.mjs
  setup board`. The server records mock writes in a temporary directory, never
  on a device.
- **C8(a):** In a clean Python environment, install the firmware CI tools
  with `python3 -m pip install --only-binary=:all: --require-hashes -r Firmware/requirements-ci.txt`.
  In a fresh PlatformIO home, run
  `pio pkg install -g -p platformio/native@1.2.1 -t platformio/tool-scons@4.41101.0`
  and verify the archive digests as in CI.
  Run `make -C tools/theme-dev contract`. See [fixture notes](_fixtures/SCHEMA.md)
  for handling API changes. This job does not depend on the firmware workflow.
- **Tools:** `node tools/theme-dev/smoke.mjs tools` runs only Board's Tools pages.
- **C9:** `recovery.mjs` opens the joined Recovery page over a missing card,
  a corrupt theme, broken `sdwebui` files and safe mode, then drives login,
  config, theme packages, files and the client module. Run it alone with
  `node tools/theme-dev/smoke.mjs recovery`, or one part of it by adding its name,
  such as `firmware`.
