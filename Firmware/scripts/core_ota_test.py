Import("env")
# CI builds core3 first. Compile the actual pinned end() method unchanged
# against the host flash/eboot boundary; native-only developers need no SDK.
import hashlib
import json
import os
from pathlib import Path

if os.environ.get("IOTA_CORE_TEST") == "1":
    home = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
    source = home / "packages/framework-arduinoespressif8266/cores/esp8266/Updater.cpp"
    raw = source.read_bytes()
    if hashlib.sha256(raw).hexdigest() != "b83b2ab4f5e3bee7eb7a558260f0ad6c9d9cec64c3c2b2188df8d87872a8ce0e":
        raise SystemExit("core OTA test requires the locked 3.1.2 Updater.cpp")
    text = raw.decode()
    method = text[text.index("bool UpdaterClass::end("):text.index("bool UpdaterClass::_writeBuffer(")]
    work = Path(env.subst("$PROJECT_WORKSPACE_DIR"))
    image = (work / "build/core3/firmware.bin").resolve(strict=True)
    script = Path(env.subst("$PROJECT_DIR/scripts/sign_release.py")).resolve(strict=True)
    out = work / "generated/core_ota"
    out.mkdir(parents=True, exist_ok=True)
    header = f"#define CORE_IMAGE {json.dumps(str(image))}\n#define CORE_SIGNER {json.dumps(str(script))}\n"
    (out / "core_end.inc").write_text(header + method)
    env.Append(CPPPATH=[str(out)], CPPDEFINES=["IOTA_CORE_TEST"])
    print("core OTA test: using pinned UpdaterClass::end() and core3 firmware.bin")
