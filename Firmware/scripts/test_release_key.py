"""Both the build override and the signing CLI must admit only device keys."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from sign_release import public_key


class ReleaseKey(unittest.TestCase):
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
