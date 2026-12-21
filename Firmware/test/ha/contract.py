"""Replay the native capture over loopback, never against a configured device."""

from base64 import urlsafe_b64encode
from collections import defaultdict, deque
from datetime import UTC, datetime
from hashlib import md5, sha256
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
from pathlib import Path
import sys
from threading import Thread
import unittest
from unittest.mock import patch
from urllib.parse import unquote
from urllib.request import parse_http_list, parse_keqv_list

import httpx
from iotawattpy import Connection, Iotawatt


class CaptureServer(HTTPServer):
    def __init__(self, path):
        self.pending = {}
        self.rows = defaultdict(deque)
        for line in path.read_text().splitlines():
            row = json.loads(line)
            self.rows[row["url"]].append(row)
        super().__init__(("127.0.0.1", 0), Replay)


def valid_retry(header, path, challenge):
    # HTTPX signs the wire URI, not the decoded fixture lookup key.
    scheme, _, fields = header.partition(" ")
    auth = parse_keqv_list(parse_http_list(fields))
    params = parse_keqv_list(parse_http_list(challenge.removeprefix("Digest ")))
    if (scheme != "Digest" or auth.get("uri") != path or auth.get("username") != "admin"
            or auth.get("nc") != "00000001" or not auth.get("cnonce")
            or params.get("qop") != "auth" or not params.get("nonce")
            or any(auth.get(k) != params[k] for k in ("nonce", "realm", "qop"))):
        return False

    def digest(text):
        return md5(text.encode()).hexdigest()

    ha1 = digest(f"admin:{params['realm']}:fixture")
    ha2 = digest(f"GET:{path}")
    expected = digest(f"{ha1}:{params['nonce']}:{auth['nc']}:{auth['cnonce']}:auth:{ha2}")
    return auth.get("response") == expected


class Replay(BaseHTTPRequestHandler):
    server: CaptureServer

    def do_GET(self):
        url = unquote(self.path)
        rows = self.server.rows[url]
        if not rows:
            self.send_error(404)
            return
        row = rows[0]
        header = self.headers.get("Authorization", "")
        if row["status"] == 401 and not header:
            self.server.pending[self.path] = row["challenge"]
        elif (row["status"] == 200 and self.path in self.server.pending
              and valid_retry(header, self.path, self.server.pending[self.path])):
            del self.server.pending[self.path]
        else:
            self.send_error(403)
            return
        rows.popleft()  # consume each challenge and success once, including the last poll
        self.send_response(row["status"])
        self.send_header("Content-Type", row["type"])
        if row["challenge"]:
            self.send_header("WWW-Authenticate", row["challenge"])
        if "hash" in row:
            self.send_header("X-configSHA256", row["hash"])
        self.end_headers()
        self.wfile.write(row["body"].encode())


class ReplayCase(unittest.IsolatedAsyncioTestCase):
    suffix = ""

    async def asyncSetUp(self):
        server = self.server = CaptureServer(Path(str(capture) + self.suffix))
        self.addCleanup(server.server_close)
        thread = Thread(target=server.serve_forever, args=(0.05,))
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)
        self.host = f"127.0.0.1:{server.server_port}"
        self.http = await self.enterAsyncContext(httpx.AsyncClient(trust_env=False))


class Cadence(ReplayCase):
    suffix = ".cadence"

    async def test_ha_midnight(self):
        hub = Iotawatt("fixture", self.host, self.http, "admin", "fixture",
                       integratedInterval="d", includeLifetimeSensors=True, includeNonTotalSensors=False)
        # At exactly midnight begin=d and end=s coincide. 0.3.0 keeps
        # yesterday's daily sensor on [], but still advances lifetime Wh.
        for now, daily, lifetime, day in (
            ("2026-11-22T23:59:30", 595, 595, 22),
            ("2026-11-23T00:00:00", 595, 600, 22),
            ("2026-11-23T00:00:30", 5, 605, 23),
        ):
            with patch("iotawattpy.iotawatt.datetime") as clock:
                clock.now.return_value = datetime.fromisoformat(now).replace(tzinfo=UTC)
                await hub.update()
            sensors = hub.getSensors()["sensors"]
            for key, scale in (("input_1", 1), ("output_Double", 2)):
                self.assertNotIn(key + "_energy", sensors)
                total = sensors[key + "_total_energy"]
                self.assertEqual((total.getValue(), total.getBegin()), (daily * scale, f"2026-11-{day}T00:00:00"))
                self.assertEqual(sensors[key + "_lifetime_energy"].getValue(), lifetime * scale)
        self.assertFalse(any(self.server.rows.values()))


