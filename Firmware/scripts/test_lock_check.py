# Tests for lock_check.py (the dependency lock). It is a PlatformIO extra_script: it runs at import with
# SCons's Import("env"), so each test runs it on a temporary project through a small stand-in for env.
#
#   cd Firmware && python3 -B -m unittest discover -s scripts -p 'test_*.py'

import contextlib, io, json, os, shutil, tempfile, unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "lock_check.py")
VENDORED = ["bootstrap.min.css", "bootstrap.min.js", "prism.min.js"]
VENDORED_TREES = ["lib/ESPAsyncTCP", "lib/asyncHTTPrequest"]


class FakePlatform:
    def __init__(self, packages):
        self.packages = packages

    def dump_used_packages(self):
        return [{"name": n, "version": "1.0.0"} for n in sorted(self.packages)]

    def get_package_dir(self, name):
        return self.packages[name]


class FakeEnv:
    def __init__(self, root, pioenv, lock_env=None):
        self.root, self.pioenv, self.lock_env = root, pioenv, lock_env
        self.packages = {"toolchain": os.path.join(root, "packages", "toolchain")}

    def subst(self, v):
        return {"$PROJECT_DIR": os.path.join(self.root, "Firmware"),
                "$PROJECT_WORKSPACE_DIR": os.path.join(self.root, "Firmware", ".pio"),
                "$PROJECT_LIBDEPS_DIR": os.path.join(self.root, "Firmware", ".pio", "libdeps"),
                "$PIOENV": self.pioenv}[v]

    def GetProjectOption(self, name, default):
        return self.lock_env or default

    def PioPlatform(self):
        return FakePlatform(self.packages)

    def Exit(self, code):
        raise SystemExit(code)


class LockCheck(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp()
        os.makedirs(os.path.join(self.root, "Firmware"))
        sd = os.path.join(self.root, "SD")
        os.makedirs(sd)
        for name in VENDORED:
            with open(os.path.join(sd, name), "w") as fh:
                fh.write(name)
        for name in VENDORED_TREES:
            os.makedirs(os.path.join(self.root, "Firmware", name, "src"))
            with open(os.path.join(self.root, "Firmware", name, "src", "a.cpp"), "w") as fh:
                fh.write(name)
        pkg = os.path.join(self.root, "packages", "toolchain")
        os.makedirs(pkg)
        with open(os.path.join(pkg, "package.json"), "w") as fh:
            json.dump({"version": "1.0.0"}, fh)
        for d in ("a", "b"):
            os.makedirs(os.path.join(self.root, "elsewhere", d))
            with open(os.path.join(self.root, "elsewhere", d, "tool"), "w") as fh:
                fh.write(d)
        os.symlink(os.path.join(self.root, "elsewhere", "a"), os.path.join(pkg, "bin"))

    def tearDown(self):
        shutil.rmtree(self.root)

    def run_check(self, pioenv="core3", lock_env=None, update=False):
        """Run lock_check.py; returns the exit code (0 when it passed) and what it wrote."""
        env = FakeEnv(self.root, pioenv, lock_env)
        out = io.StringIO()
        old = os.environ.pop("IOTAWATT_LOCK_UPDATE", None)
        if update:
            os.environ["IOTAWATT_LOCK_UPDATE"] = "1"
        try:
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                exec(compile(open(SCRIPT).read(), SCRIPT, "exec"), {"Import": lambda *a: None, "env": env})
            return 0, out.getvalue()
        except SystemExit as e:
            return e.code or 1, out.getvalue() + (e.code if isinstance(e.code, str) else "")
        finally:
            os.environ.pop("IOTAWATT_LOCK_UPDATE", None)
            if old is not None:
                os.environ["IOTAWATT_LOCK_UPDATE"] = old

    def lock(self):
        with open(os.path.join(self.root, "Firmware", "dependencies.lock")) as fh:
            return json.load(fh)

    def test_recorded_state_matches(self):
        self.assertEqual(self.run_check(update=True)[0], 0)
        code, text = self.run_check()
        self.assertEqual(code, 0, text)

    # B141: os.walk() neither descends nor lists a symlinked directory, so a package whose bin/ link was
    # pointed somewhere else still matched the lock.
    def test_symlinked_directory_moved(self):
        self.run_check(update=True)
        link = os.path.join(self.root, "packages", "toolchain", "bin")
        os.remove(link)
        os.symlink(os.path.join(self.root, "elsewhere", "b"), link)
        code, text = self.run_check()
        self.assertNotEqual(code, 0, "a moved symlinked directory matched the lock")
        self.assertIn("package toolchain", text)

    # B141: a vendored file listed in VENDORED but missing from the lock's "vendored" was never compared.
    def test_vendored_file_not_in_lock(self):
        self.run_check(update=True)
        lock = self.lock()
        del lock["vendored"]["prism.min.js"]
        with open(os.path.join(self.root, "Firmware", "dependencies.lock"), "w") as fh:
            json.dump(lock, fh)
        code, text = self.run_check()
        self.assertNotEqual(code, 0, "a vendored file the lock doesn't record passed")
        self.assertIn("SD/prism.min.js", text)

    # P0-6: the uploader transport is vendored and patched in Firmware/lib. An edit that bypasses the lock
    # (PATCHES.md says to record it) or a deleted library must fail the build.
    def test_vendored_tree_changed_or_missing(self):
        self.run_check(update=True)
        source = os.path.join(self.root, "Firmware", "lib", "asyncHTTPrequest", "src", "a.cpp")
        with open(source, "a") as fh:
            fh.write("// unrecorded patch")
        code, text = self.run_check()
        self.assertNotEqual(code, 0, "an unrecorded change to a vendored library passed")
        self.assertIn("vendored lib/asyncHTTPrequest: not the recorded content", text)
        shutil.rmtree(os.path.join(self.root, "Firmware", "lib", "ESPAsyncTCP"))
        code, text = self.run_check()
        self.assertIn("vendored lib/ESPAsyncTCP: missing", text)

    # B141: an update under core3_local (custom_lock_env = core3) recorded core3's entry from core3_local's
    # own library directory.
    def test_update_refuses_another_envs_entry(self):
        code, text = self.run_check(pioenv="core3_local", lock_env="core3", update=True)
        self.assertNotEqual(code, 0, "core3_local recorded core3's entry")
        self.assertIn("-e core3", text)
        self.assertFalse(os.path.exists(os.path.join(self.root, "Firmware", "dependencies.lock")))


if __name__ == "__main__":
    unittest.main()
