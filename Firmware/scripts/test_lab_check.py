"""Exercise the Xtensa routing scan without a toolchain."""
import struct
import unittest
from unittest.mock import patch

import lab_check as gate


WRITE = '_ZN16DedicatedSpiCard12writeSectorsEjPKhj'
READ = '_ZN16DedicatedSpiCard11readSectorsEjPhj'


class SectorCallers(unittest.TestCase):
    def test_branch_into_padding_decode(self):
        # The branch lands one byte into objdump's excw. Disassembling from
        # there puts the apparent direct transfer inside a movi (#118).
        for op in ('call0', 'j'):
            with self.subTest(op=op):
                dis = f'''4021acc0 <sample>:
4021ad31:\t3b7227\tbbci\ta2, 18, 4021ad70 <sample+0xb0>
4021ad6c:\t000306\tj\t4021ad7c <sample+0xbc>
4021ad6f:\t622100\texcw
4021ad72:\ta032c5\tcall0\t401bb0a0
4021ad75:\t20c005\t{op}\t4023b978 <{WRITE}>
4021ad78:\t623200\texcw
4023b978 <{WRITE}>:
'''
                aligned = '''4021ad70:\tc56221\tl32r\ta2, 4020c2f8
4021ad73:\t05a032\tmovi\ta3, 5
4021ad76:\t0020c0\tmemw
'''
                with patch.object(gate.subprocess, 'check_output', return_value=aligned):
                    self.assertEqual(gate.sector_callers('fw', dis, [], {})[WRITE], set())
                # A re-decode ending exactly at the transfer, or one with a
                # gap, cannot disprove it. Don't trust excw adjacency alone.
                for uncertain in ('4021ad70:\t1234\tmov.n\ta1, a2\n4021ad72:\ta032c5\tcall0\t401bb0a0',
                                  '4021ad73:\t05a032\tmovi\ta3, 5'):
                    with patch.object(gate.subprocess, 'check_output', return_value=uncertain):
                        self.assertEqual(gate.sector_callers('fw', dis, [], {})[WRITE], {'sample'})

    def test_false_indirect_load_and_real_nonadjacent_load(self):
        # In #109 a misaligned l32r hit a real literal for readSectors.
        dis = f'''4022aa78 <command>:
4022ab5b:\t1fed16\tbeqz\ta13, 4022ad5d <command+0x2e5>
4022ad59:\t009006\tj\t4022af9d <command+0x525>
4022ad5c:\tbfc500\texcw
4022ad5f:\t31fc\tbnez.n\ta1, 4022ad96 <command+0x31e>
4022ad61:\t56ff34\texcw
4022ad64:\t310542\tl8ui\ta4, a5, 49
4022ad67:\t10ff33\texcw
4022ad6a:\tc52021\tl32r\ta2, 4021c1ec
4022ad6d:\t101b00\tand\ta1, a11, a0
4022b000 <bypass>:
4022b000:\t10ff33\texcw
4022b003:\tc47a21\tl32r\ta2, 4021c1ec
4022b006:\t03ad\tmov.n\ta10, a3
4022b008:\t0002c0\tcallx0\ta2
4023b320 <{READ}>:
'''
        aligned = '''4022ad5d:\tfcbfc5\tcall0\t4022795c
4022ad60:\tff3431\tl32r\ta3, 4022aa30
4022ad63:\t054256\tbnez\ta2, 4022adbb
4022ad66:\tff3331\tl32r\ta3, 4022aa34
4022ad69:\t202110\tor\ta2, a1, a1
'''
        loads = [(0x4021c1ec, struct.pack('<I', 0x4023b320))]
        with patch.object(gate.subprocess, 'check_output', return_value=aligned):
            self.assertEqual(gate.sector_callers('fw', dis, loads, {})[READ], {'bypass'})

    def test_table_and_real_tail_jump_before_padding(self):
        dis = f'''40201000 <switcher>:
40201004:\t000086\tj\t40201020 <{WRITE}>
40201010:	f00d	ret.n
40201014 <bypass>:
40201014:\t000206\tj\t40201020 <{WRITE}>
40201017:\t622100\texcw
40201020 <{WRITE}>:
'''
        props = struct.pack('<6I', 0x40201000, 4, 2, 0x40201010, 2, 2)
        table = struct.pack('<3I', 0x40201000, 0x40201010, 0x40201000)
        loads = [(0x40201004, table)]
        self.assertEqual(gate.sector_callers('fw', dis, loads, {'switcher': props})[WRITE], {'bypass'})

    def test_valid_opcode_on_two_padding_bytes(self):
        # #121: orbc swallows the first byte of l32i. The resulting l32r
        # really does point to the raw prepare literal, but starts in addi.
        prepare = '_ZN7FsCache7prepareEjh'
        dis = f'''40253a74 <append>:
40253f6d:\t05c256\tbnez\ta2, 40253fcd <append+0x559>
40253fc8:\t001706\tj\t40254028 <append+0x5b4>
40253fcb:\t320000\torbc\tb0, b0, b0
40253fce:\t220921\tl32r\ta2, 4021c7f4
40253fd1:\t221ac1\tl32r\ta12, 4021c83c
40253fd4:\t320261\tl32r\ta6, 402207dc
402427e0 <{prepare}>:
'''
        aligned = '''40253fcd:\t092132\tl32i\ta3, a1, 36
40253fd0:\t1ac122\taddi\ta2, a1, 26
40253fd3:\t026122\ts32i\ta2, a1, 8
'''
        loads = [(0x4021c83c, struct.pack('<I', 0x402427e0))]
        with patch.object(gate.subprocess, 'check_output', return_value=aligned):
            self.assertEqual(gate.sector_callers('fw', dis, loads, {})[prepare], set())
            # Neither a legal opcode nor zero bytes alone justify dismissal.
            back_edge = '40253fe0:\tfffb46\tj\t40253fd1 <append+0x55d>\n'
            for uncertain in (dis.replace('320000', '320100'), dis.replace('40253fcd', '40253fd1'),
                              dis.replace('40254028', '40253fcb'), dis.replace('40254028', '40253fcc'),
                              dis.replace('40253fc8:', '40253fc7:'),
                              dis.replace('402427e0 <', back_edge + '402427e0 <')):
                self.assertEqual(gate.sector_callers('fw', uncertain, loads, {})[prepare], {'append'})
