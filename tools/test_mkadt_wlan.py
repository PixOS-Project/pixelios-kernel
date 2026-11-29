import os
import re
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


def _root(board, **kw):
    return adt.parse(adt.serialize(mkadt.build(seed=b"\0" * 64, board=board, **kw)))[0]


def _props(n):
    return dict((k, v) for k, _f, v in n.props)


class IosRootWlanProperties(unittest.TestCase):
    """T-2144 (P-W4, research 110 s.1 and 7 rows 1-2): what launchd and MobileGestalt read from the ADT on the iOS-root boot."""

    def test_wlan_node_is_what_launchd_matches(self):
        # launchd _LimitLoadToDeviceTree=['wlan','marconi-wifi'] -> IODTFindMatchingEntries: name, compatible, device_type or model equals the string
        root = _root("bluejay", wlan_node=True)
        node = _kids(_kids(root)[b"arm-io\0"])[b"wlan\0"]
        p = _props(node)
        self.assertEqual(p["device_type"], b"wlan\0")
        self.assertEqual(p["name"], b"wlan\0")
        self.assertNotIn("AAPL,ignore", p)  # an entry with AAPL,ignore is skipped by the matcher (IODeviceTreeSupport.cpp)

    def test_cli_default_is_on_for_the_ios_root_boot_only(self):
        self.assertTrue(mkadt.wlan_node_default("bluejay", False))
        self.assertFalse(mkadt.wlan_node_default("bluejay", True))
        self.assertFalse(mkadt.wlan_node_default("sweet", False))
        self.assertTrue(mkadt.wlan_node_default("cheetah", False))   # patch 0417 + the merged Wi-Fi stack: en0/wifid need it too

    def test_chosen_mac_address_wifi0_is_six_bytes(self):
        p = _props(_kids(_root("bluejay", wlan_node=True))[b"chosen\0"])
        self.assertEqual(len(p["mac-address-wifi0"]), 6)
        self.assertNotEqual(p["mac-address-wifi0"], b"\0" * 6)  # D-13/D-14: six NON-ZERO bytes

    def test_product_wifi_chipset_comes_from_soc_json(self):
        want = str(boards.BOARDS["bluejay"]["wifi_chipset"]).encode() + b"\0"  # boards._num turns a digit string into an int
        self.assertEqual(want, b"4389\0")
        self.assertEqual(_props(_kids(_root("bluejay"))[b"product\0"])["wifi-chipset"], want)
        saved = boards.BOARDS["bluejay"].pop("wifi_chipset")
        try:
            kept = _props(_kids(_root("bluejay"))[b"product\0"])["wifi-chipset"]
        finally:
            boards.BOARDS["bluejay"]["wifi_chipset"] = saved
        self.assertEqual(kept, b"4357\0")  # no soc.json key: the D22AP value stays, nothing invented

    def test_sweet_product_is_unchanged(self):
        self.assertEqual(_props(_kids(_root("sweet"))[b"product\0"])["wifi-chipset"], b"4357\0")

    def test_no_sdio_devices_property_is_absent(self):
        # research 110 s.7 / W-D7 D-13: absent no-sdio-devices => the MG `wifi` capability is true
        self.assertNotIn("no-sdio-devices", _props(_root("bluejay", wlan_node=True)))


def wlan_node(board, **kw):
    root = adt.parse(adt.serialize(mkadt.build(seed=b"\0" * 64, board=board, **kw)))[0]
    for c in root.children:
        props = dict((k, v) for k, _f, v in c.props)
        if props["name"] == b"sweet-wlan\0":
            return props
    return None


