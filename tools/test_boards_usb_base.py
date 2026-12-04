"""USB_BASE from board data (tools/boards.py _usb_base_macro, shim/usbprobe.h, shim/usbgadget.c): a shim_hooks SoC gets its own DWC3 window
(soc.json usb_base) and no read of the gs101 USB PHY / PMU words; every trunk header and every trunk object stays as it was, because the
built-in window of shim/usbprobe.h is exactly gs101's soc.json usb_base. The opt-in cases run on a private copy of the device/ and soc/ JSON."""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from tools import boards  # noqa: E402
from tools.test_boards_shim_hooks import boards_at, copy_tree, edit_json, gs101_soc_json  # noqa: E402

# The boards on main before any SoC opted into shim_hooks: their headers must keep the built-in window (no USB_BASE).
TRUNK_BOARDS = ("bluejay", "sweet")
USBPROBE_H = os.path.join(ROOT, "shim", "usbprobe.h")


def read(path):
    with open(path) as f:
        return f.read()


def expand(macros, extra=()):
    """Preprocess shim/usbprobe.h with -D extra and return {macro: expansion} for the names asked (None = not defined)."""
    src = '#include "usbprobe.h"\n' + "".join(f"#ifdef {m}\nVAL_{m} = {m}\n#else\nVAL_{m} = NONE\n#endif\n" for m in macros)
    out = subprocess.run(["gcc", "-E", "-P", "-I", os.path.join(ROOT, "shim"), *[f"-D{d}" for d in extra], "-x", "c", "-"],
                         input=src, capture_output=True, text=True, check=True).stdout
    got = dict(re.findall(r"^VAL_(\w+) = (.*)$", out, re.M))
    return {m: (None if got[m] == "NONE" else got[m].strip()) for m in macros}


class UsbBase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="usb-base-")
        copy_tree(self.tmp)

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_builtin_window_is_gs101_usb_base(self):
        # the shim's fallback, the boards.py constant and gs101's soc.json value agree, so gs101 needs no USB_BASE in its header
        self.assertEqual(boards.BOARDS["bluejay"]["usb_base"], boards.USB_BASE_BUILTIN)
        self.assertIn("#define USBPROBE_DWC3_BASE\t\t0x%XUL" % boards.USB_BASE_BUILTIN, read(USBPROBE_H))

    def test_trunk_headers_have_no_usb_base(self):
        for board in TRUNK_BOARDS:
            self.assertNotIn("USB_BASE", boards.c_header(board), board)

    def test_usbprobe_h_window(self):
        names = ("USBPROBE_DWC3_BASE", "USBPROBE_PHY_BASE", "USBPROBE_PMU_PHY_USB20", "USBPROBE_PMU_PHY_USBDP")
        trunk = expand(names)
        self.assertEqual(trunk, {"USBPROBE_DWC3_BASE": "0x11110000UL", "USBPROBE_PHY_BASE": "0x11100000UL",
                                 "USBPROBE_PMU_PHY_USB20": "0x17463EB0UL", "USBPROBE_PMU_PHY_USBDP": "0x17463EB4UL"})
        hooked = expand(names, ["USB_BASE=0x11210000UL"])
        self.assertEqual(hooked, {"USBPROBE_DWC3_BASE": "0x11210000UL", "USBPROBE_PHY_BASE": None,
                                  "USBPROBE_PMU_PHY_USB20": None, "USBPROBE_PMU_PHY_USBDP": None})

    def test_usbgadget_takes_the_usbprobe_window(self):
        src = read(os.path.join(ROOT, "shim", "usbgadget.c"))
        self.assertRegex(src, r"(?m)^#define USBG_DWC3_BASE\s+USBPROBE_DWC3_BASE\b")
        self.assertRegex(src, r'(?m)^#include "usbprobe.h"')
        self.assertNotRegex(src, r"0x1111\w*")	# no second copy of the gs101 window

    def test_usbprobe_c_reads_gs101_words_only_with_the_builtin_window(self):
        src = read(os.path.join(ROOT, "shim", "usbprobe.c"))
        start = src.index("#ifdef USBPROBE_PHY_BASE")
        end = src.index("#endif", start)
        for m in ("USBPROBE_PHY_BASE", "USBPROBE_PMU_PHY_USB20", "USBPROBE_PMU_PHY_USBDP"):
            uses = [x.start() for x in re.finditer(r"\b%s\b" % m, src)]
            self.assertTrue(uses, m)
            self.assertTrue(all(start <= u < end for u in uses), m)

    def test_hook_soc_gets_its_usb_base(self):
        edit_json(gs101_soc_json(self.tmp), shim_hooks=True, usb_base="0x11210000")
        with boards_at(self.tmp):
            lines = boards.c_header("bluejay").splitlines()
        i = lines.index("#define SOC_SHIM_HOOKS 1")
        self.assertEqual(lines[i + 1], "#define USB_BASE 0x11210000UL")
        self.assertEqual(sum(1 for x in lines if "USB_BASE" in x), 1)

    def test_hook_soc_refusals(self):
        # a hook SoC without its own controller would drive gs101's DWC3 window: refused, like a misaligned or zero base
        soc = gs101_soc_json(self.tmp)
        for value, msg in ((None, "needs soc.json usb_base"), ("0x11218000", "64 KiB aligned"), ("0x0", "64 KiB aligned")):
            with open(soc) as f:
                doc = json.load(f)
            doc["shim_hooks"] = True
            doc.pop("usb_base", None)
            if value is not None:
                doc["usb_base"] = value
            with open(soc, "w") as f:
                json.dump(doc, f)
            with boards_at(self.tmp):
                with self.assertRaisesRegex(ValueError, msg):
                    boards.c_header("bluejay")


if __name__ == "__main__":
    unittest.main()
