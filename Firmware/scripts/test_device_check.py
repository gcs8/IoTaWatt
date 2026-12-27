"""Exercise compiler output and the SCons size action without a toolchain."""
import contextlib
import io
import os
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest.mock import MagicMock, patch

import device_check as gate


class DeviceCheck(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.enterContext(contextlib.chdir(self.root))
        self.enterContext(patch.object(gate, 'HERE', self.root))
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))
        Path('IotaWatt').mkdir()
        Path('IotaWatt/a.cpp').write_text('run();\nrun();\n')
        self.site = 'IotaWatt/a.cpp:1:4: warning: check\n'
        self.log = 'Compiling a.cpp\nSUCCESS\n'
        Path('warnings.txt').write_text('IotaWatt/a.cpp: check | run();\n')
        Path('stack.txt').write_text('528 static IotaWatt/a.cpp: A::~A()\n')
        Path('recursive.txt').write_text('IotaWatt/a.cpp: A::~A()\n')
        Path('src').mkdir()
        Path('src/a.o').touch()
        Path('src/a.su').write_text('IotaWatt/a.cpp:1:1:A::~A()\t528\tstatic\n')
        Path('src/a.ci').write_text(
            'node: { title: "_ZN1AD2Ev" label: "A::~A()\\nIotaWatt/a.cpp:1:1" }\n'
            'node: { title: "_ZN1AD2Ev" label: "A::~A()\\nIotaWatt/a.h:2:1" }\n'
            'edge: { sourcename: "_ZN1AD2Ev" targetname: "_ZN1AD1Ev" }\n')

    def test_exact_first_party_sites(self):
        gate.check(self.root, self.log + self.site * 2 + 'lib/ESPAsyncTCP/x:1: warning: vendor')
        with self.assertRaisesRegex(SystemExit, 'new warning'):
            gate.check(self.root, self.log + self.site + self.site.replace(':1:', ':2:'))
        with self.assertRaisesRegex(SystemExit, 'stale warning'):
            gate.check(self.root, self.log + 'vendor/x:1: warning: other')

    def test_empty_parser_and_cached_build(self):
        with self.assertRaisesRegex(ValueError, 'fresh'):
            gate.check(self.root, 'SUCCESS\n' + self.site)
        Path('warnings.txt').write_text('')
        with self.assertRaisesRegex(SystemExit, 'no warning'):
            gate.check(self.root, self.log)

    def test_frame_growth_and_destructor_alias(self):
        Path('recursive.txt').write_text('')
        Path('stack.txt').write_text('512 static IotaWatt/a.cpp: A::~A()\n')
        with self.assertRaises(SystemExit) as failed:
            gate.check(self.root, self.log + self.site)
        self.assertIn('stack: 528', str(failed.exception))
        self.assertIn('new recursion: IotaWatt/a.cpp: A::~A()', str(failed.exception))

    def test_recursive_frames_need_measurements_even_below_512(self):
        Path('stack.txt').write_text('16 static IotaWatt/a.cpp: A::~A()\n')
        Path('src/a.su').write_text('IotaWatt/a.cpp:1:1:A::~A()\t32\tstatic\n')
        with self.assertRaisesRegex(SystemExit, 'stack: 32'):
            gate.check(self.root, self.log + self.site)
        Path('src/a.su').write_text('IotaWatt/a.cpp:1:1:other()\t528\tstatic\n')
        with self.assertRaisesRegex(SystemExit, 'unmeasured recursion'):
            gate.check(self.root, self.log + self.site)

    def test_truncated_symbol_uses_matching_graph_location(self):
        Path('src/a.su').write_text('umm_local.c:273:23:)\t64\tdynamic\n')
        Path('src/a.ci').write_text('node: { title: "umm_info_safe_printf_P" label: ")\\numm_local.c:273:23" }\n')
        self.assertEqual({'dynamic umm_local.c: umm_info_safe_printf_P': 64}, gate.frames(self.root))
        Path('src/a.ci').write_text('')
        with self.assertRaises(ValueError):
            gate.frames(self.root)


class SizeCheck(unittest.TestCase):
    def setUp(self):
        self.env = MagicMock()
        self.env.GetProjectOption.side_effect = lambda name, default: default
        self.action = runpy.run_path(str(Path(__file__).with_name('size_check.py')),
                                     init_globals={'Import': lambda _: None, 'env': self.env})
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.build = Path(tmp.name)
        (self.build / 'ld').mkdir()
        (self.build / 'ld/local.eagle.app.v6.common.ld').write_text('iram1_0_seg : org = 0x40100000, len = 0x8000\n')
        self.enterContext(patch.dict(os.environ, GITHUB_STEP_SUMMARY=''))
        self.output = self.enterContext(contextlib.redirect_stdout(io.StringIO()))

    def test_iram_literal_crosses_limit(self):
        check = self.action['check_iram']
        sections = ['.text 400 0', '.text1 30074 400', '.irom0.text 800000 0', '.text12 5000 0']
        self.assertFalse(check(sections, self.build))
        self.assertIn('WARNING:', self.output.getvalue())
        self.assertTrue(check(sections + ['.lit4 1 30474'], self.build))
        self.assertIn('ERROR:', self.output.getvalue())

    @patch('subprocess.run')
    def test_unsupported_board_and_percent_limits(self, run):
        self.env.subst.return_value = str(self.build / 'firmware.elf')
        opts = {'SIZEPROGREGEXP': r'^\.text (\d+)', 'SIZEDATAREGEXP': r'^\.data (\d+)', 'ENV': {}}
        self.env.__getitem__.side_effect = opts.__getitem__
        for flash, ram, expected in ((85, 55, 0), (86, 55, 1), (85, 56, 1)):
            run.return_value.stdout = f'.text {flash} 0\n.text1 1 0\n.data {ram} 0\n'
            for board in ({}, {'upload.maximum_size': 100}, {'upload.maximum_ram_size': 100}):
                self.env.BoardConfig.return_value = board
                self.assertEqual(1, self.action['size_check'](None, None, self.env))
            self.env.BoardConfig.return_value = {'upload.maximum_size': 100, 'upload.maximum_ram_size': 100}
            self.assertEqual(expected, self.action['size_check'](None, None, self.env))
