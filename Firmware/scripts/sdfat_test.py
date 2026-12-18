# Only the SdFat differential suite compiles the real library. It checks HostSdCard against the pinned
# core 3.1.2 ESP8266SdFat, unchanged, on the host. Native-only developers need no SDK: without it the
# suite is ignored. CI builds core3 first and sets IOTA_CORE_TEST=1, which makes these sources mandatory.
Import("env")
import hashlib
import os
from pathlib import Path

if env.get("PIOTEST_RUNNING_NAME", "") == "test_sdfat_diff":
    home = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
    source = home / "packages/framework-arduinoespressif8266/libraries/ESP8266SdFat/src"
    if source.is_dir() or os.environ.get("IOTA_CORE_TEST") == "1":
        # sha256sum <files below> | sha256sum (two spaces, one file per line), core 3.1.2.
        names = ["SdFatConfig.h"]
        names += ["FatLib/" + n for n in (
            "FatDbg.cpp FatFile.cpp FatFile.h FatFileLFN.cpp FatFilePrint.cpp FatFileSFN.cpp FatFormatter.cpp "
            "FatFormatter.h FatLib.h FatName.cpp FatPartition.cpp FatPartition.h FatVolume.cpp FatVolume.h").split()]
        names += ["common/" + n for n in (
            "ArduinoFiles.h BlockDevice.h BlockDeviceInterface.h CPPLINT.cfg CompileDateTime.h DebugMacros.h "
            "FmtNumber.cpp FmtNumber.h FsApiConstants.h FsCache.cpp FsCache.h FsDateTime.cpp FsDateTime.h "
            "FsName.cpp FsName.h FsStructs.cpp FsStructs.h FsUtf.cpp FsUtf.h SysCall.h upcase.cpp upcase.h").split()]
        manifest = hashlib.sha256()
        for name in sorted(names):
            digest = hashlib.sha256((source / name).read_bytes()).hexdigest()
            manifest.update(f"{digest}  {name}\n".encode())
        if manifest.hexdigest() != "6ec4bf210df2fbaa6c936d0b3b73ae971bff37a0142877ea528b1772afe04e3e":
            raise SystemExit("the SdFat differential test requires the locked 3.1.2 ESP8266SdFat sources")
        env.Append(CPPPATH=[str(source)], CPPDEFINES=["IOTA_TEST_SDFAT"])
