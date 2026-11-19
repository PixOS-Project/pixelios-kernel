"""The gs201 (cheetah) --wlan-link table soc/google/gs201/wlan_seq.json and the cheetah WLAN_* macros (device/google/cheetah/docs/WIFI-BT-RESEARCH-2026-11-19.md, section
"Wi-Fi PCIe link-up on gs201"). Structural checks always run; the regeneration check runs only where the reference copies exist (~/pixelios-artifacts/refs/wlan-gs201, or $WLAN_REFS_GS201)."""
import json
import os
import pathlib
import subprocess
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import boards  # noqa: E402

DOC = json.loads((ROOT / "soc/google/gs201/wlan_seq.json").read_text())
REFS = pathlib.Path(os.environ.get("WLAN_REFS_GS201", str(pathlib.Path.home() / "pixelios-artifacts/refs/wlan-gs201")))
# the cheetah macros the gs201 rows and wlanlink.c / wlansmc.c rely on, with their sources (soc.json notes.wlan): syscon 0x18060000 + pmu-offset 0x3ec4 / 0x3ec0, pinctrl_7 0x14440000 + gph2 at 0x0,
# PERST gph2-0, WLAN_EN gph2-4, the pcie_1 reg list, DBI + 0x300000, the MEM range start
PINS = {"PMU_ALIVE": 0x18060000, "PMU_PCIE1_ISO": 0x18063EC4, "PMU_PCIE0_ISO": 0x18063EC0, "GPH2": 0x14440000, "GPH2_PERST_PIN": 0, "GPH2_EN_PIN": 4, "ELBI": 0x14520000, "PMA": 0x14550000,
        "PCS": 0x14540000, "DBI": 0x14800000, "IA": 0x14500000, "ATU": 0x14B00000, "CFG": 0x60FFE000, "MEM": 0x60000000}
WIDTH = {0x0: 4, 0x4: 1, 0x8: 4, 0xC: 4, 0x10: 2, 0x14: 4}	# pinctrl-gs201.c bank_type_6


def pin_fields(off, pins):
    w = WIDTH[off]
    return sum(((1 << w) - 1) << (p * w) for p in pins)


