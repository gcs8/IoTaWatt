"""Check release keys and images against the device constraints."""
from contextlib import redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import runpy
from unittest.mock import Mock, patch
import struct
import subprocess
import tempfile
import unittest

from sign_release import check_image, public_key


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


class ReleaseImage(unittest.TestCase):
    @staticmethod
    def image(size=0x1040, magic=0xe9, crc=0x60183af2):
        # Reference CRCs from ESP8266 core 3.1.2 elf2bin.crc8266 before
        # writing either header word, including for the malformed images.
        data = bytearray(size)
        data[0], data[2], data[0x1000] = 0xe9, 2, magic
        struct.pack_into("<8sI12s", data, 0x1020, b"IWT1BID!", 123, b"abcd1234")
        struct.pack_into("<II", data, 0x1010, size, crc)
        return bytes(data)

    def test_payload_limit_excludes_signature(self):
        self.assertEqual(check_image(self.image(1044464, crc=0x5135e367)), 0x1020)
        with self.assertRaises(ValueError):
            check_image(self.image(1044465, crc=0x49b5d1b0))

    def test_invalid_second_magic_with_valid_crc(self):
        with self.assertRaises(ValueError):
            check_image(self.image(magic=0, crc=0x38a9c047))

    def test_elf2bin_crc_covers_bootloader_and_sketch(self):
        image = self.image()
        self.assertEqual(check_image(image), 0x1020)
        for offset in (0x100, 0x1014, len(image) - 1):
            corrupt = bytearray(image)
            corrupt[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                check_image(bytes(corrupt))
