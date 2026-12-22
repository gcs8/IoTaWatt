"""Link tiny Xtensa fixtures with the device toolchain. Never execute them."""
from pathlib import Path
import subprocess
import tempfile
import unittest

import lab_check as gate


WRITE = "_ZN16DedicatedSpiCard12writeSectorsEjPKhj"
CLOSE = "_ZN7FatFile5closeEv"


def function(name, body):
    return f".align 4\n.global {name}\n.type {name},@function\n{name}:\n{body}\nret.n\n.size {name},.-{name}\n"


class Routing(unittest.TestCase):
    def link(self, extra="", wrap=True, relocs=True):
        tmp = self.enterContext(tempfile.TemporaryDirectory())
        elf = Path(tmp) / "test.elf"
        # Keep wrappers in the same object as the raw functions so the
        # missing-flag fixture links but routes external calls incorrectly.
        raw = {name: [] for name, _, _ in gate.ROUTES}
        clients, flags = {}, []
        for name, internal, required in gate.ROUTES:
            raw["__wrap_" + name] = [name]
            for caller in internal:
                raw.setdefault(caller, []).append(name)
            for caller in required:
                if caller in raw:
                    raw[caller].append("__wrap_" + name)
                else:
                    clients.setdefault(caller, []).append(name)
            if wrap or name != WRITE:
                flags.append("--wrap=" + name)
        objects = []
        for functions in (raw, clients):
            source = "".join(function(name, "".join(f"call0 {target}\n" for target in calls))
                             for name, calls in functions.items())
            if functions is clients:
                source += extra
            obj = Path(tmp) / f"{len(objects)}.o"
            subprocess.run([gate.nm.with_name("xtensa-lx106-elf-as"), "-o", obj],
                           input=source, text=True, check=True)
            objects.append(obj)
        if relocs:
            flags.append("-q")
        subprocess.run([gate.nm.with_name("xtensa-lx106-elf-ld"), "-e", WRITE, "-o", elf,
                        *flags, *objects], check=True)
        return elf

    def test_routing(self):
        gate.check_wrapping(self.link())
        padded = f"beqz a2, 1f\nj 2f\n.byte 0\n1: call0 __real_{WRITE}\n2:"
        indirect = f".literal .Lptr, __real_{WRITE}\nl32r a2, .Lptr\njx a2"
        for extra, error in ((function("padded", padded), "padded"),
                             (function("indirect", indirect), "indirect"),
                             (f".data\n.word __real_{WRITE}\n", "data word"),
                             (function("outside", f"call0 __real_{CLOSE}"), "outside")):
            with self.subTest(error=error), self.assertRaisesRegex(SystemExit, error):
                gate.check_wrapping(self.link(extra))
        with self.assertRaisesRegex(SystemExit, "missing wrapper callers.*FatFile5write"):
            gate.check_wrapping(self.link(wrap=False))
        with self.assertRaisesRegex(SystemExit, "relocations"):
            gate.check_wrapping(self.link(relocs=False))
