"""Check linked firmware, with the lab build as a required positive control."""
import os
from pathlib import Path
import re
import struct
import subprocess
import sys

from elftools.elf.elffile import ELFFile


home = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
nm = home / "packages/toolchain-xtensa/bin/xtensa-lx106-elf-nm"
objdump = nm.with_name("xtensa-lx106-elf-objdump")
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


def inline_jump_table(pc, properties, loads):
    # Xtensa .xt.prop triples give address, size and flags (bit 1: insns).
    # objdump -d can decode a switch table as a reference to the SD driver.
    # Require a gap between this symbol's instruction ranges, filled with
    # aligned pointers to instruction starts in this same function. Keep
    # unmatched references, including those with missing metadata, in scope.
    code = sorted((a, a + n) for a, n, flags in struct.iter_unpack("<III", properties) if flags & 2 and n)
    for (_, end), (start, _) in zip(code, code[1:]):
        table = (end + 3) & ~3
        if table <= pc and pc + 3 <= start and start % 4 == 0 and start - table >= 12:
            for base, data in loads:
                if base <= table and start <= base + len(data):
                    entries = struct.iter_unpack("<I", data[table - base:start - base])
                    destinations = {a for a, _ in code}
                    return all(addr in destinations for addr, in entries)
    return False


def misaligned_reference(elf, start, pc):
    # A jump can be followed by zero padding, then another basic block.
    # Starting at the padding, objdump can decode even legal opcodes
    # out of sync. Only discard a reference if decoding from a known
    # branch destination proves it starts inside an instruction.
    dis = subprocess.check_output(
        [objdump, "-d", f"--start-address={start}", f"--stop-address={pc + 3}", elf], text=True)
    cursor = start
    for line in dis.splitlines():
        insn = re.match(r"^\s*([0-9a-f]+):\s+([0-9a-f]+)\s+(\S+)", line)
        if not insn:
            continue
        if int(insn[1], 16) != cursor or len(insn[2]) not in (4, 6):
            return False
        if insn[3] in ("excw", ".byte", "j", "jx", "ret", "ret.n"):
            return False
        cursor += len(insn[2]) // 2
        if cursor >= pc:
            return cursor > pc
    return False


def sector_callers(elf, dis, loads, properties):
    labels = re.findall(r"^([0-9a-f]+) <(\w+)>:", dis, re.M)
    targets = {int(addr, 16): name for addr, name in labels
               if ("DedicatedSpiCard1" in name and "Sector" in name) or "FsCache7prepare" in name
               or "FatFile5closeEv" in name or "FatFile4syncEv" in name}
    callers = {name: set() for name in targets.values()}
    owner = None
    start = None
    # Only a prior branch in this function can seed recovery. Even a later
    # branch can contradict it, so collect vetoes across the full image.
    branch_re = re.compile(r"\t(?:b[\w.]+|j)\t.*?\b([0-9a-f]+) <")
    destinations = {int(a, 16) for a in branch_re.findall(dis)}
    branches = set()
    lines = dis.splitlines()
    for index, line in enumerate(lines):
        if line.endswith(">:"):
            owner = line.split("<", 1)[1][:-2]
            branches.clear()
            start = None
            continue
        branch = branch_re.search(line)
        if branch:
            branches.add(int(branch[1], 16))
        if index and "\tj\t" in lines[index - 1]:
            start = None
            # One or two zero bytes after j can combine with the next
            # block to decode as a legal instruction (e.g. orbc), not
            # just excw. Require an unambiguous target inside that word.
            pad = re.match(r"^\s*([0-9a-f]+):\s+([0-9a-f]{6})\s+", line)
            if pad:
                pc = int(pad[1], 16)
                entries = destinations.intersection((pc, pc + 1, pc + 2))
                jump = int(lines[index - 1].split(":", 1)[0], 16)
                if jump + 3 == pc and len(entries) == 1 and pc not in entries:
                    dest = entries.pop()
                    if dest in branches and pad[2].endswith("00" * (dest - pc)):
                        start = dest
        ref = re.search(r"\t(call0|j|l32r)\t(?:a\d+, )?([0-9a-f]+)\b", line)
        if not ref:
            continue
        addr = int(ref[2], 16)
        if ref[1] == "l32r":
            # objdump also decodes inline jump tables as instructions. An
            # apparent literal load falling straight into an illegal opcode
            # cannot be a call. Keep even non-adjacent valid loads in scope.
            if index + 1 < len(lines) and re.search(r"\bexcw\b", lines[index + 1]):
                continue
            addr = next((int.from_bytes(data[addr-base:addr-base+4], "little") for base, data in loads
                         if base <= addr <= base + len(data) - 4), None)
        if addr in targets:
            pc = int(line.split(":", 1)[0], 16)
            if inline_jump_table(pc, properties.get(owner, b""), loads):
                continue
            if (start is not None and start < pc and pc not in destinations
                    and misaligned_reference(elf, start, pc)):
                continue
            callers[targets[addr]].add(owner)
    return callers


def check_wrapping(elf):
    # Xtensa can use direct calls or l32r + callx/jx. Resolve the literal
    # from the ELF, not objdump's nearest symbol for the pool address.
    dis = subprocess.check_output([objdump, "-d", elf], text=True)
    with elf.open("rb") as f:
        image = ELFFile(f)
        loads = [(s["p_vaddr"], s.data()) for s in image.iter_segments(type="PT_LOAD")]
        properties = {s.name.removeprefix(".xt.prop."): s.data() for s in image.iter_sections()
                      if s.name.startswith(".xt.prop.")}
    callers = sector_callers(elf, dis, loads, properties)
    single = "_ZN16DedicatedSpiCard11writeSectorEjPKh"
    multi = "_ZN16DedicatedSpiCard12writeSectorsEjPKhj"
    read = "_ZN16DedicatedSpiCard10readSectorEjPh"
    reads = "_ZN16DedicatedSpiCard11readSectorsEjPhj"
    prepare = "_ZN7FsCache7prepareEjh"
    # SdSpiCard.cpp delegates internally from single to multiple sectors.
    # That call has already passed the single-sector wrapper. Require the
    # boot cache and dirty eviction paths, not just direct file transfers.
    routes = ((single, set(), {"_ZN7FatFile5writeEPKvj", "_ZN7FsCache4syncEv"}),
              (multi, {single}, {"_ZN7FatFile5writeEPKvj"}),
              (read, set(), {prepare}), (reads, {read}, {"_ZN7FatFile4readEPvj"}),
              (prepare, set(), {"_ZN12FatPartition4initEP16DedicatedSpiCardh"}))
    for real, internal, required in routes:
        wrapper = "__wrap_" + real
        expected = {wrapper} | internal
        actual = callers.get(real, set())
        missing = required - callers.get(wrapper, set())
        if actual != expected or missing:
            raise SystemExit(f"{elf}: sector routing failed: {real}: unexpected raw callers "
                             f"{sorted(actual - expected)}, missing raw callers {sorted(expected - actual)}, "
                             f"missing wrapper callers {sorted(missing)}")
    # FatFile also has internal same-object calls. The SDFS destructor must
    # cross both external fences, even after a replacement mount is ready.
    for method, callee in (("flush", "4sync"), ("close", "5close")):
        owner = f"_ZN4sdfs12SDFSFileImpl5{method}Ev"
        real = f"_ZN7FatFile{callee}Ev"
        if owner not in callers.get("__wrap_" + real, set()) or owner in callers.get(real, set()):
            raise SystemExit(f"{elf}: SDFS {method} bypasses generation fence: {callers}")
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
