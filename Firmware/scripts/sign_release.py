#!/usr/bin/env python3
"""Sign a raw ESP8266 sketch with core 3.1.2 and check the published bytes."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile


def check_stamp(data):
    # Match the device's word alignment. An adjacent literal pair in .irom
    # would otherwise make a correctly signed image uninstallable.
    offsets = [m.start() for m in re.finditer(b"IWT1BID!", data) if m.start() % 4 == 0]
    if len(offsets) != 1:
        raise ValueError(f"expected one aligned build stamp, found {len(offsets)}")
    print(f"stamp_check: one aligned build stamp at {offsets[0]}")
    return offsets[0]


def public_key(path, *, private=False):
    # Never copy user-supplied text into a generated header. Re-encode only
    # the public component, and reject private PEMs on the build path.
    args = ["openssl", "rsa", "-in", str(path), "-pubout"]
    if not private:
        args.append("-pubin")
    pem = subprocess.check_output(args, stderr=subprocess.DEVNULL)
    opts = ["openssl", "rsa", "-pubin", "-noout", "-text"]
    info = subprocess.check_output(opts, input=pem)
    match = re.search(rb"\((\d+) bit\)", info)
    bits = int(match[1]) if match else 0
    if not 2048 <= bits <= 4096 or bits % 8 or b"Exponent: 65537 (" not in info:
        raise ValueError("expected byte-aligned RSA 2048-4096, exponent 65537")
    der = subprocess.check_output(["openssl", "pkey", "-pubin", "-outform", "DER"], input=pem)
    # At these sizes OpenSSL's SPKI SEQUENCE has a four-byte header. Match
    # the AlgorithmIdentifier there (rsaEncryption + NULL), not in the modulus.
    rsa_encryption = bytes.fromhex("300d06092a864886f70d0101010500")
    if not der.startswith(b"\x30\x82") or not der.startswith(rsa_encryption, 4):
        raise ValueError("expected rsaEncryption, not RSA-PSS")
    print("RSA public key SHA-256:", hashlib.sha256(der).hexdigest())
    return pem


def image_crc(data):
    # elf2bin and OTA::ImageHash use a non-reflected CRC, unlike zlib.
    # Include both header words as zeros, not as the stored size and CRC.
    crc = 0xffffffff
    for byte in data[:0x1010] + bytes(8) + data[0x1018:]:
        crc ^= byte << 24
        for _ in range(8):
            crc = ((crc << 1) & 0xffffffff) ^ (0x04c11db7 if crc & 0x80000000 else 0)
    return crc


def check_image(data):
    if (not 0x1020 <= len(data) <= 1044464 or data[0] != 0xe9 or data[2] != 2 or
            data[0x1000] != 0xe9 or struct.unpack_from("<I", data, 0x1010)[0] != len(data)):
        raise ValueError("expected raw, unsigned esp12e dio firmware.bin")
    if image_crc(data) != struct.unpack_from("<I", data, 0x1014)[0]:
        raise ValueError("invalid elf2bin CRC32")
    return check_stamp(data)


def verify(signed, key):
    # Core 3.1.2 appends the PKCS#1 signature and its little-endian byte count.
    size = int.from_bytes(signed[-4:], "little")
    if not 256 <= size <= 512:
        raise ValueError("invalid core signing trailer")
    data = signed[:-size-4]
    check_image(data)
    with tempfile.TemporaryDirectory() as tmp:
        pub = Path(tmp) / "public.pem"
        pub.write_bytes(public_key(key))
        sig = Path(tmp) / "signature"
        sig.write_bytes(signed[-size-4:-4])
        subprocess.run(["openssl", "dgst", "-sha256", "-verify", str(pub),
                        "-sigopt", "rsa_padding_mode:pkcs1", "-signature", str(sig)],
                       input=data, check=True)
    return data


def sign(image, key):
    data = image.read_bytes()
    check_image(data)
    home = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
    signer = home / "packages/framework-arduinoespressif8266/tools/signing.py"
    # The offline signer is handed the private key path. Pin its code too.
    if hashlib.sha256(signer.read_bytes()).hexdigest() != "8c3fa02d2bbae80bc2b1363c7c4e248347aca91282103d3bece2de1a57099eb4":
        raise ValueError("expected ESP8266 core 3.1.2 signing.py")
    output = image.with_suffix(".signed.bin")
    with tempfile.TemporaryDirectory(dir=image.parent) as tmp:
        pub = Path(tmp) / "public.pem"
        pub.write_bytes(public_key(key, private=True))
        staged = Path(tmp) / "signed.bin"
        subprocess.run([sys.executable, "-I", str(signer), "--mode", "sign", "--bin", str(image),
                        "--privatekey", str(key), "--out", str(staged)], check=True, stderr=subprocess.DEVNULL)
        # signing.py can return zero without producing output. Never fall
        # back to a stale result or publish anything until OpenSSL verifies.
        if verify(staged.read_bytes(), pub) != data:
            raise ValueError("signed payload differs from input")
        os.link(staged, output)  # publish atomically, never overwrite another file
    print("Signed and verified:", output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path(".pio/build/core3/firmware.bin"))
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--key", type=Path, help="offline private RSA key path")
    action.add_argument("--verify", type=Path, metavar="PUBLIC_PEM", help="verify a signed image")
    action.add_argument("--check", action="store_true", help="only check the build stamp")
    args = parser.parse_args()
    try:
        if args.check:
            check_stamp(args.bin.read_bytes())
        elif args.verify:
            verify(args.bin.read_bytes(), args.verify)
        else:
            sign(args.bin, args.key)
    except FileExistsError:
        parser.error("signed output already exists; move it before signing again")
    except ValueError as err:
        parser.error(str(err))
    except (OSError, subprocess.CalledProcessError):
        parser.error("check the image, core tool, OpenSSL, output directory and RSA key")
