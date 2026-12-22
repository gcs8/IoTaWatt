"""Check linked firmware, with the lab build as a required positive control."""
from bisect import bisect_right
import os
import re
from pathlib import Path
import subprocess
import sys

from elftools.elf.constants import SH_FLAGS
from elftools.elf.elffile import ELFFile
from elftools.elf.relocation import RelocationSection


home = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
nm = home / "packages/toolchain-xtensa/bin/xtensa-lx106-elf-nm"
markers = (b"lab\0", b"sdro\0", b"rtcset\0", b"rtcrestore\0", b"/iotawatt/lab/", b"lab_scratch\0", b"lab_sdro\0",
           b"lab_cmd10_last\0", b"lab_cmd10_max\0", b"lab_visit_max_us\0",
           b"lab_rtc_injected\0", b"lab_uploaders_suppressed\0", b"dnsset\0", b"dnsrestore\0",
           b"lab_dns_override\0", b"lab_dns_remaining_s\0", b"lab_dns_interrupted\0")
symbols = ("Lab::", "Lab::dnsPoll()", "handleLabCommand")


def check(path, data, needles, lab=False):
    for needle in needles:
        if (needle in data) != lab:
            raise SystemExit(f"{path}: {'missing' if lab else 'unexpected'} lab marker {needle!r}")


def check_headers():
    # An unconditional include + inlined call can leave no nm/string marker.
    for header in ("lab.h", "labSd.h", "labDns.h"):
        probe = f'#include "{header}"\nvoid leak(){{ Lab::setReadOnly(false); }}\n'
        result = subprocess.run(["c++", "-I", "IotaWatt", "-x", "c++", "-fsyntax-only", "-"],
                                input=probe, capture_output=True, text=True)
        if not result.returncode or f'#error "{header} requires IOTAWATT_LAB"' not in result.stderr:
            raise SystemExit(f"{header}: missing non-lab compile interlock: {result.stderr}")


# The linker wraps undefined references, not calls within the same object.
# Each row: raw function, same-object callers, required external wrapper callers.
WRITE = "_ZN16DedicatedSpiCard11writeSectorEjPKh"
READ = "_ZN16DedicatedSpiCard10readSectorEjPh"
PREPARE = "_ZN7FsCache7prepareEjh"
CLOSE = "_ZN7FatFile5closeEv"
ROUTES = (
    (WRITE, set(), {"_ZN7FatFile5writeEPKvj", "_ZN7FsCache4syncEv"}),
    ("_ZN16DedicatedSpiCard12writeSectorsEjPKhj", {WRITE}, {"_ZN7FatFile5writeEPKvj"}),
    (READ, set(), {PREPARE, "_ZN7FatFile4readEPvj"}),
    ("_ZN16DedicatedSpiCard11readSectorsEjPhj", {READ}, {"_ZN7FatFile4readEPvj"}),
    (PREPARE, set(), {"_ZN12FatPartition4initEP16DedicatedSpiCardh"}),
    (CLOSE, {"_ZN7FatFile4openEPS_PKch", "_ZN7FatFile5mkdirEPS_PKcb"}, {"_ZN4sdfs12SDFSFileImpl5closeEv"}),
    ("_ZN7FatFile4syncEv", {CLOSE, "_ZN7FatFile5mkdirEPS_P8FatLfn_t", "_ZN7FatFile6renameEPS_PKc",
                            "_ZN7FatFile8dirEntryEP8DirFat_t", "_ZN7FatFile8truncateEv"},
     {"_ZN4sdfs12SDFSFileImpl5flushEv"}),
)


# Itanium C++ ABI: nested name, optional qualifiers, class, method length.
CARD = r"_ZN[rVKRO]*(?:16DedicatedSpiCard|13SharedSpiCard)\d+"
TRANSFER = re.compile(CARD + r"(?:erase|(?:read|write)(?:Sector|Data|Start|Stop))")


