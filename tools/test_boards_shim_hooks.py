"""The board-hooks opt-in (shim/soc_hooks.h): tools/boards.py emits `#define SOC_SHIM_HOOKS 1` into board_config.h and
`--get shim_hooks` prints 1 only for a board whose soc.json sets "shim_hooks": true; every other header stays as it was.
The opt-in cases run on a private copy of the device/ and soc/ JSON (no file of the checkout is written)."""
import contextlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from tools import boards  # noqa: E402

HOOK_LINE = "#define SOC_SHIM_HOOKS 1"
# The boards that were on main before any SoC opted into a flag: their headers and flags must stay as they were. A board that
# comes with its own hook SoC is not one of them, so the checks below name these instead of iterating over every board.
TRUNK_BOARDS = ("bluejay", "sweet")


def copy_tree(dst):
    """device/*/*/board.json, soc/*/*/soc.json and tools/boards.py of the checkout, at the same paths under dst."""
    for rel in ("device", "soc"):
        for d, _, files in os.walk(os.path.join(ROOT, rel)):
            for f in files:
                if f in ("board.json", "soc.json"):
                    out = os.path.join(dst, os.path.relpath(d, ROOT))
                    os.makedirs(out, exist_ok=True)
                    shutil.copy2(os.path.join(d, f), out)
    os.makedirs(os.path.join(dst, "tools"))
    shutil.copy2(os.path.join(ROOT, "tools", "boards.py"), os.path.join(dst, "tools"))


def edit_json(path, **kv):
    with open(path) as f:
        doc = json.load(f)
    doc.update(kv)
    with open(path, "w") as f:
        json.dump(doc, f, indent=2)


@contextlib.contextmanager
def boards_at(root):
    """boards.py's module state pointed at root for the duration, restored after."""
    saved = (boards.ROOT, boards._DEVICES, boards.BOARDS)
    try:
        boards.ROOT = root
        boards._DEVICES = boards.load_devices(root)
        boards.BOARDS = {name: v[3] for name, v in boards._DEVICES.items()}
        yield
    finally:
        boards.ROOT, boards._DEVICES, boards.BOARDS = saved


def gs101_soc_json(root):
    return os.path.join(root, "soc", "google", "gs101", "soc.json")


class ShimHooksFlag(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="shim-hooks-")
        copy_tree(self.tmp)

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_trunk_boards_have_no_hooks(self):
        # no trunk SoC opts in: no trunk header carries the macro and --get prints 0
        for board in TRUNK_BOARDS:
            self.assertFalse(boards.shim_hooks(board), board)
            self.assertNotIn("SOC_SHIM_HOOKS", boards.c_header(board), board)
        out = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "boards.py"), "bluejay", "--get", "shim_hooks"],
                             capture_output=True, text=True, cwd=self.tmp)
        self.assertEqual((out.returncode, out.stdout), (0, "0\n"), out.stderr)

    def test_copy_without_key_is_byte_identical(self):
        # the copied tree (no key anywhere) renders exactly the checkout's headers
        real = {b: boards.c_header(b) for b in boards.BOARDS}
        with boards_at(self.tmp):
            self.assertEqual({b: boards.c_header(b) for b in boards.BOARDS}, real)

    def test_opt_in_adds_the_hook_lines_after_the_soc_macros(self):
        # SOC_SHIM_HOOKS and the SoC's USB_BASE (gs101's soc.json usb_base here), nothing else
        real = boards.c_header("bluejay").splitlines()
        edit_json(gs101_soc_json(self.tmp), shim_hooks=True)
        with boards_at(self.tmp):
            self.assertTrue(boards.shim_hooks("bluejay"))
            hooked = boards.c_header("bluejay").splitlines()
            other = [b for b in TRUNK_BOARDS if boards._DEVICES[b][2]["soc"] != "google/gs101"]
            for b in other:
                self.assertNotIn("SOC_SHIM_HOOKS", boards.c_header(b), b)
        self.assertEqual(hooked.count(HOOK_LINE), 1)
        i = hooked.index(HOOK_LINE)
        self.assertEqual(hooked[i + 1], "#define USB_BASE 0x11110000UL")
        self.assertEqual(hooked[:i] + hooked[i + 2:], real)
        self.assertTrue(hooked[i - 1].startswith("#define SOC_"), hooked[i - 1])
        self.assertFalse(hooked[i + 2].startswith("#define SOC_"), hooked[i + 2])
        out = subprocess.run([sys.executable, "-I", os.path.join(self.tmp, "tools", "boards.py"), "bluejay", "--get", "shim_hooks"],
                             capture_output=True, text=True, cwd=ROOT)
        self.assertEqual((out.returncode, out.stdout), (0, "1\n"), out.stderr)

    def test_false_is_the_same_as_absent(self):
        real = boards.c_header("bluejay")
        edit_json(gs101_soc_json(self.tmp), shim_hooks=False)
        with boards_at(self.tmp):
            self.assertFalse(boards.shim_hooks("bluejay"))
            self.assertEqual(boards.c_header("bluejay"), real)

    def test_non_bool_values_are_refused(self):
        for bad in ("true", 1, 0, "1", None, [True], {"on": True}):
            edit_json(gs101_soc_json(self.tmp), shim_hooks=bad)
            with boards_at(self.tmp):
                with self.assertRaisesRegex(ValueError, "must be true or false"):
                    boards.shim_hooks("bluejay")
                with self.assertRaisesRegex(ValueError, "must be true or false"):
                    boards.c_header("bluejay")
            out = subprocess.run([sys.executable, "-I", os.path.join(self.tmp, "tools", "boards.py"), "bluejay", "--get", "shim_hooks"],
                                 capture_output=True, text=True, cwd=self.tmp)
            self.assertNotEqual(out.returncode, 0, bad)
            self.assertIn("must be true or false", out.stderr)
            self.assertEqual(out.stdout, "")

    def test_board_json_may_not_set_it(self):
        for v in (True, False):
            edit_json(os.path.join(self.tmp, "device", "google", "bluejay", "board.json"), shim_hooks=v)
            with boards_at(self.tmp):
                with self.assertRaisesRegex(ValueError, "soc.json key"):
                    boards.shim_hooks("bluejay")
                with self.assertRaisesRegex(ValueError, "soc.json key"):
                    boards.c_header("bluejay")
            out = subprocess.run([sys.executable, "-I", os.path.join(self.tmp, "tools", "boards.py"), "bluejay", "--get", "shim_hooks"],
                                 capture_output=True, text=True, cwd=self.tmp)
            self.assertNotEqual(out.returncode, 0)
            self.assertIn("soc.json key", out.stderr)


if __name__ == "__main__":
    unittest.main()