class Gs201Table(unittest.TestCase):
    def test_hash_and_render(self):
        h = boards.wlan_seq_header("cheetah")
        self.assertIn(f'#define WLAN_SEQ_SHA256 "{DOC["table_sha256"]}"', h)
        self.assertIn("#define WLAN_SEQ_LAST 27u", h)
        self.assertIn("Generated from soc/google/gs201/wlan_seq.json", h)

    def test_steps_and_blocks(self):
        self.assertEqual((DOC["last_step"], DOC["default_last_step"]), (27, 19))
        steps = {r["step"] for r in DOC["rows"]}
        self.assertEqual(steps, set(range(28)))
        for r in DOC["rows"] + DOC["teardown"]:
            self.assertNotIn(r["blk"], ("GPP14", "MEM"), r["id"])		# no WLAN_EN bank of its own, no BAR0 access before S28

    def test_gph2_writes_only_pins_0_1_4(self):
        writers = ("gpio_dat", "gpio_con", "mmio_rmw", "mmio_write")
        n = 0
        for r in DOC["rows"] + DOC["teardown"]:
            if r["blk"] == "GPH2" and r["kind"] in writers:
                n += 1
                self.assertNotEqual(r["kind"], "mmio_write", r["id"])
                self.assertEqual(r["mask"] & ~pin_fields(r["off"], (0, 1, 4)), 0, r["id"])
                self.assertNotEqual(r["mask"], 0, r["id"])
        self.assertGreater(n, 10)

    def test_isolation_once_and_cleared_last_of_the_power_steps(self):
        fwd = [r for r in DOC["rows"] if r["kind"] == "smc_iso"]
        tdn = [t for t in DOC["teardown"] if t["kind"] == "smc_iso"]
        self.assertEqual([(r["step"], r["off"], r["mask"], r["value"]) for r in fwd], [(5, 0x3EC4, 1, 1)])
        self.assertEqual([(t["off"], t["mask"], t["value"]) for t in tdn], [(0x3EC4, 1, 0)])
        order = [t["id"] for t in DOC["teardown"]]
        last_phy = max(i for i, t in enumerate(DOC["teardown"]) if t["blk"] not in ("GPH2", "PMU", None))
        first_pin_con = min(i for i, t in enumerate(DOC["teardown"]) if t["kind"] == "gpio_con")
        self.assertLess(last_phy, order.index(tdn[0]["id"]))
        self.assertLess(order.index(tdn[0]["id"]), first_pin_con)
        for r in DOC["rows"]:
            if r["blk"] == "PMU":
                self.assertIn(r["off"], (0x3EC4, 0x3EC0), r["id"])

    def test_gates_before_writes(self):
        s00 = [r for r in DOC["rows"] if r["step"] == 0]
        self.assertTrue(all(r["kind"] in ("wait_eq", "read_only") for r in s00))
        self.assertTrue(all(r["polls"] == 1 for r in s00 if r["kind"] == "wait_eq"))
        rst = [r for r in DOC["rows"] if r["step"] == 10 and r["kind"] == "wait_eq" and r["blk"] == "PMA"]
        self.assertEqual(len(rst), 6)		# pcie-exynos-gs201-rc-cal.c reset_table[6]
        first_cfg = min(r["id"] for r in DOC["rows"] if r["step"] == 10 and r["kind"] in ("mmio_write", "mmio_rmw"))
        self.assertTrue(all(r["id"] < first_cfg for r in rst))
        gates25 = [r for r in DOC["rows"] if r["step"] == 25 and r["kind"] == "wait_eq" and r["blk"] == "ATU"]
        restores = {(t["off"], t["value"]) for t in DOC["teardown"] if t["requires"] == 26}
        self.assertEqual({(g["off"], g["value"]) for g in gates25}, restores)		# the S26 teardown writes back exactly what the S25 gates read

    def test_pad_teardown_equals_the_s00_gate(self):
        gates = {(r["off"], r["mask"], r["value"]) for r in DOC["rows"] if r["step"] == 0 and r["blk"] == "GPH2" and r["off"] >= 0x8}
        tdn = {(t["off"], t["mask"], t["value"]) for t in DOC["teardown"] if t["blk"] == "GPH2" and t["off"] >= 0x8}
        self.assertEqual(gates, tdn)
        touched = {r["off"] for r in DOC["rows"] if r["step"] == 7 and r["kind"] == "mmio_rmw"}
        self.assertEqual(touched, {o for o, _, _ in tdn})

    def test_no_udbg_and_the_deviation_is_listed(self):
        self.assertTrue(any("exynos_udbg_write" in d["what"] for d in DOC["deviations"]))
        self.assertTrue(any(o["step"] == 28 for o in DOC["open"]))

    def test_observed_rows_name_a_run(self):
        for r in DOC["rows"] + DOC["teardown"]:
            if r["tag"] == "observed":
                self.assertIn("run ", r["cite"] + r.get("note", ""), r["id"])

    def test_cheetah_macros(self):
        h = boards.c_header("cheetah")
        for k, v in PINS.items():
            self.assertIn(f"#define WLAN_{k} {v:#x}UL", h, k)
        self.assertNotIn("#define WLAN_GPP14 ", h)		# the gs101-only WLAN_EN bank must not exist on gs201 (wlanlink.c selects the gph2 form by it)

    @unittest.skipUnless((REFS / "SOURCE.txt").exists(), "gs201 reference copies not on this machine")
    def test_regenerates(self):
        r = subprocess.run([sys.executable, "-B", str(ROOT / "tools/gen_wlan_seq.py"), "--soc", "gs201", "--check"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
