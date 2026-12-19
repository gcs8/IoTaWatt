"""Check linked firmware, with the lab build as a required positive control."""
import os
from pathlib import Path
import subprocess
import sys


home = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
nm = home / "packages/toolchain-xtensa/bin/xtensa-lx106-elf-nm"
markers = (b"lab\0", b"sdro\0", b"rtcset\0", b"rtcrestore\0", b"/iotawatt/lab/", b"lab_scratch\0", b"lab_sdro\0")
symbols = ("Lab::", "handleLabCommand", "__wrap__ZN16DedicatedSpiCard11writeSector",
           "__wrap__ZN16DedicatedSpiCard12writeSectors")


def check(path, data, needles, lab=False):
    for needle in needles:
        if (needle in data) != lab:
            raise SystemExit(f"{path}: {'missing' if lab else 'unexpected'} lab marker {needle!r}")


if __name__ == "__main__":
    for target in ("core3", "core3_160", "core3_xfer", "core3_xfer_160", "core3_lab_160"):
        lab = target == "core3_lab_160"
        build = Path(".pio/build") / target
        image, elf = build / "firmware.bin", build / "firmware.elf"
        check(image, image.read_bytes(), markers, lab)
        names = subprocess.check_output([nm, "-C", "--defined-only", elf], text=True)
        check(elf, names, symbols, lab)
        print(f"{target}: lab strings and symbols {'present' if lab else 'absent'}")
    for path in map(Path, sys.argv[1:]):
        check(path, path.read_bytes(), markers)
        print(f"{path.name}: lab strings absent")
