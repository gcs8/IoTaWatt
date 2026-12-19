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

Use Python 3.12. The tools need no packages. The preview listens only on
loopback and uses local files unless you explicitly pass `--device`.

The planned default is Board. Instrument, Loadcenter, Home and Classic will
also be SD themes. Classic is optional. A small read-only `Basic` view and
Recovery will live in flash. None of those packages ships in this scaffold.