def sector_callers(image):
    if image["e_machine"] != "EM_XTENSA":
        raise SystemExit(f"{image.stream.name}: expected Xtensa ELF")
    # Named relocations can't see inlined raw bodies, LTO transformations
    # or hand-computed addresses. This catches accidental bypasses in normal
    # C++ and compiler/linker output, not handwritten assembly or link-time
    # address arithmetic designed to evade the check.
    table = image.get_section_by_name(".symtab")
    if table is None:
        raise SystemExit(f"{image.stream.name}: missing symbol table")
    syms = list(table.iter_symbols())
    funcs = sorted((s["st_value"], s["st_size"], s.name) for s in syms
                   if s["st_info"]["type"] == "STT_FUNC" and s["st_size"] and s["st_shndx"] != "SHN_UNDEF")
    starts = [a for a, _, _ in funcs]
    callers = {name: set() for raw, _, _ in ROUTES for name in (raw, "__wrap_" + raw)}
    missing = callers.keys() - {name for _, _, name in funcs}
    if missing:
        raise SystemExit(f"{image.stream.name}: missing storage functions {sorted(missing)}")
    # Include stream operations and new overloads, but keep the exact
    # caller contract below for the seven wrapped entry points.
    transfers = {s.name for s in syms if TRANSFER.match(s.name)} - callers.keys()
    callers.update({name: set() for name in transfers})
    addresses = {a: name for a, _, name in funcs if name in callers}
    for sym in syms:
        if re.search(r"[.$]", sym.name) and re.split(r"[.$]", sym.name)[0] in callers:
            raise SystemExit(f"{image.stream.name}: unexpected storage clone {sym.name}")
        # A relocation can retain the alias name even for an absolute --defsym.
        target_name = addresses.get(sym["st_value"])
        if target_name and sym.name and sym.name != target_name and sym["st_shndx"] != "SHN_UNDEF":
            raise SystemExit(f"{image.stream.name}: unexpected storage alias {sym.name} for {target_name}")

    def owner(pc):
        i = bisect_right(starts, pc) - 1
        return funcs[i][2] if i >= 0 and pc < starts[i] + funcs[i][1] else hex(pc)

    words, loads = {}, {}
    # The pinned linker emits relocations for every initialized code/data
    # section. Track by section index, not by the spelling of .rela.*.
    needed, relocated = {}, set()
    for index, section in enumerate(image.iter_sections()):
        if (section["sh_flags"] & SH_FLAGS.SHF_ALLOC and section["sh_type"] == "SHT_PROGBITS"
                and section["sh_size"] and section.name != ".noinit"):
            needed[index] = section.name
        if not isinstance(section, RelocationSection):
            continue
        target = image.get_section(section["sh_info"])
        if not target["sh_flags"] & SH_FLAGS.SHF_ALLOC:
            continue
        if section.num_relocations():
            relocated.add(section["sh_info"])
        data = target.data()
        for reloc in section.iter_relocations():
            kind, pc = reloc["r_info_type"], reloc["r_offset"]
            name = syms[reloc["r_info_sym"]].name
            if name not in callers:  # section symbol or .L equate: use the final linked address
                i = pc - target["sh_addr"]
                word = int.from_bytes(data[i:i+4], "little")
                if kind == 1:
                    name = addresses.get(word, name)
                elif kind == 20 and word & 0x3f in (5, 6):  # call0 / j
                    offset = ((word >> 6 & 0x3ffff) ^ 0x20000) - 0x20000
                    call = word & 0x3f == 5
                    name = addresses.get((pc & ~3 if call else pc) + 4 + offset * (4 if call else 1), name)
            if kind == 20:  # R_XTENSA_SLOT0_OP marks a true instruction start, even after padding.
                if name in callers:  # direct call0 or j
                    callers[name].add(owner(pc))
                # ld 2.32 can leave stale section addends. Read just this
                # l32r's linked operand: aligned PC plus a negative word offset.
                i = pc - target["sh_addr"]
                if data[i] & 15 == 1:
                    offset = int.from_bytes(data[i+1:i+3], "little") - 0x10000
                    literal = ((pc + 3) & ~3) + 4 * offset
                    loads.setdefault(literal, []).append(pc)
            elif name in callers:
                if kind != 1:  # R_XTENSA_32
                    raise SystemExit(f"{image.stream.name}: unknown relocation {kind} for {name} at {pc:#x}")
                words[pc] = name
    if not words and not any(callers.values()):
        raise SystemExit(f"{image.stream.name}: missing storage relocations (link with -Wl,-q)")
    for index in needed.keys() - relocated:
        raise SystemExit(f"{image.stream.name}: missing relocations for {needed[index]}")
    for addr, name in words.items():
        if addr not in loads:  # function pointer in a table, not a literal pool load
            callers[name].add(f"data word {addr:#x}")
        for pc in loads.get(addr, ()):
            callers[name].add(owner(pc))
    wrappers = {"__wrap_" + raw for raw, _, _ in ROUTES}
    for name in sorted(transfers):
        for caller in sorted(callers[name] - wrappers):
            if not re.match(CARD, caller):
                raise SystemExit(f"{image.stream.name}: unexpected raw caller {caller} of {name}")
    return callers


def check_wrapping(elf):
    with elf.open("rb") as f:
        callers = sector_callers(ELFFile(f))
    for real, internal, required in ROUTES:
        wrapper = "__wrap_" + real
        expected = {wrapper} | internal
        actual = callers[real]
        missing = required - callers[wrapper]
        if actual != expected or missing:
            raise SystemExit(f"{elf}: sector routing failed: {real}: unexpected raw callers "
                             f"{sorted(actual - expected)}, missing raw callers {sorted(expected - actual)}, "
                             f"missing wrapper callers {sorted(missing)}")
    print(f"{elf}: SDFS release, cache and external sector I/O go through the wrappers")


if __name__ == "__main__":
    check_headers()
    for target in ("core3", "core3_160", "core3_xfer", "core3_xfer_160", "core3_lab_160", "core3_lab_dns_160"):
        probe = target == "core3_lab_dns_160"
        lab = target == "core3_lab_160" or probe
        build = Path(".pio/build") / target
        image, elf = build / "firmware.bin", build / "firmware.elf"
        check(image, image.read_bytes(), markers, lab)
        names = subprocess.check_output([nm, "-C", "--defined-only", elf], text=True)
        check(elf, names, symbols, lab)
        if lab:
            check(elf, names, ("PVoutputTick(",))
            check(elf, names, ("uploader_dispatch(", "Lab::DnsProbe::"), probe)
            check(image, image.read_bytes(), (b"lab_dns_probe\0",), probe)
        check_wrapping(elf)
        print(f"{target}: lab strings and symbols {'present' if lab else 'absent'}")
    for path in map(Path, sys.argv[1:]):
        check(path, path.read_bytes(), markers)
        print(f"{path.name}: lab strings absent")
