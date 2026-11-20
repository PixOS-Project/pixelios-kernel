#!/usr/bin/env python3
"""tools/audit_gs201.py and the gs201 needles of the wlanlink audit: the real sources pass, every mutant is rejected."""
import importlib.util
import os
import sys
import unittest

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
import audit_gs201  # noqa: E402

_spec = importlib.util.spec_from_file_location("tbb_gs201", os.path.join(TOOLS, "test-bluejay-boot.py"))
tbb = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(tbb)


def _read(p):
    with open(os.path.join(ROOT, p)) as f:
        return f.read()


class ShimGs201Site(unittest.TestCase):
    def test_real_shim_passes(self):
        tbb.check_shim_wlan_sequence(_read("shim/shim.c"))

    def test_mutants_rejected(self):
        src = _read("shim/shim.c")
        for label, bad in audit_gs201.mutants(src):
            with self.subTest(label):
                self.assertNotEqual(bad, src, "did not mutate")
                with self.assertRaises(AssertionError):
                    tbb.check_shim_wlan_sequence(bad)


class WlanlinkEnBank(unittest.TestCase):
    """the two WLAN_EN forms of shim/wlanlink.c (gs101: own bank, GPH2 set unchanged; gs201: EN pin in gph2) are pinned exactly"""

    def test_real_wlanlink_passes(self):
        tbb.check_wlanlink_source_text(_read("shim/wlanlink.c"))

    def test_en_bank_mutants_rejected(self):
        good = _read("shim/wlanlink.c")
        cases = [
            ("gs101 GPH2 gains a pin", good.replace("#define WLAN_GPH2_EN_PINS\t0u", "#define WLAN_GPH2_EN_PINS\t4u", 1)),
            ("gs201 GPH2 gains a pin", good.replace("#define WLAN_GPH2_EN_PINS\t(1u << (unsigned)WLAN_GPH2_EN_PIN)", "#define WLAN_GPH2_EN_PINS\t(3u << (unsigned)WLAN_GPH2_EN_PIN)", 1)),
            ("GPP14 branch always off", good.replace("#if WLAN_EN_OWN_BANK\n\tif (pa >= WLAN_GPP14", "#if 0\n\tif (pa >= WLAN_GPP14", 1)),
            ("GPP14 base always off", good.replace("#if WLAN_EN_OWN_BANK\n\tif (blk == WLB_GPP14)", "#if 0\n\tif (blk == WLB_GPP14)", 1)),
            ("EN pins dropped from the GPH2 set", good.replace(" | 2u | WLAN_GPH2_EN_PINS)", " | 2u)", 1)),
        ]
        for label, bad in cases:
            with self.subTest(label):
                self.assertNotEqual(bad, good, "did not mutate")
                with self.assertRaises(AssertionError):
                    tbb.check_wlanlink_source_text(bad, "selftest")


if __name__ == "__main__":
    unittest.main()
