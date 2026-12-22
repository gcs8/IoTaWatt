# Tests for recovery_page.py, which joins ../recovery into the page the firmware embeds.
#
#   cd Firmware && python3 -B -m unittest discover -s scripts -p 'test_*.py'

import base64, gzip, hashlib, os, re, runpy, shutil, tempfile, unittest
from pathlib import Path

HERE = Path(os.path.abspath(__file__)).parent
MODULE = runpy.run_path(str(HERE / "recovery_page.py"))


class RecoveryPageTests(unittest.TestCase):
    def test_document_is_self_contained(self):
        page, csp = MODULE["page"]()
        text = page.decode()
        for tag in ("script type=\"module\"", "style"):
            blocks = re.findall("<%s>(.*?)</%s>" % (tag, tag.split()[0]), text, re.S)
            self.assertEqual(len(blocks), 1)
            digest = base64.b64encode(hashlib.sha256(blocks[0].encode()).digest()).decode()
            self.assertIn("'sha256-%s'" % digest, csp)
        found = re.search(r"\bsrc=|@import|\burl\(|\bstyle=|\bon\w+=\"|(?m:^(?:import|export)\b)", text)
        self.assertIsNone(found, found)
        self.assertEqual(re.findall(r'<link [^>]*href="([^"]*)"', text), ["data:,"])
        self.assertNotRegex(csp, r"unsafe|https?:|\*|script-src[^;]*'self'")
        self.assertFalse("type=\"password\"" in text)
        self.assertLessEqual(len(gzip.compress(page, mtime=0)), 16 * 1024)

    def test_library(self):
        library = MODULE["library"]()
        self.assertLessEqual(len(gzip.compress(library, mtime=0)), 4 * 1024)
        names = set(re.findall(r"(?m)^export (?:async function|function|const) (\w+)", library.decode()))
        self.assertLessEqual({"info", "get", "send", "poll", "live", "auth", "login", "loadConfig", "saveConfig",
                              "upload", "remove", "list"}, names)
        page = MODULE["page"]()[0].decode()
        self.assertFalse("failed to start" in page)            # theme-only code stays out
        self.assertTrue("function saveConfig" in page)

    def test_unexpected_sources_stop_the_build(self):
        for name, old, new in (("recovery.js", "import {", "import extra from '/x.js';\nimport {"),
                               ("recovery.js", "running = work(", "import '/x.js';\nrunning = work("),
                               ("recovery.js", "// ---- Health", "const x = '</script>';\n// ---- Health"),
                               ("recovery.css", ":root", "/*</style>*/ :root"),
                               ("index.htm", 'src="recovery.js"', 'src="other.js"'),
                               ("steadfast-api.v1.js", "//#endregion", "")):
            with self.subTest(name=name, new=new), tempfile.TemporaryDirectory() as tmp:
                folder = Path(tmp) / "recovery"
                shutil.copytree(MODULE["FOLDER"], folder)
                source = (folder / name).read_text()
                self.assertIn(old, source)
                changed = source.replace("\n" + old, "\n" + new, 1) if "\n" + old in source else source.replace(old, new, 1)
                (folder / name).write_text(changed)
                with self.assertRaises(ValueError):
                    MODULE["page"](folder)


if __name__ == "__main__":
    unittest.main()
