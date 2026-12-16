#!/usr/bin/env python3
"""Rebuild a clean commit twice. Emit unsigned Steadfast images, never sign or publish."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from sign_release import check_image, public_key

CLOCKS = {"core3": 80, "core3_160": 160}


def git(root, *args):
    return subprocess.check_output(["git", "--no-replace-objects", *args], cwd=root, text=True).strip()


def check_source(root, commit):
    if git(root, "rev-parse", "HEAD") != commit or git(root, "status", "--porcelain", "-uall"):
        raise ValueError("expected a clean checkout at the full commit SHA")


def build(root, commit, epoch, version, pem):
    # A new checkout excludes ignored overrides, generated headers, objects and lock caches.
    with tempfile.TemporaryDirectory() as tmp:
        tree = Path(tmp) / "checkout"
        git(root, "worktree", "add", "--quiet", "--detach", str(tree), commit)
        try:
            project = tree / "Firmware"
            env = {k: v for k, v in os.environ.items() if k in (
                "HOME", "PATH", "TMPDIR", "PLATFORMIO_CORE_DIR", "CI")}
            env.update(SOURCE_DATE_EPOCH=str(epoch), TZ="UTC", PYTHONHASHSEED="0",
                       IOTA_RELEASE_KEY_FILE=str(project / "keys/release-public.pem"))
            subprocess.run(["pio", "run", "-e", "core3", "-e", "core3_160"],
                           cwd=project, env=env, check=True)
            check_source(tree, commit)
            images = {}
            for target in CLOCKS:
                data = (project / ".pio/build" / target / "firmware.bin").read_bytes()
                offset = check_image(data)
                stamp = struct.pack("<I12s", epoch, commit[:8].encode("ascii"))
                if (data[offset+8:offset+24] != stamp or pem not in data or
                        version.encode("ascii") not in data):
                    raise ValueError(f"{target}: wrong build stamp, key or version")
                images[target] = data
            if images["core3"] == images["core3_160"]:
                raise ValueError("both clocks produced the same image")
            return images
        finally:
            git(root, "worktree", "remove", "--force", str(tree))


def package(root, commit, output, tag):
    check_source(root, commit)
    epoch = int(git(root, "show", "-s", "--format=%ct", commit))
    header = git(root, "show", f"{commit}:Firmware/IotaWatt/firmwareIdentity.h")
    version, = re.findall(r'^#define IOTAWATT_VERSION "([0-9]{2}_(?:0[1-9]|1[0-2])_[0-9]{2})"', header, re.M)
    display = version.replace("_", ".")
    if tag is not None and tag != "v" + display:
        raise ValueError("tag does not match firmware version")
    pem = public_key(root / "Firmware/keys/release-public.pem")
    print(f"Building {commit} with SOURCE_DATE_EPOCH={epoch}", flush=True)
    images = build(root, commit, epoch, version, pem)
    if images != build(root, commit, epoch, version, pem):
        raise ValueError("clean builds differ")
    check_source(root, commit)
    output.mkdir()
    entries = []
    manifest = dict(commit=commit, build_id=commit[:8], source_date_epoch=epoch,
                    version=display, signed=False, images=entries)
    sums = []
    for target, mhz in CLOCKS.items():
        name = f"iotawatt-steadfast-{display}-{mhz}mhz.unsigned.bin"
        (output / name).write_bytes(images[target])
        digest = hashlib.sha256(images[target]).hexdigest()
        entries.append(dict(file=name, environment=target, clock_mhz=mhz, sha256=digest))
        sums.append(f"{digest}  {name}\n")
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    (output / "SHA256SUMS").write_text("".join(sums))
    print("Two clean builds matched:\n" + "".join(sums), end="")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--commit", required=True, help="full SHA of the checked-out commit")
    parser.add_argument("--output", required=True, type=Path, help="new directory outside the checkout")
    parser.add_argument("--tag", help="require this vYY.MM.NN tag name to match the firmware")
    args = parser.parse_args()
    package(args.source.resolve(), args.commit, args.output, args.tag)
