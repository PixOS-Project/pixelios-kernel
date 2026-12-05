"""New board inputs of tools/mkadt.py for a second Pixel SoC (split step A3), on a private copy of the device/ and soc/ JSON with a made-up board
"testphone" (no file of the checkout is written): the /product and root identity from board.json, soc.json ufs_map_size, board.json
artwork_display_gamut (+ PIXOS_ADT_GAMUT), board.json adt_d22ap_backlight, the per-SoC /sweet-wlan compatible table and the soc.json adt_hooks
opt-in (tools/mkadt_<soc>.py). The trunk boards keep their trees (the byte-identical bluejay/sweet ADTs are shown in the PR)."""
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
from tools import adt, boards, mkadt  # noqa: E402
from tools.test_boards_shim_hooks import TRUNK_BOARDS, boards_at, copy_tree, edit_json  # noqa: E402

SEED = b"\0" * 64
HOOK_MODULE = '''from tools.mkadt import cstr, node


def add_nodes(root, board, qemu=False):
    root.children.append(node("test-hook-node", [("compatible", cstr("test," + board))]))


def product_required(board, qemu, d22ap_path, allow_no_product):
    return None if allow_no_product else "test hook: refused without --allow-no-product"
'''


def props(n):
    return dict((k, v) for k, _f, v in n.props)


def child(root, name):
    return next((c for c in root.children if c.name == name), None)


def add_board(tmp, codename="testphone", soc="google/gs101", **kv):
    """device/google/<codename>/board.json = bluejay's with another codename, name and SoC (plus kv)."""
    with open(os.path.join(tmp, "device", "google", "bluejay", "board.json")) as f:
        doc = json.load(f)
    doc.update(codename=codename, name="Test Phone", soc=soc, **kv)
    d = os.path.join(tmp, "device", "google", codename)
    os.makedirs(d)
    with open(os.path.join(d, "board.json"), "w") as f:
        json.dump(doc, f, indent=2)


def add_soc(tmp, name="gs999"):
    """soc/google/<name>/soc.json = gs101's under another name: a SoC with no /sweet-wlan row."""
    d = os.path.join(tmp, "soc", "google", name)
    shutil.copytree(os.path.join(tmp, "soc", "google", "gs101"), d)
    edit_json(os.path.join(d, "soc.json"), name=name)


@contextlib.contextmanager
def tree(tmp):
    """boards.py and mkadt.py pointed at the copied tree for the duration."""
    with boards_at(tmp):
        saved = mkadt.BOARDS
        mkadt.BOARDS = boards.BOARDS
        try:
            yield
        finally:
            mkadt.BOARDS = saved


