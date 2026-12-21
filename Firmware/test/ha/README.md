# Home Assistant client contract

Run from `Firmware` with the normal PlatformIO test environment and Python 3.13:

```sh
work=$(mktemp -d)
IOTA_HA_CAPTURE="$work/ha.jsonl" pio test -e native -f test_ha_contract
diff -u test/ha/golden.jsonl "$work/ha.jsonl"
python3.13 -m venv "$work/client"
client="$work/client/bin/python"
"$client" -m pip install --require-hashes --only-binary=:all: -r test/ha/requirements.txt
"$client" -m pip check
"$client" -I test/ha/contract.py "$work/ha.jsonl"
```

CI compares native output with the committed capture, then replays the
fresh native file. Review intentional wire changes before replacing the golden.
Keep the adjacent `ha.jsonl.cadence` file with the capture. The replay also
checks these fresh 30-second polls with per-period sensors disabled. At
midnight the daily range is empty; 0.3.0 holds the previous daily reading
until 00:00:30 while lifetime energy continues to advance.
The native test uses synthetic SD data and the host shim's deterministic nonce.
It records challenges with auth enabled and successes with auth disabled.
Each request consumes a fresh 401/200 pair. Replay checks the Digest response
with the synthetic `admin` / `fixture` login before serving each success.
`test_auth` covers firmware verification. No hardware or Home Assistant
instance is involved.

`ha-iotawattpy` 0.3.0 does not itself request config.txt or set `missing`.
The tests use its `Connection` for the config download and an HTTPX request
hook for missing groups. The midnight test changes only the client clock.

To refresh after reviewing a client update, edit `requirements.in` and run
with uv 0.11.15, the public PyPI index and Python 3.13:

```sh
uv --no-config pip compile --python-version 3.13 --only-binary :all: --generate-hashes --no-header test/ha/requirements.in -o test/ha/requirements.txt
```

Verify new hashes against PyPI before installing. The 0.3.0 wheel's Python
sources match the sdist (upstream `d3f372cd03657288fff63923cb6618410c9a8937`).
