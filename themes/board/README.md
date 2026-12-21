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
