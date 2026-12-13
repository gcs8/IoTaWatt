"""Both the build override and the signing CLI must admit only device keys."""
from contextlib import redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import runpy
from unittest.mock import Mock, patch
import subprocess
import tempfile
import unittest

from sign_release import public_key


class ReleaseKey(unittest.TestCase):
    def test_build_release_key(self):
        project = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory() as tmp:
            env = Mock()
            env.subst.side_effect = {"$PROJECT_DIR": str(project), "$PROJECT_WORKSPACE_DIR": tmp}.__getitem__
            header = Path(tmp) / "generated/build/releasePublicKey.h"

            def build(key=None):
                with patch.dict(os.environ), redirect_stdout(StringIO()) as log:
                    if key is None:
                        os.environ.pop("IOTA_RELEASE_KEY_FILE", None)
                    else:
                        os.environ["IOTA_RELEASE_KEY_FILE"] = key
                    runpy.run_path(str(project / "scripts/build_id.py"), {"env": env, "Import": Mock()})
                    return log.getvalue()

            fingerprint = "a17e1ea34e1bb203986a69989d5e65e17b4de65ea18c2cdd54aac49b90cfff1e"
            self.assertIn(fingerprint, build())
            self.assertIn(json.dumps((project / "keys/release-public.pem").read_text()), header.read_text())

            override = Path(tmp) / "fork.pem"
            test_key = subprocess.check_output(["openssl", "genrsa", "2048"], stderr=subprocess.DEVNULL)
            subprocess.run(["openssl", "pkey", "-pubout", "-out", override], input=test_key, check=True)
            self.assertNotIn(fingerprint, build(str(override)))
            self.assertIn(json.dumps(override.read_text()), header.read_text())

            self.assertIn("WARNING", build("none"))
            self.assertEqual(header.read_text(), '#include "release_key_placeholder.h"\n')

    def test_device_rsa_constraints(self):
        with tempfile.TemporaryDirectory() as tmp:
            key, pub = Path(tmp) / "test.key", Path(tmp) / "test.pem"
            for algorithm, bits, accepted in (("RSA", 2048, True), ("RSA", 4096, True),
                                              ("RSA", 2050, False), ("RSA-PSS", 2048, False)):
                subprocess.run(["openssl", "genpkey", "-algorithm", algorithm, "-pkeyopt",
                                f"rsa_keygen_bits:{bits}", "-out", key], check=True, stderr=subprocess.DEVNULL)
                subprocess.run(["openssl", "pkey", "-in", key, "-pubout", "-out", pub], check=True)
                for path, private in ((pub, False), (key, True)):
                    with self.subTest(algorithm=algorithm, bits=bits, private=private):
                        if accepted:
                            self.assertEqual(public_key(path, private=private), pub.read_bytes())
                        else:
                            with self.assertRaises(ValueError):
                                public_key(path, private=private)
