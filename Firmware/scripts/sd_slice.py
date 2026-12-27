# Adapt build-local copies of the locked ESP8266SdFat units, never the SDK
# installation. Keep its reset, version check, addressing and timeouts. A
# runtime begin yields between ACMD41 polls with CS high; SdFat checks
# errorCode() (not the return from begin) before reading the partition.
from pathlib import Path
from typing import TYPE_CHECKING, Any
if TYPE_CHECKING:
    env: Any
else:
    Import("env")


def partition(env, src):
    # 3.1.2 computes two member pointers *before* checking for a failed
    # cache read. Check first, including when the recovery budget expires.
    text = src.read_text()
    for ptr, statement in (("mbr", "    MbrPart_t* mp = mbr->part"),
                           ("pbs", "  bpb = reinterpret_cast<BpbFat32_t*>(pbs->bpb)")):
        if text.count(statement) != 1:
            raise RuntimeError("unrecognized FatPartition.cpp: " + statement)
        indent = " " * (len(statement) - len(statement.lstrip()))
        text = text.replace(statement, f"{indent}if (!{ptr}) goto fail;\n" + statement)
    return generate(env, src, text)


def generate(env, src, text):
    out = Path(env.subst("$BUILD_DIR")) / src.name
    out.parent.mkdir(parents=True, exist_ok=True)
    if not out.exists() or out.read_text() != text:
        out.write_text(text)
    return out


def driver(env, src):
    text = src.read_text()

    def replace(old, new):
        nonlocal text
        if text.count(old) != 1:
            raise RuntimeError("unrecognized SdSpiCard.cpp: " + old)
        text = text.replace(old, new)

    replace('#include "SdSpiCard.h"', '#include "SdSpiCard.h"\n#include "sdSlice.h"\nuint32_t SdSlice::speed;')
    # CHECK_FLASH_PROGRAMMING is off. Charge the next command's busy wait
    # to the preceding CMD24. The dispatch deadline still wins, if present,
    # but only the card or a full timeout can settle that charge.
    replace("class Timeout {", "static bool programming;\nclass Timeout {")
    replace("    if (!waitReady(SD_CMD_TIMEOUT)", """    const bool ready = waitReady(programming ? SD_WRITE_TIMEOUT : SD_CMD_TIMEOUT);
    if (ready || !SdSlice::over()) programming = false;
    if (!ready""")
    replace("#if CHECK_FLASH_PROGRAMMING", "  programming = true;\n#if CHECK_FLASH_PROGRAMMING")
    replace("return (int16_t)(m_endTime", "return SdSlice::over() || (int16_t)(m_endTime")
    replace("  m_type = 0;", """  if (SdSlice::polling) {
    SdSlice::polling = false;
    spiStart();
    goto pollReady;
  }
  programming = false;  // never charge a new card for the last one
  m_type = 0;""")
    replace("  arg = type()", "pollReady:\n  arg = type()")
    # A responsive but slow ACMD41 says nothing about the data clock.
    data = "  spiSetSckSpeed(spiConfig.maxSck);"
    replace(data, data + "\n  SdSlice::dataClock = true;")
    replace("    if (i == SD_CMD0_RETRY)", "    if (SdSlice::over() || i == SD_CMD0_RETRY)")
    replace("    // check for timeout", """    if (SdSlice::active) {
      SdSlice::polling = !SdSlice::over();
      error(SD_CARD_ERROR_ACMD41);
      goto fail;  // spiStop(), no CS held across dispatches
    }
    // check for timeout""")
    # SHARED_SPI reactivates at each command. Zero during initialization
    # leaves the library's 400 kHz setting alone. Never raise a live rate.
    replace("    spiActivate();", """    if (SdSlice::speed) spiSetSckSpeed(SdSlice::speed);
    spiActivate();""")
    return generate(env, src, text)


def sliced_driver(env, node):
    src = Path(node.srcnode().get_abspath())
    out = driver(env, src)
    return env.Object(str(out), CPPPATH=env["CPPPATH"] + [str(src.parent), env.subst("$PROJECT_SRC_DIR")])


def guarded_partition(env, node):
    src = Path(node.srcnode().get_abspath())
    return env.Object(str(partition(env, src)), CPPPATH=env["CPPPATH"] + [str(src.parent)])


if env.get("PIOPLATFORM") == "native":
    if "IOTA_TEST_SDFAT" in env.get("CPPDEFINES", []):
        src = next(Path(p) / "FatLib/FatPartition.cpp" for p in env["CPPPATH"]
                   if str(p).endswith("ESP8266SdFat/src"))
        out = partition(env, src)
        spi = src.parent.parent / "SdCard/SdSpiCard.cpp"
        driver(env, spi)
        env.Append(CPPPATH=[str(out.parent), str(src.parent), str(spi.parent)])
else:
    env.AddBuildMiddleware(sliced_driver, "*/SdSpiCard.cpp")
    env.AddBuildMiddleware(guarded_partition, "*/FatPartition.cpp")