class MkadtBoardInputs(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="mkadt-inputs-")
        copy_tree(self.tmp)

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def root(self, board, **kw):
        return adt.parse(adt.serialize(mkadt.build(seed=SEED, board=board, **kw)))[0]

    def test_identity_follows_the_board(self):
        add_board(self.tmp)
        with tree(self.tmp):
            r = self.root("testphone")
            self.assertEqual(props(r)["model-number"], b"testphone\0")
            prod = child(r, "product")
            if prod is not None:		# /product needs the D22AP tree (research/ipsw-x/d22ap.adt)
                self.assertEqual(props(prod)["product-description"], b"Test Phone\0")
        for board in ("bluejay", "sweet"):		# the trunk values: bluejay's own, sweet keeps bluejay's text (its tree stays unchanged)
            r = self.root(board)
            self.assertEqual(props(r)["model-number"], b"bluejay\0", board)
            prod = child(r, "product")
            if prod is not None:
                self.assertEqual(props(prod)["product-description"], b"Pixel 6a\0", board)

    def test_product_overrides_directly(self):
        base = [("product-description", b"iPhone X\0"), ("artwork-display-gamut", b"P3\0")]
        out = dict(mkadt.product_overrides(base, {}, "bluejay"))
        self.assertEqual((out["product-description"], out["artwork-display-gamut"]), (b"Pixel 6a\0", b"P3\0"))
        self.assertEqual(dict(mkadt.product_overrides(base, {}, "sweet"))["product-description"], b"Pixel 6a\0")

    def test_display_gamut(self):
        self.assertIsNone(mkadt.display_gamut({}, env={}))
        self.assertEqual(mkadt.display_gamut({"artwork_display_gamut": "sRGB"}, env={}), "sRGB")
        self.assertEqual(mkadt.display_gamut({"artwork_display_gamut": "sRGB"}, env={"PIXOS_ADT_GAMUT": "P3"}), "P3")
        # the environment changes only a board that sets the key: bluejay (no key) keeps P3 (PR #5 review)
        self.assertIsNone(mkadt.display_gamut({}, env={"PIXOS_ADT_GAMUT": "sRGB"}))
        self.assertIsNone(mkadt.display_gamut({}, env={"PIXOS_ADT_GAMUT": "rec2020"}))
        for bad in ({"artwork_display_gamut": "srgb"}, {"artwork_display_gamut": "Display P3"}):
            with self.assertRaises(SystemExit):
                mkadt.display_gamut(bad, env={})
        with self.assertRaises(SystemExit):
            mkadt.display_gamut({"artwork_display_gamut": "sRGB"}, env={"PIXOS_ADT_GAMUT": "rec2020"})
        base = [("artwork-display-gamut", b"P3\0")]
        old = os.environ.pop("PIXOS_ADT_GAMUT", None)
        try:
            self.assertEqual(dict(mkadt.product_overrides(base, {"artwork_display_gamut": "sRGB"}, "bluejay"))["artwork-display-gamut"], b"sRGB\0")
            self.assertEqual(dict(mkadt.product_overrides(base, {}, "bluejay"))["artwork-display-gamut"], b"P3\0")
            os.environ["PIXOS_ADT_GAMUT"] = "sRGB"
            self.assertEqual(dict(mkadt.product_overrides(base, {}, "bluejay"))["artwork-display-gamut"], b"P3\0")
            del os.environ["PIXOS_ADT_GAMUT"]
        finally:
            if old is not None:
                os.environ["PIXOS_ADT_GAMUT"] = old

    def test_ufs_map_size(self):
        add_board(self.tmp, ufs_map_size="0x1300")
        with tree(self.tmp):
            reg = props(child(self.root("testphone"), "sweet-ufs"))["reg"]
            ufs_base = boards.BOARDS["testphone"]["ufs_base"]
        self.assertEqual(reg, mkadt.u64(ufs_base, 0x1300))
        b = boards.BOARDS["bluejay"]
        self.assertEqual(props(child(self.root("bluejay"), "sweet-ufs"))["reg"], mkadt.u64(b["ufs_base"], b["ufs_size"]))

    def test_sweet_wlan_compat_table(self):
        self.assertEqual(mkadt.sweet_wlan_compat("bluejay"), "google,gs101-bcm4389-pcie")
        self.assertIsNone(mkadt.sweet_wlan_compat("sweet"))
        self.assertTrue(mkadt.wlan_node_default("bluejay", False))
        self.assertFalse(mkadt.wlan_node_default("bluejay", True))
        self.assertFalse(mkadt.wlan_node_default("sweet", False))
        add_soc(self.tmp)
        add_board(self.tmp, soc="google/gs999")
        with tree(self.tmp):
            self.assertIsNone(mkadt.sweet_wlan_compat("testphone"))		# a SoC without a driver row: no node, no launchd /wlan node
            self.assertFalse(mkadt.wlan_node_default("testphone", False))
            self.assertIsNone(child(self.root("testphone"), "sweet-wlan"))
        self.assertEqual(props(child(self.root("bluejay"), "sweet-wlan"))["compatible"], b"google,gs101-bcm4389-pcie\0")

    def test_backlight_node(self):
        root = mkadt.build(seed=SEED, board="bluejay")
        self.assertIsNone(mkadt.add_backlight_node(root, "bluejay"))		# trunk boards: no key, no node
        add_board(self.tmp, adt_d22ap_backlight=True)
        with tree(self.tmp):
            root = mkadt.build(seed=SEED, board="testphone")
            self.assertIsNone(mkadt.add_backlight_node(root, "testphone", qemu=True))
            self.assertIsNone(mkadt.add_backlight_node(root, "testphone", path=os.path.join(self.tmp, "no-such.adt")))
            n = mkadt.add_backlight_node(root, "testphone", path=self.fake_d22ap())
        self.assertIs(root.children[-1], n)
        p = props(n)
        self.assertEqual(p["name"], b"backlight\0")
        self.assertEqual(p["max-nit-value"], mkadt.u32(500))
        self.assertFalse([k for k in p if k.startswith("function-")])
        phs = [int.from_bytes(props(c).get("AAPL,phandle", b"\0\0\0\0")[:4], "little") for c in root.children[:-1]]
        self.assertGreater(int.from_bytes(p["AAPL,phandle"], "little"), max(phs))

    def fake_d22ap(self):
        """A stand-in for research/ipsw-x/d22ap.adt (not in git): a root with a /backlight node carrying a phandle, a value and a function-* reference."""
        bl = mkadt.node("backlight", [("AAPL,phandle", mkadt.u32(7)), ("max-nit-value", mkadt.u32(500)), ("function-backlight", mkadt.u32(1))])
        path = os.path.join(self.tmp, "d22ap.adt")
        with open(path, "wb") as f:
            f.write(adt.serialize(mkadt.node("device-tree", [], [bl])))
        return path

    def test_adt_hooks_opt_in(self):
        for board in TRUNK_BOARDS:
            self.assertIsNone(mkadt.soc_adt_hooks(board), board)
        tools = os.path.join(self.tmp, "tools")
        for f in ("mkadt.py", "adt.py"):
            shutil.copy2(os.path.join(ROOT, "tools", f), tools)
        with open(os.path.join(tools, "mkadt_gs101.py"), "w") as f:
            f.write(HOOK_MODULE)
        out = os.path.join(self.tmp, "A.adt")

        def run(*extra):
            return subprocess.run([sys.executable, "-I", os.path.join(tools, "mkadt.py"), out, "--board", "bluejay", *extra],
                                  capture_output=True, text=True, cwd=self.tmp, timeout=120)
        r = run()		# key absent: the module file is never loaded
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(out, "rb") as f:
            self.assertIsNone(child(adt.parse(f.read())[0], "test-hook-node"))
        edit_json(os.path.join(self.tmp, "soc", "google", "gs101", "soc.json"), adt_hooks=True)
        r = run()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("refused without --allow-no-product", r.stderr)
        r = run("--allow-no-product")
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(out, "rb") as f:
            n = child(adt.parse(f.read())[0], "test-hook-node")
        self.assertEqual(props(n)["compatible"], b"test,bluejay\0")


if __name__ == "__main__":
    unittest.main()
