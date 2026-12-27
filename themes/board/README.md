# Board 0.2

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

This preview doesn't change firmware defaults. Setup changes the device, the
inputs, the virtual outputs, the integrators and the uploads. Tools has the
messages, Wi-Fi, backup, files, firmware and restart. Themes are in Recovery.
The browser handles login; close it to
end a Digest login.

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
- `ctx.changed()` tells Board that this page changed the configuration. Board
  then reads names, phases and wiring again and starts a new history. The next
  `ctx.reader()` waits for that.

A module can also export `forget()`. Board calls it when the meter refuses the
login. Drop what only an admin may see.

Board mounts a page once the first reading arrives. It does not mount it again
when only the part below its name changes, for example from `#/setup/inputs` to
`#/setup/outputs`, or when the configuration changes. Listen for `hashchange`
yourself and remove the listener in the cleanup function. `boardconfig` on
`window` reports other names, units, formulas or calibration: call `ctx.reader()`
again if they matter to the page. `version` in the frame changes with them, with
the meter and with the start of its log. The cleanup function
runs when the reader opens another page or loses access. Live polling slows to
30 seconds while a page is mounted.

A module can `import css from './name.css'` to get the text of a style sheet
that ships inside its own file.

## Setup

`#/setup/device`, `#/setup/inputs`, `#/setup/outputs`,
`#/setup/integrators` and `#/setup/uploaders` are the
[shared Setup pages](../_kit/README.md#change-a-configuration) with Board's
style sheet. Changes collect until you choose **Review and save**, which lists
them with what happens to the sensors in Home Assistant. A viewer sees readings
and no save button. `#/setup/passwords` changes the logins and who may read, at
once and not with the draft. A voltage input has **Calibrate**, which compares
the meter with a voltmeter. `#/setup/inputs/burden` shows each burden resistor
and marks assumed values. Change them in the built-in UI under **Burden
resistors** until the meter supports one upload for both files
([#221](https://github.com/gcs8/IoTaWatt/issues/221)).
On a blank card Setup offers to start the first configuration. After a new device
name it shows the new address and offers a restart. The price of electricity is on the
Device page. A price with periods is shown as set elsewhere and kept.

## Tools

`#/tools/messages`, `#/tools/wifi`, `#/tools/backup`, `#/tools/files`,
`#/tools/update` and `#/tools/restart` are the
[shared Tools pages](../_kit/README.md#messages-wi-fi-backup-files-firmware-and-restart). They are
only for admins. A viewer sees a login button, and nothing is asked of the meter.

- **Messages** shows the last 10,000 bytes, newest first, and loads older ones on
  request. The search covers what is loaded.
- **Wi-Fi** tries a new network for a minute. If that fails the meter goes back by
  itself, and the page says so. If the meter gets another address the page can't
  follow. It then says where to look.
- **Backup** downloads the configuration, with the passwords of upload services in
  it. Restore shows what the file would change and saves with the conflict check
  and the copy on the card that Setup uses.
- **Restart** waits until the meter is back.

To try the Wi-Fi page in the preview, any password of eight characters works except
`wrong-password`. `Basement` is out of range, and on `Attic` the meter gets another
address. Leave out `--fast` for real waiting times.

## Status

The line above the board names problems and stays empty otherwise. Status says
what each means and what to do, and lists hints that are no problem below. The
network name and addresses appear for an admin only. The meter's statistics are
read again every five minutes. A clamp may be reversed if it reads
negative with 60 W or more for two minutes without a break. Smaller loads give
no warning. Dates are in the meter's time zone.

## Dashboard

- A pad shows the live reading, today's net energy and a small graph of the
  last twelve hours on its own scale, with the highest and lowest value beside
  it. A dotted line is an idle circuit, one that stayed under 10 W and varied by less than 5 W.
  Focus a pad to inspect its wiring. Select it to open its graph. Click Table
  for a compact alternative.
- Arrows on the traces show the direction of flow. The grid and solar inputs
  feed the chip, circuits draw from it, and a negative reading turns either
  around. **Flow** starts or stops the motion. It is off at first for people
  who ask their system for less motion.
- Cost appears if the configuration has a flat rate in
  [`ui.tariff`](../../Docs/themes.rst). Energy is net: a day that exports as much
  as it imports costs nothing here, which may not match your bill.
- If a configured role does not match an input on older firmware, no total can
  be trusted. Board then sums all CTs and says that the roles are unknown.
- With admin access the dashboard also shows sensor models and what feeds each
  output. The configuration is not stored in browser preferences.

## Graphs

Choose up to twelve series and a period. Drag across the chart to zoom. With the
chart focused, the arrow keys read values, Shift with an arrow moves the period,
and + and - zoom. Each axis holds one unit. The first series on a phase has the
colour that the phase has on the board. The address always describes the
view, so copy it to share or bookmark the graph. CSV contains the rows on screen.
Lowest, highest and average refer to the averages drawn, so a shorter period
shows higher peaks. Net energy comes from the meter's own totals. Power and energy series can be
stacked, voltages and frequencies cannot.

## What Board asks of the meter

The meter does not sample while it answers. Row counts below are for 11 CTs and
one VT, measured against the preview server. Time is computed from 1.6 ms per
row on the bench, not measured on a device with this many columns.

| | History requests | Rows | Reply | Meter time |
|---|---|---|---|---|
| Open the dashboard | 3 totals, 2 of rows | 3 + 288 | 16 KB | about 0.5 s, at most 0.25 s at once |
| Each hour open | 28 totals, 8 of rows | 28 + 32 | 5 KB | about 0.1 s |
| Graph of one day, one series | 1 total, 2 of rows | 1 + 288 | 9 KB | about 0.5 s |
| Graph of one year, one series | 1 total, 3 of rows, 1 for the date | 1 + 366 | 12 KB | about 0.6 s |
| Nine circuits, one day | 2 totals, 4 of rows | 2 + 576 | 25 KB | about 1 s |

Live polling comes on top: `/status?inputs&outputs` every 5 seconds, about
1.3 KB each. Once a minute the list of names follows, and every 30 seconds the state of the
uploads. It slows to 30 seconds while another page is open. The small
graphs use five minute averages. Ten minutes would need half the rows, but a
kettle that runs for four minutes would lose more than half its height.
