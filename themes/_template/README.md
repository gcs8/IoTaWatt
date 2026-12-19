# Make your own theme

1. From the repository root, run `cp -R themes/_template themes/workshop`.
   Set `id` to `workshop` in `theme.json`. Change the name, author, description
   and SPDX licence. The original `_template` is the one folder whose id
   differs from its directory name.
2. Run `python3 tools/theme-dev/serve.py themes/workshop --scenario mains-72`.
   Open the printed loopback address. Edit the files and reload. Try
   `legacy-fw`, `locked`, `single`, `three-direct` and `three-wye` too.
3. Keep `complete` false while adding pages. This example has live readings,
   one short history query, phase setup and a raw editor. It lacks the full
   dashboard, status, advanced graphs, output and uploader editors, other
   setup forms, maintenance tools and peer rollup. Keep the Recovery link
   in the HTML even if your script fails to start.
4. Run `python3 tools/theme-dev/check.py themes/workshop`, then run it
   without arguments for the whole tree. These are the static CI checks.
5. Open a PR. The planned packaging tool will produce a zip for **Recovery >
   Themes > Upload**. A gallery will also offer installation. Neither is
   required for development or available in this scaffold.

Use only the [Theme API](../../Docs/themes.rst). Keep assets relative and
local, serialize requests, respect `Retry-After` and pause hidden polls.
Preserve unknown config keys. Hide writes until the device confirms admin
access or reports no admin password. Test system, light and dark modes at
390 px without horizontal scrolling. Respect `prefers-reduced-motion`.

Limit files to 256 KiB each, 40 files and 512 KiB raw total. Gzip budgets:
4 KiB for the entry, 60 KiB for the initial dashboard, 150 KiB overall.
Never include backups or real credentials. A theme runs with the viewer's
permissions. Only install code you trust.
