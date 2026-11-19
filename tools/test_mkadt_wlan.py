import os
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from tools import adt, boards, mkadt  # noqa: E402


def _kids(n):
    return {dict((k, v) for k, _f, v in c.props)['name']: c for c in n.children}


class WlanAdt(unittest.TestCase):
    def tree(self, **kw):
        return adt.parse(adt.serialize(mkadt.build(seed=b"\0" * 64, board="sweet", **kw)))[0]

    def test_mac_addresses_locally_administered_and_distinct(self):
        props = dict((k, v) for k, _f, v in _kids(self.tree())[b"chosen\0"].props)
        macs = [props["mac-address-" + n] for n in ("wifi0", "bluetooth0", "ethernet0")]
        self.assertEqual(len(set(macs)), 3)
        for m in macs:
            self.assertEqual(len(m), 6)
            self.assertEqual(m[0] & 3, 2)  # locally administered, unicast

    def test_wlan_node_only_when_asked(self):
        self.assertNotIn(b"wlan\0", _kids(_kids(self.tree())[b"arm-io\0"]))
        self.assertIn(b"wlan\0", _kids(_kids(self.tree(wlan_node=True))[b"arm-io\0"]))


class SweetWlanAdt(unittest.TestCase):
    """/sweet-wlan (xnu patches 0121..0128, 0184) is opt-in (--sweet-wlan): the default ADT of every board is unchanged; the values are the soc.json wlan block's."""
    def node(self, board, **kw):
        root = adt.parse(adt.serialize(mkadt.build(seed=b"\0" * 64, board=board, **kw)))[0]
        return _kids(root).get(b"sweet-wlan\0")

    def test_absent_by_default(self):
        for board in ("sweet", "bluejay", "cheetah"):
            self.assertIsNone(self.node(board), board)
            a = adt.serialize(mkadt.build(seed=b"\0" * 64, board=board))
            self.assertEqual(a, adt.serialize(mkadt.build(seed=b"\0" * 64, board=board, sweet_wlan=False)))

    def test_cheetah_values_from_soc_json(self):
        import struct
        w = boards.BOARDS["cheetah"]["wlan"]
        p = dict((k, v) for k, _f, v in self.node("cheetah", sweet_wlan=True).props)
        q = lambda v: struct.unpack("<2Q", v)
        self.assertEqual(p["compatible"], b"google,gs201-bcm4389-pcie\0")
        self.assertEqual(q(p["reg"]), (int(w["mem"], 16), 0x10000))
        self.assertEqual(q(p["cfg"]), (int(w["cfg"], 16), 0x1000))
        self.assertEqual(q(p["atu"]), (int(w["atu"], 16), 0x1000))
        self.assertEqual(q(p["elbi"]), (int(w["elbi"], 16), 0x2000))
        self.assertEqual(q(p["pmu-iso"]), (0x18063EC4, 4))
        self.assertEqual(q(p["tcm"]), (0x60400000, 0x400000))
        self.assertEqual(struct.unpack("<I", p["atu-r2-off"]), (0x400,))

    def test_bluejay_compatible_unchanged(self):
        p = dict((k, v) for k, _f, v in self.node("bluejay", sweet_wlan=True).props)
        self.assertEqual(p["compatible"], b"google,gs101-bcm4389-pcie\0")		# the string patch 0121 pins
        self.assertNotIn("tcm", p)		# gs101 soc.json on this branch has no tcm keys (OPEN, see the cheetah doc)

    def test_sweet_refused(self):
        with self.assertRaises(SystemExit):
            mkadt.build(seed=b"\0" * 64, board="sweet", sweet_wlan=True)


if __name__ == "__main__":
    unittest.main()
