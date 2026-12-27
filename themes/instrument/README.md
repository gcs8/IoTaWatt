# Instrument 0.1

An instrument panel for the meter: a warning bar that stays quiet until
something is wrong, a sortable channel table, phase balance and virtual outputs.
It only reads. Graphs, Setup and Tools link to the built-in UI for now.
Health shows how the uploads are doing, and the bar flags one that fails.

Run `python3 tools/theme-dev/serve.py themes/instrument --scenario mains-72`
from the repository root to preview the committed `dist/`. After editing `src/`,
`public/` or the [shared kit](../_kit/README.md), rebuild with
[the pinned tools](../README.md#reproduce-theme-ci):

```sh
/usr/bin/python3 -B tools/theme-dev/package.py themes/instrument instrument.zip
unzip -o instrument.zip -d themes/instrument/dist
```

## Behavior worth knowing

- Values never move rows. After a sort by power, **Sort again** appears once the
  order on screen no longer matches the readings.
- A total is withheld when any channel in it has no reading, and so is an output
  whose formula uses a faulted input. Imbalance and neutral follow the rules in
  `_kit/power.js`.
- The trends cover twelve hours in five-minute averages from the log, with live
  readings appended. Each row has its own scale, at least a tenth of the reading
  high, so noise stays small. **10 min** reads the last ten minutes, only while
  it is selected.
- `src/logs.js` follows the same rules as Board's: twelve hours once and then the
  newest every 15 minutes, today's energy every 5 and the month's every 15. One
  request at a time, only while the dashboard is visible, and at least a minute
  apart after a busy answer. Only an answer from the meter ends that backoff. A
  query the meter refuses (400) is not repeated.
- Energy belongs to a day of the meter's calendar. After midnight it is cleared
  until the log has been read again.
- Cached history belongs to one meter, configuration and log. A changed name,
  formula or calibration starts a new cache. So does a deleted log, once the
  next status read shows it.
- `/status?stats` is read on load, every 5 minutes and after a restart. Older
  firmware reports card, log and clock faults nowhere else.
- Warning limits: under 10 KB of free memory (the meter refuses requests under
  6 KB), -75 dBm or weaker, 60 seconds without a log record, and no network time
  10 minutes after a start. Of several clock faults only the worst is shown.

`node tools/theme-dev/test_instrument.mjs` checks the warnings, the status reads and the
energy sums. CI runs it.

## Adding a page

`src/app.js` maps the first part of the hash route to a view. A view exports
`mount(root, ctx)` and returns a cleanup function. `ctx` has `device`, `admin`,
`reader()` for the current frame and `navigate(hash)`, the same contract as
Board, plus `feed` for views of this theme. Give a view as
`() => import('./x.js')` to load it on first use. Live polling then slows to 30
seconds while it is open, so the page's own requests have the meter to
themselves. The dashboard loads `src/trends.js` the same way, after the first
readings are on screen. A view stays mounted while only the part below its name changes.
