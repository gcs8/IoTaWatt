# Board 0.1

Run `python3 tools/theme-dev/serve.py themes/board --scenario mains-72`
from the repository root to preview the committed `dist/`. Install only the
contents of `dist/` under `themes/board/` on SD.

After editing `src/`, `public/` or the [shared kit](../_kit/README.md), use
[the pinned tools](../README.md#reproduce-theme-ci) from the repository root:

```sh
/usr/bin/python3 -B tools/theme-dev/package.py themes/board board.zip
unzip -o board.zip -d themes/board/dist
```

Use a new archive name and remove obsolete files from `dist/` before committing.
C2 checks the entire committed directory against a fresh build.

This preview is read-only. It doesn't change firmware defaults. Graphs,
Setup and Tools point back to the built-in UI. Use Recovery on firmware
that provides it. The browser handles login; close it to end a Digest login.

## Pages

The part of the address after `#/` picks the page: `#/` is the dashboard, then
`#/graphs`, `#/setup/...` and `#/tools`. A page with its own code is one line in
[`src/views.js`](src/views.js):

```js
setup: () => import('./setup.js'),
```

The build writes that module to a separate file, which the browser loads when
the page is first opened. Modules it shares with the dashboard, such as the
request queue in `_kit/api.js`, stay shared. A page without a line shows a link
to the built-in UI. The module exports one function:

```js
export function mount(el, ctx) {
  // Fill el, which starts empty.
  return () => { /* Stop timers, requests and listeners outside el. */ };
}
```

- `ctx.device` is the result of `discover()`: `{info, live, admin, name}`.
- `ctx.reader()` resolves to the current frame, including `meta`. It asks the
  meter only if the last reading is more than five seconds old.
- `ctx.admin` is true if this browser may change settings.
- `ctx.navigate('#/graphs/3')` opens another page.

Board mounts a page once the first reading arrives. It does not mount it again
when only the part below its name changes, for example from `#/setup/inputs` to
`#/setup/outputs`, or when the configuration changes. Listen for `hashchange`
yourself and remove the listener in the cleanup function. The cleanup function
runs when the reader opens another page or loses access. Live polling slows to
30 seconds while a page is mounted.

A module can `import css from './name.css'` to get the text of a style sheet
that ships inside its own file.

## Dashboard

- Click Table for a compact alternative. Focus a pad to inspect its wiring.
  With admin access the dashboard can also show the sensor model and output
  feeders. The configuration is not stored in browser preferences.
- Trends start from actual readings. The ten-minute snapshot is the first
  CT, not a whole-house total. Use **Read today and month** for a snapshot
  from the meter logs. Reload for a new legacy configuration or health
  snapshot. No billing rate or cost is assumed.
- The preview server only replays recorded queries. Period energy and
  uploader status can show as unavailable. No SD means the dispatcher
  serves Recovery instead of Board.
