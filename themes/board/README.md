# Board 0.1

Run `python3 tools/theme-dev/serve.py themes/board --scenario mains-72`
from the repository root. No build required. See `../_kit/README.md` for
updating the shared source. Only the Board folder is needed on SD.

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
