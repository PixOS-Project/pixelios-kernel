"""New board inputs of tools/mkpayload.py for a second Pixel SoC (split step A3): --board takes every board of tools/boards.py, and the ADT RAM range may
span physically adjacent board.json dram_banks (banks_cover). The board.json case runs on a private copy of the device/ and soc/ JSON (no file of the
checkout is written)."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from tools import adt, boards, mkadt, mkpayload  # noqa: E402
from tools.test_boards_shim_hooks import boards_at, copy_tree, edit_json  # noqa: E402

GIB = 1 << 30


def synthetic_kernel(path):
    """Smallest Mach-O mkpayload accepts (as tools/test_mkwlancred.py): one __TEXT segment, LC_UNIXTHREAD, the boot-line tag, no chained fixups."""
    vm = 0xfffffff007004000
    seg = struct.pack("<II16s4Q4I", 0x19, 72, b"__TEXT", vm, 0x4000, 0, 0x1000, 7, 5, 0, 0)
    thr = struct.pack("<IIII", 0x5, 16 + 272, 6, 68) + bytes(8 * 32) + struct.pack("<Q", vm + 0x100) + bytes(8)
    hdr = struct.pack("<8I", 0xfeedfacf, 0x0100000c, 0, 2, 2, len(seg) + len(thr), 0, 0)
    buf = bytearray(0x1000)
    buf[:len(hdr) + len(seg) + len(thr)] = hdr + seg + thr
    buf[0x200:0x200 + len(mkpayload.KERNEL_TAG)] = mkpayload.KERNEL_TAG
    with open(path, "wb") as f:
        f.write(bytes(buf))


class BanksCover(unittest.TestCase):
    def test_adjacent_banks_form_one_range(self):
        banks = [(0x80000000, 2 * GIB), (0x880000000, 2 * GIB), (0x900000000, 2 * GIB)]
        self.assertTrue(mkpayload.banks_cover(banks, 0x880000000, 4 * GIB))
        self.assertTrue(mkpayload.banks_cover(list(reversed(banks)), 0x8C0000000, 3 * GIB))
        self.assertTrue(mkpayload.banks_cover(banks, 0x880000000, GIB))

    def test_gaps_and_overruns_are_refused(self):
        banks = [(0x80000000, 2 * GIB), (0x880000000, 2 * GIB), (0x900000000, 2 * GIB)]
        self.assertFalse(mkpayload.banks_cover(banks, 0x80000000, 4 * GIB))		# 0x100000000..0x880000000 is no DRAM
        self.assertFalse(mkpayload.banks_cover(banks, 0x880000000, 4 * GIB + 0x4000))
        self.assertFalse(mkpayload.banks_cover(banks, 0x700000000, GIB))
        self.assertFalse(mkpayload.banks_cover([], 0x880000000, 0x4000))


class PayloadInputs(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="mkpayload-inputs-")
        self.kernel, self.adt = (os.path.join(self.tmp, n) for n in ("kernel", "A.adt"))
        synthetic_kernel(self.kernel)
        with open(self.adt, "wb") as f:
            f.write(adt.serialize(mkadt.build(seed=b"\0" * 64, board="bluejay")))
        copy_tree(os.path.join(self.tmp, "tree"))

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_board_choices_are_the_boards(self):
        out = os.path.join(self.tmp, "p.bin")
        r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "mkpayload.py"), self.kernel, self.adt, out, "--board", "nosuchboard"],
                           capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 2)
        self.assertIn("invalid choice", r.stderr)
        for board in boards.BOARDS:		# argparse lists the choices: every board of tools/boards.py
            self.assertIn(board, r.stderr.split("choose from", 1)[1])

    def test_adt_range_across_adjacent_banks(self):
        """bluejay's high range listed as two adjacent 2 GiB banks (as the phone reports them, board.json notes.dram_banks): the 4 GiB ADT range of
        xnu_ram spans both and is accepted; with a hole between the banks it is refused."""
        plain, _ = mkpayload.build(self.kernel, self.adt, "debug=0x8", board="bluejay")
        bj = os.path.join(self.tmp, "tree", "device", "google", "bluejay", "board.json")
        edit_json(bj, dram_banks=[["0x80000000", "0x80000000"], ["0x880000000", "0x80000000"], ["0x900000000", "0x80000000"]])
        with boards_at(os.path.join(self.tmp, "tree")):
            split, _ = mkpayload.build(self.kernel, self.adt, "debug=0x8", board="bluejay")
        self.assertEqual(split, plain)
        edit_json(bj, dram_banks=[["0x80000000", "0x80000000"], ["0x880000000", "0x80000000"], ["0x904000000", "0x80000000"]])
        with boards_at(os.path.join(self.tmp, "tree")):
            with self.assertRaisesRegex(SystemExit, "does not fit board bluejay"):
                mkpayload.build(self.kernel, self.adt, "debug=0x8", board="bluejay")

if __name__ == "__main__":
    unittest.main()
