# Tests for http_input.py: a core other than the pinned one must stop the build and say which file.
# It runs at import with SCons's Import("env"), like lock_check.py. Needs the ESP8266 SDK (build core3 first).
import os
import shutil
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).with_name("http_input.py")
SDK = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio")) / "packages/framework-arduinoespressif8266"
SERVER = "libraries/ESP8266WebServer/src/"
FILES = [SERVER + "ESP8266WebServer.h", SERVER + "ESP8266WebServer-impl.h", SERVER + "Parsing-impl.h",
         "libraries/ESP8266WiFi/src/include/ClientContext.h"]


class FakeEnv:
    def __init__(self, sdk, out):
        self.sdk, self.out = sdk, out

    def get(self, name):
        return "espressif8266"

    def PioPlatform(self):
        return self

    def get_package_dir(self, name):
        return str(self.sdk)

    def subst(self, name):
        return str(self.out)

    def Append(self, **values):
        pass


@unittest.skipUnless(SDK.is_dir(), "ESP8266 SDK not installed")
class HttpInput(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.root)
        self.sdk = self.root / "sdk"
        for name in FILES:
            (self.sdk / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(SDK / name, self.sdk / name)

    def run_script(self):
        scope = {"Import": lambda name: None, "env": FakeEnv(self.sdk, self.root / "build")}
        exec(compile(SCRIPT.read_text(), str(SCRIPT), "exec"), scope)
        return scope

    def test_pinned_core(self):
        self.run_script()
        text = (self.root / "build/http/ESP8266WebServer-impl.h").read_text()
        self.assertEqual(text.count("_currentClient.status() == CLOSED ? 0 : "), 2)

    def test_any_change_stops_the_build(self):
        for name in FILES:
            with self.subTest(name):
                path = self.sdk / name
                data = path.read_bytes()
                path.write_bytes(data + b"\n")
                with self.assertRaisesRegex(RuntimeError, "requires core 3.1.2 " + path.name):
                    self.run_script()
                path.write_bytes(data)

    def test_a_new_hash_alone_is_not_enough(self):
        scope = self.run_script()
        text = (self.sdk / FILES[1]).read_text()
        for line in ("StreamConstPtr(header).sendAll(&_currentClient);", "content->sendSize(&_currentClient, content_length);"):
            for changed in (text.replace(line, "other();"), text + line.join(("size_t sent = ", "")) + "s" + line.join(("size_t sent = ", ""))):
                with self.assertRaisesRegex(RuntimeError, "unrecognized web server"):
                    scope["service"](changed)


if __name__ == "__main__":
    unittest.main()
