#!/usr/bin/env python3
"""tools/mkadt_gs201.py: the gs201 nodes exist only on boards whose tables ask for them; bluejay and sweet trees are unchanged."""
import os
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from tools import adt, boards, mkadt, mkadt_gs201  # noqa: E402


def _tree(board, **kw):
    root = mkadt.build(seed=b"\0" * 64, board=board, **kw)
    mkadt_gs201.add_gs201_nodes(root, board, kw.get("qemu", False))
    return adt.parse(adt.serialize(root))[0]


def _names(root):
    return [dict((k, v) for k, _f, v in c.props)["name"] for c in root.children]


class Gs201Nodes(unittest.TestCase):
    def test_bluejay_and_sweet_unchanged(self):
        for board in ("bluejay", "sweet"):
            self.assertEqual(mkadt_gs201.gs201_nodes(board), [], board)
            plain = adt.serialize(mkadt.build(seed=b"\0" * 64, board=board))
            self.assertEqual(adt.serialize(_tree(board)), plain, board)

    def test_cheetah_nodes(self):
        names = _names(_tree("cheetah"))
        for n in (b"sweet-wdt-keepalive\0", b"sweet-battery\0", b"sweet-tcm\0", b"sweet-pwrkey\0"):
            self.assertIn(n, names)
        self.assertNotIn(b"sweet-wdt\0", names)        # main's gs101 cluster-0 re-arm node (patch 0278) is not for gs201

    def test_qemu_has_none(self):
        self.assertEqual(mkadt_gs201.gs201_nodes("cheetah", qemu=True), [])

    def test_phandles_unique(self):
        import struct
        seen = []

        def walk(n):
            for k, _f, v in n.props:
                if k == "AAPL,phandle":
                    seen.append(struct.unpack("<I", v[:4])[0])
            for c in n.children:
                walk(c)
        walk(_tree("cheetah"))
        self.assertEqual(len(seen), len(set(seen)))

    def test_wdt_base_is_the_soc_cl0(self):
        nd = dict(mkadt_gs201.gs201_nodes("cheetah"))["sweet-wdt-keepalive"]
        self.assertEqual(dict(nd)["reg"], mkadt.u64(boards.BOARDS["cheetah"]["watchdog_bases"][0], 0x100))

    def test_product_required_only_on_gs201(self):
        self.assertIsNone(mkadt_gs201.product_required("bluejay", False, "/nonexistent", False))
        self.assertIsNotNone(mkadt_gs201.product_required("cheetah", False, "/nonexistent", False))
        self.assertIsNone(mkadt_gs201.product_required("cheetah", False, "/nonexistent", True))


if __name__ == "__main__":
    unittest.main()
