# Shared dashboard modules

Plain ES modules. No dependency installer or build step. Keep the installed
SD folder self-contained: edit here, then refresh Board's vendored copies
from the repository root. `phases.js` is the unchanged starter module,
including the reference suggestion logic. Refresh it from the starter when
that logic changes.

```sh
cp themes/_template/phases.js themes/_kit/
cp themes/_kit/*.js themes/board/kit/
for file in themes/_kit/*.js; do cmp "$file" "themes/board/kit/${file##*/}" || exit 1; done
python3 tools/theme-dev/check.py
```

- `api.js`: read-only, same-origin JSON client. Discover once per page,
  create one reader per meter and use `poll` for visibility and backoff.
  The browser handles Digest. Only a missing info route means API 0.
- `power.js`: project configuration into wiring and feeder references,
  calculate readings, then roll up grid CTs or a labeled circuit subset.
  Without legacy roles, a CT sum can count the same power twice. It is
  not a service measurement. VA and current from legacy PF are estimates.
- `format.js`: units, signs, low-power PF suppression and missing values.
- `phases.js`: canonical tags, labels, reference inference and suggestions.
  Numeric calibration is separate from `phase_tag`.
