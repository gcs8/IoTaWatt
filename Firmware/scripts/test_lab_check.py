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
    def link(self, extra="", wrap=True, relocs=True, omit=None, extra_flags=(), raw_extra=""):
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
            source = "".join(function(name, "".join(f"call0 {target}\n" for target in calls if name != omit))
                             for name, calls in functions.items())
            if functions is clients:
                source += extra
            else:
                source += raw_extra
            obj = Path(tmp) / f"{len(objects)}.o"
            subprocess.run([gate.nm.with_name("xtensa-lx106-elf-as"), "-o", obj],
                           input=source, text=True, check=True)
            objects.append(obj)
        if relocs:
            flags.append("-q")
        subprocess.run([gate.nm.with_name("xtensa-lx106-elf-ld"), "-e", WRITE, "-o", elf,
                        *flags, *extra_flags, *objects], check=True)
        return elf

    def test_routing(self):
        gate.check_wrapping(self.link())
        padded = f"beqz a2, 1f\nj 2f\n.byte 0\n1: call0 __real_{WRITE}\n2:"
        indirect = f".literal .Lptr, __real_{WRITE}\nl32r a2, .Lptr\njx a2"
        shared = "_ZN13SharedSpiCard11writeSectorEjPKh"
        for extra, error in ((function("padded", padded), "padded"),
                             (function("indirect", indirect), "indirect"),
                             (f".data\n.word __real_{WRITE}\n", "data word"),
                             (function(WRITE + "$part$0", ""), "storage clone"),
                             (function(WRITE + ".part.0", ""), "storage clone"),
                             (f".data\n.reloc ., R_XTENSA_32_PCREL, __real_{WRITE}\n.word 0\n", "unknown relocation"),
                             (function(shared, "") + function("client", f"call0 {shared}"), "client"),
                             (function("outside", f"call0 __real_{CLOSE}"), "outside")):
            with self.subTest(error=error), self.assertRaisesRegex(SystemExit, error):
                gate.check_wrapping(self.link(extra))
        equate = f'.set .Lraw, {WRITE}\n.section .text.other,"ax"\n'
        with self.assertRaisesRegex(SystemExit, "nameless"):
            gate.check_wrapping(self.link(raw_extra=equate + function("nameless", "call0 .Lraw")))
        with self.assertRaisesRegex(SystemExit, "missing wrapper callers.*FatFile5write"):
            gate.check_wrapping(self.link(wrap=False))
        with self.assertRaisesRegex(SystemExit, "missing storage relocations"):
            gate.check_wrapping(self.link(relocs=False))
        with self.assertRaisesRegex(SystemExit, "missing raw callers.*__wrap_"):
            gate.check_wrapping(self.link(omit="__wrap_" + WRITE))
        # Independent of ROUTES: dropping sync or prepare must not make the fixture pass.
        with self.assertRaisesRegex(SystemExit, "missing wrapper callers.*SDFSFileImpl5flush"):
            gate.check_wrapping(self.link(omit="_ZN4sdfs12SDFSFileImpl5flushEv"))
        with self.assertRaisesRegex(SystemExit, "missing wrapper callers.*FatPartition4init"):
            gate.check_wrapping(self.link(omit="_ZN12FatPartition4initEP16DedicatedSpiCardh"))
        for prefix in ("__real_", "__wrap_"):
            with self.subTest(prefix=prefix), self.assertRaisesRegex(SystemExit, "storage alias raw_alias"):
                gate.check_wrapping(self.link(extra_flags=[f"--defsym=raw_alias={prefix}{WRITE}"]))

    def test_incomplete_elf(self):
        for flag, error in ((f"--redefine-sym={CLOSE}=renamed", "missing storage functions"),
                            ("--remove-section=.rela.rodata", "missing relocations.*rodata")):
            elf = self.link(f'.section .rodata,"a"\n.word {WRITE}\n')
            subprocess.run([gate.nm.with_name("xtensa-lx106-elf-objcopy"), flag, elf], check=True)
            with self.subTest(flag=flag), self.assertRaisesRegex(SystemExit, error):
                gate.check_wrapping(elf)
        elf = self.link()
        with elf.open("r+b") as f:
            f.seek(18)  # ELF32 e_machine
            f.write(b"\x28\0")  # EM_ARM
        with self.assertRaisesRegex(SystemExit, "Xtensa"):
            gate.check_wrapping(elf)
