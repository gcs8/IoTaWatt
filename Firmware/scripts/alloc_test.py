# Only the nested alloc suites link the interposer. Keep normal ASan malloc/new
# interception and existing suite-specific overrides intact everywhere else.
Import("env")
import hashlib
import os
from pathlib import Path

if env.get("PIOTEST_RUNNING_NAME", "").startswith("alloc/"):
    calls = ("malloc", "realloc", "free", "calloc", "strdup")
    env.Append(CCFLAGS=["-fno-builtin-" + name for name in calls],
               LINKFLAGS=["-Wl,--wrap=" + name for name in calls])
    if env["PIOTEST_RUNNING_NAME"] == "alloc/test_transport":
        # The vendored uploader transport over a fake raw lwIP (P0-6). native ignores both libraries
        # (lib_ignore), so their sources are #included by the test; the fake shadows lwIP's headers.
        project = Path(env.subst("$PROJECT_DIR"))
        env.Prepend(CPPPATH=[str(project / d) for d in
                             ("test/alloc/test_transport/fake", "lib/ESPAsyncTCP/src", "lib/asyncHTTPrequest/src")])
    home = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
    source = home / "packages/framework-arduinoespressif8266/cores/esp8266/umm_malloc"
    if source.is_dir() or os.environ.get("IOTA_CORE_TEST") == "1":
        # sha256sum <files below> | sha256sum, core 3.1.2. No SDK install for
        # native-only developers. CI builds core3 first and requires this path.
        manifest = hashlib.sha256()
        files = ("LICENSE Notes.h dbglog/dbglog.h umm_malloc.cpp umm_malloc.h umm_malloc_cfg.h "
                 "umm_local.h umm_local.c umm_integrity.c umm_info.c umm_poison.c")
        for name in files.split():
            digest = hashlib.sha256((source / name).read_bytes()).hexdigest()
            manifest.update(f"{digest}  {name}\n".encode())
        if manifest.hexdigest() != "1c5f7705a592c4eb0664be50798995d40f7643ed3a2d7b3038ca5521eba8ea9a":
            raise SystemExit("allocator tests require the locked 3.1.2 umm_malloc sources")
        env.Append(CPPPATH=[str(source)], CPPDEFINES=["IOTA_TEST_UMM"])