class SweetWlanNode(unittest.TestCase):
    def test_bluejay_node_matches_soc_json(self):
        p = wlan_node("bluejay")
        w = boards.BOARDS["bluejay"]["wlan"]
        self.assertEqual(p["compatible"], b"google,gs101-bcm4389-pcie\0")
        self.assertEqual(p["reg"], mkadt.u64(int(w["mem"], 0), 0x10000))
        self.assertEqual(p["cfg"], mkadt.u64(int(w["cfg"], 0), 0x1000))
        self.assertEqual(p["atu"], mkadt.u64(int(w["atu"], 0), 0x1000))
        self.assertEqual(p["elbi"], mkadt.u64(int(w["elbi"], 0), 0x2000))
        self.assertEqual(p["pmu-iso"], mkadt.u64(int(w["pmu_pcie1_iso"], 0), 4))
        # xnu patch 0129: BAR2 (4 MiB) and the offset of outbound iATU region 2 inside the atu block
        self.assertEqual(p["tcm"], mkadt.u64(int(w["tcm"], 0), int(w["tcm_bytes"], 0)))
        self.assertEqual(p["atu-r2-off"], mkadt.u32(int(w["atu_r2_off"], 0)))

    def test_pinned_values_of_the_xnu_driver(self):
        # bsd/dev/sweet_wlan.c refuses any other value (CR-19/CR-20): the observed bluejay addresses, and the SW_* pins of patch 0124 equal them
        w = boards.BOARDS["bluejay"]["wlan"]
        self.assertEqual([int(w[k], 0) for k in ("mem", "cfg", "atu", "elbi", "pmu_pcie1_iso")], [0x60000000, 0x60FFE000, 0x14B00000, 0x14520000, 0x17463EC4])
        patch = open(os.path.join(ROOT, "xnu", "patches", "0124-sweet-wlan-bwfm-core.patch")).read()
        pins = {k: int(v, 16) for k, v in re.findall(r"^\+#define SW_(MEM|CFG|ATU|ELBI|ISO) +(0x[0-9A-Fa-f]+)ull", patch, re.M)}
        self.assertEqual(pins, {"MEM": 0x60000000, "CFG": 0x60FFE000, "ATU": 0x14B00000, "ELBI": 0x14520000, "ISO": 0x17463EC4})

    def test_pinned_values_of_the_stage3_writer(self):
        # xnu patch 0129 pins the BAR2 range and the iATU region-2 offset in its header and checks the ADT properties against them; the pins equal soc.json
        # and the observed/cited values (BAR2 0x60400004 assigned by S28 and read back: research 43 s.1; rc.h:302-308 region 2 = region 1 + 0x200)
        w = boards.BOARDS["bluejay"]["wlan"]
        self.assertEqual([int(w[k], 0) for k in ("tcm", "tcm_bytes", "atu_r2_off")], [0x60400000, 0x400000, 0x400])
        patch = open(os.path.join(ROOT, "xnu", "patches", "0129-sweet-wlan-chip-writes.patch")).read()
        pins = {k: int(v, 16) for k, v in re.findall(r"^\+#define SWW_(TCM_PA|TCM_BYTES|ATU_R2) +(0x[0-9A-Fa-f]+)u\b", patch, re.M)}
        self.assertEqual(pins, {"TCM_PA": 0x60400000, "TCM_BYTES": 0x400000, "ATU_R2": 0x400})

    def test_tcm_is_the_only_new_surface_in_the_node(self):
        p = wlan_node("bluejay")
        self.assertEqual(sorted(p), sorted(["name", "compatible", "reg", "cfg", "atu", "elbi", "pmu-iso", "tcm", "atu-r2-off", "dbi", "AAPL,phandle"]))

    def test_dbi_matches_soc_json(self):
        # xnu patch 0174: RC DBI (Command store); the value is the soc.json one, not a copied constant
        w = boards.BOARDS["bluejay"]["wlan"]
        self.assertEqual(w["dbi"], "0x14800000")
        self.assertEqual(wlan_node("bluejay")["dbi"], mkadt.u64(0x14800000, 0x1000))
        self.assertEqual(wlan_node("bluejay")["dbi"], mkadt.u64(int(w["dbi"], 0), 0x1000))

    def test_no_dbi_without_the_soc_key(self):
        saved = boards.BOARDS["bluejay"]["wlan"].pop("dbi")
        try:
            p = wlan_node("bluejay")
        finally:
            boards.BOARDS["bluejay"]["wlan"]["dbi"] = saved
        self.assertNotIn("dbi", p)
        self.assertIn("tcm", p)

    def test_no_tcm_without_the_soc_keys(self):
        # a board whose soc.json lacks the stage-3 keys keeps the stage-1 node (the driver then has no tcm property and refuses level >= 3)
        saved = {k: boards.BOARDS["bluejay"]["wlan"].pop(k) for k in ("tcm", "tcm_bytes", "atu_r2_off")}
        try:
            p = wlan_node("bluejay")
        finally:
            boards.BOARDS["bluejay"]["wlan"].update(saved)
        self.assertNotIn("tcm", p)
        self.assertNotIn("atu-r2-off", p)
        self.assertIn("pmu-iso", p)

    def test_sweet_and_qemu_trees_have_no_wlan_node(self):
        self.assertIsNone(wlan_node("sweet"))
        self.assertIsNone(wlan_node("bluejay", qemu=True))

    def test_gs201_node_matches_soc_json(self):
        # patch 0417: cheetah (gs201) has the same pinned addresses and its own PHY isolation word; the launchd /wlan node stays off
        p = wlan_node("cheetah")
        w = boards.BOARDS["cheetah"]["wlan"]
        self.assertIsNotNone(p)
        self.assertEqual(p["compatible"], b"google,gs201-bcm4389-pcie\0")
        self.assertEqual(p["pmu-iso"], mkadt.u64(int(w["pmu_pcie1_iso"], 0), 4))
        # every other pinned value is gs101's (soc.json): the driver checks them against the same SW_/SWW_ constants
        b = boards.BOARDS["bluejay"]["wlan"]
        for k in ("mem", "cfg", "atu", "elbi", "tcm", "tcm_bytes", "atu_r2_off", "dbi"):
            self.assertEqual(int(w[k], 0), int(b[k], 0), k)
        self.assertTrue(mkadt.wlan_node_default("cheetah", False))

    def test_gs201_iso_pin_matches_soc_json(self):
        # xnu patch 0417 pins the gs201 PHY isolation word like gs101's SW_ISO; the pin equals soc.json wlan.pmu_pcie1_iso
        w = boards.BOARDS["cheetah"]["wlan"]
        patch = open(os.path.join(ROOT, "xnu", "patches", "0417-cheetah-wlan-gs201.patch")).read()
        pins = {k: int(v, 16) for k, v in re.findall(r"^\+#define (SW_ISO_GS201) +(0x[0-9A-Fa-f]+)ull", patch, re.M)}
        self.assertEqual(pins, {"SW_ISO_GS201": int(w["pmu_pcie1_iso"], 0)})
        self.assertIn('"google,gs201-bcm4389-pcie"', patch)


if __name__ == "__main__":
    ok = unittest.main(exit=False).result.wasSuccessful()
    print("RESULT: %s test_mkadt_wlan" % ("PASS" if ok else "FAIL"))
    sys.exit(0 if ok else 1)