class Contract(ReplayCase):
    async def test_degraded_status(self):
        # 0.3.0 has no stats poll. Use its normal Digest transport.
        reply = await Connection(self.http, self.host).get(
            f"http://{self.host}/status?stats=yes", "admin", "fixture")
        reply.raise_for_status()
        self.assertEqual([r.status_code for r in reply.history], [401])
        self.assertEqual(reply.json(), {"stats": {"pressure_degraded": 1}})

    async def test_wrong_digest(self):
        reply = await Connection(self.http, self.host).get(
            f"http://{self.host}/query?show=series", "admin", "wrong-fixture")
        self.assertEqual([r.status_code for r in reply.history], [401])
        self.assertEqual(reply.status_code, 403)

    async def test_midnight(self):
        # The library exposes config only via its general Digest transport.
        config = await Connection(self.http, self.host).get(
            f"http://{self.host}/config.txt", "admin", "fixture")
        config.raise_for_status()
        self.assertEqual([r.status_code for r in config.history], [401])
        self.assertEqual(config.headers["X-configSHA256"],
                         urlsafe_b64encode(sha256(config.content).digest()).decode())
        hub = Iotawatt("fixture", self.host, self.http, "admin", "fixture",
                       integratedInterval="d", includeLifetimeSensors=True)
        self.assertTrue(await hub.connect())
        exchanges = defaultdict(list)

        async def record(reply):
            exchanges[str(reply.url)].append(reply.status_code)

        self.http.event_hooks["response"].append(record)
        for now, daily, lifetime, interval, since in (
            ("2026-11-22T23:59:30", 595, 595, 5, "2026-11-22T23:59:00"),
            ("2026-11-23T00:00:30", 5, 605, 10, "2026-11-22T23:59:30"),
        ):
            with patch("iotawattpy.iotawatt.datetime") as clock:
                clock.now.return_value = datetime.fromisoformat(now).replace(tzinfo=UTC)
                await hub.update()
            # Discovery and every query start a new Digest exchange on each poll.
            self.assertIn(f"http://{self.host}/status?inputs=yes&outputs=yes", exchanges)
            self.assertIn(f"http://{self.host}/query?show=series", exchanges)
            for url, codes in exchanges.items():
                self.assertEqual(codes, [401, 200], url)
            exchanges.clear()
            # A constant 600 W load and a doubled output. Only the daily
            # accumulator resets; the last interval spans midnight.
            expected = {"input_0": ("Input_Volts", "Volts", 120, None, False, False)}
            for key, name, scale in (("input_1", "Input_Main", 1),
                                     ("output_Double", "Output_Double", 2)):
                expected[key] = (name, "Watts", 600 * scale, None, False, False)
                expected[key + "_total_energy"] = (
                    name + ".wh", "WattHours", daily * scale, now[:10] + "T00:00:00", True, False)
                expected[key + "_lifetime_energy"] = (
                    name + ".wh_lifetime", "WattHours", lifetime * scale, "2026-11-22T23:00:00", False, True)
                expected[key + "_energy"] = (
                    name + ".wh_last", "WattHours", interval * scale, since, False, False)
            sensors = hub.getSensors()["sensors"]
            self.assertEqual(sensors.keys(), expected.keys())
            for key, (identity, *state) in expected.items():
                sensor = sensors[key]
                self.assertEqual(sensor.getSensorID(), "AABBCCDDEEFF_" + identity)
                self.assertEqual([sensor.getUnit(), sensor.getValue(), sensor.getBegin(),
                                  sensor.getFromStart(), sensor.getLifetime()], state, key)

    async def test_missing_group(self):
        # The client has no missing option. Point only its current select at
        # two groups straddling log start; it consumes the first returned row.
        async def window(request):
            if "select" in request.url.params:
                request.url = request.url.copy_merge_params(
                    {"begin": "1795388370", "end": "1795388430", "missing": policy})

        self.http.event_hooks["request"].append(window)
        for policy, values in (("zero", [0, 0, 0]), ("skip", [120, 600, 1200])):
            hub = Iotawatt("fixture", self.host, self.http, "admin", "fixture",
                           includeTotalSensors=False, includeNonTotalSensors=False)
            await hub.update()
            sensors = hub.getSensors()["sensors"]
            self.assertEqual([sensors[k].getValue() for k in ("input_0", "input_1", "output_Double")], values)


if __name__ == "__main__":
    capture = Path(sys.argv.pop(1))
    unittest.main()
