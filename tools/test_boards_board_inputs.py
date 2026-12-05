"""New board inputs of tools/boards.py for a second Pixel SoC (split step A3): the optional fixed pstore window (board.json pstore_*), device_name,
the generic soc.json opt-in flags (soc_flag) and the wlan_seq.h source line. Every trunk header stays as it was; the opt-in cases run on a private copy
of the device/ and soc/ JSON (no file of the checkout is written)."""
import os
import shutil
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from tools import boards  # noqa: E402
from tools.test_boards_shim_hooks import TRUNK_BOARDS, boards_at, copy_tree, edit_json, gs101_soc_json  # noqa: E402

PSTORE = {"pstore_base": "0xfd3ff000", "pstore_size": "0x400000", "pstore_console_size": "0x200000"}
PSTORE_LINES = ["#define PSTORE_BASE 0xfd3ff000UL", "#define PSTORE_SIZE 0x400000UL", "#define PSTORE_CONSOLE_SIZE 0x200000UL"]


def read(path):
    with open(path) as f:
        return f.read()


class BoardInputs(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="board-inputs-")
        copy_tree(self.tmp)
        self.bluejay_json = os.path.join(self.tmp, "device", "google", "bluejay", "board.json")

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_trunk_headers_have_no_pstore_window(self):
        for board in boards.BOARDS:
            self.assertNotIn("PSTORE_", boards.c_header(board), board)

    def test_pstore_window_adds_three_lines_before_the_mpidrs(self):
        real = boards.c_header("bluejay").splitlines()
        edit_json(self.bluejay_json, **PSTORE)
        with boards_at(self.tmp):
            got = boards.c_header("bluejay").splitlines()
            for b in boards.BOARDS:
                if b != "bluejay":
                    self.assertNotIn("PSTORE_", boards.c_header(b), b)
        i = got.index(PSTORE_LINES[0])
        self.assertEqual(got[i:i + 3], PSTORE_LINES)
        self.assertEqual(got[:i] + got[i + 3:], real)
        self.assertTrue(got[i + 3].startswith("#define BOARD_MPIDR_0 "), got[i + 3])

    def test_pstore_window_refusals(self):
        bad = ({"pstore_base": "0xfd3ff000"},                                       # not all three
               dict(PSTORE, pstore_console_size="0x800000"),                         # console larger than the window
               dict(PSTORE, pstore_base="0xfd3ff800"),                               # not page-aligned
               dict(PSTORE, pstore_size=0))
        for kv in bad:
            saved = read(self.bluejay_json)
            edit_json(self.bluejay_json, **kv)
            with boards_at(self.tmp):
                with self.assertRaisesRegex(ValueError, "pstore"):
                    boards.c_header("bluejay")
            with open(self.bluejay_json, "w") as f:
                f.write(saved)

    def test_device_name_is_board_json_name(self):
        self.assertEqual(boards.device_name("bluejay"), "Pixel 6a")
        edit_json(self.bluejay_json, name="Test Phone")
        with boards_at(self.tmp):
            self.assertEqual(boards.device_name("bluejay"), "Test Phone")

    def test_soc_flags_follow_the_shim_hooks_rules(self):
        saved = {p: read(p) for p in (gs101_soc_json(self.tmp), self.bluejay_json)}
        for key in boards.SOC_FLAGS:
            for p, text in saved.items():		# back to the checkout's JSON
                with open(p, "w") as f:
                    f.write(text)
            for board in TRUNK_BOARDS:
                self.assertIs(boards.soc_flag(board, key), False, (board, key))
            edit_json(gs101_soc_json(self.tmp), **{key: True})
            with boards_at(self.tmp):
                self.assertIs(boards.soc_flag("bluejay", key), True, key)
                self.assertIs(boards.soc_flag("sweet", key), False, key)
            edit_json(gs101_soc_json(self.tmp), **{key: 1})
            with boards_at(self.tmp):
                with self.assertRaisesRegex(ValueError, "must be true or false"):
                    boards.soc_flag("bluejay", key)
            edit_json(gs101_soc_json(self.tmp), **{key: False})
            edit_json(self.bluejay_json, **{key: True})
            with boards_at(self.tmp):
                with self.assertRaisesRegex(ValueError, "soc.json key"):
                    boards.soc_flag("bluejay", key)

    def test_get_prints_every_soc_flag(self):
        # shim/build.sh reads shim_hooks, payload_in_image and usb_hs_only through `boards.py BOARD --get KEY`: 0 on trunk, 1 when opted in
        import subprocess
        script = os.path.join(self.tmp, "tools", "boards.py")
        for key in boards.SOC_FLAGS:
            for board in TRUNK_BOARDS:
                out = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "boards.py"), board, "--get", key],
                                     capture_output=True, text=True)
                self.assertEqual((out.returncode, out.stdout), (0, "0\n"), (board, key, out.stderr))
            edit_json(gs101_soc_json(self.tmp), **{key: True})
            out = subprocess.run([sys.executable, "-I", script, "bluejay", "--get", key], capture_output=True, text=True)
            self.assertEqual((out.returncode, out.stdout), (0, "1\n"), (key, out.stderr))
            edit_json(gs101_soc_json(self.tmp), **{key: "yes"})
            out = subprocess.run([sys.executable, "-I", script, "bluejay", "--get", key], capture_output=True, text=True)
            self.assertNotEqual(out.returncode, 0, key)
            self.assertIn("must be true or false", out.stderr, key)
            edit_json(gs101_soc_json(self.tmp), **{key: False})

    def test_wlan_seq_source_line(self):
        path = os.path.join(ROOT, boards.soc_dir("bluejay"), "wlan_seq.json")
        import json
        with open(path) as f:
            doc = json.load(f)
        first = boards.wlan_seq_header("bluejay").splitlines()[0]
        self.assertEqual(first, "/* Generated from soc/google/gs101/wlan_seq.json by tools/boards.py; do not edit. Plain integers only (no pointers). */")
        self.assertEqual(boards.wlan_seq_render(doc), boards.wlan_seq_header("bluejay"))		# the audit's relative-path call: same text
        other = os.path.join(ROOT, "soc", "google", "gs999", "wlan_seq.json")
        self.assertIn("Generated from soc/google/gs999/wlan_seq.json ", boards.wlan_seq_render(doc, other).splitlines()[0])


if __name__ == "__main__":
    unittest.main()
