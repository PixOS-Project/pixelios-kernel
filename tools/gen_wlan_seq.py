#!/usr/bin/env python3
"""Generate soc/google/gs101/wlan_seq.json: the table behind `--wlan-link` (docs/research/29 sections 2 and 14).

Every value is read from the fetched Google sources (default ~/pixelios-artifacts/refs/wlan-stage1, override with $WLAN_REFS), never typed by hand:
  * the PHY power-down-clear, PHY config and PHY power-down tables are PARSED from dwc-whi/pcie-exynos-gs101-rc-cal.c (writel / readl-modify-writel / udelay / mdelay statements),
  * the I/A programming sequence is PARSED from dwc-whi/pcie-exynos-rc.c exynos_pcie_rc_use_ia(),
  * register offsets and bit values of the controller steps come from the #defines of pcie-exynos-rc.h / pcie-exynos-common.h,
  * the pinctrl 'active' state comes from the device-tree nodes (gs101-pinctrl.dtsi, gs101-common-wlan.dtsi) and the register layout of linux-pinctrl-exynos-arm64.c,
  * the block base addresses come from gs101-pcie.dtsi (cross-checked against soc.json "wlan").
Hand-written rows (the GPIO, SMC, delay and wait steps) carry an ANCHOR: the generator fails if the cited source line does not contain the expected text, so a stale cite is a build error.
The output is deterministic; tools/test_wlan_seq.py regenerates it and compares (skipped when the refs are not on the machine); the table hash is pinned in tools/test-bluejay-boot.py.
Usage: tools/gen_wlan_seq.py [--soc gs201] [--check]   (writes the file, or with --check compares).
--soc gs201 writes soc/google/gs201/wlan_seq.json (S00 to S27) from ~/pixelios-artifacts/refs/wlan-gs201 (override with $WLAN_REFS_GS201; SOURCE.txt there lists the commits): build_gs201() below."""
import ast
import hashlib
import json
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "soc/google/gs101/wlan_seq.json"
REFS = Path(os.environ.get("WLAN_REFS", str(Path.home() / "pixelios-artifacts/refs/wlan-stage1")))
WHI = REFS / "dwc-whi"
CAL, RC, RCH, COM = WHI / "pcie-exynos-gs101-rc-cal.c", WHI / "pcie-exynos-rc.c", WHI / "pcie-exynos-rc.h", WHI / "pcie-exynos-common.h"
DT_PCIE, DT_COMMON = REFS / "dts-gs101-gs101-pcie.dtsi", REFS / "dts-gs101-gs101-common.dtsi"
DT_PINCTRL, DT_WLAN, DT_PINH = REFS / "dts-gs101-gs101-pinctrl.dtsi", REFS / "dts-gs101-gs101-common-wlan.dtsi", REFS / "dts-gs101-gs101-pinctrl.h"
SAMSUNG_H, DHD = REFS / "linux-samsung.h", REFS / "dhd_custom_google.c"
SOC = ROOT / "soc/google/gs101/soc.json"

# the Broadcom DHD tree (research 32 s.5b, fetched 2026-10-23, GPLv2 reference, not in git): chip-side config register names; absent refs make the generator fail like any other missing source
REFS2 = Path(os.environ.get("WLAN_REFS2", str(REFS.parent / "wlan-stage2")))
PCICFG = REFS2 / "include_pcicfg.h"
PCIR = REFS2 / "pci_regs.h"	# copy of the host /usr/include/linux/pci_regs.h, linux-libc-dev 6.12.113-1 (sha-pinned below)
DHDP, SIU, AIU = REFS2 / "dhd_pcie.c", REFS2 / "siutils.c", REFS2 / "aiutils.c"
AIDMPH = REFS2 / "aidmp.h"	# Broadcom aidmp.h (research 38, present in wlan-stage2 since 2026-10-24)
BCHIP = REFS2.parent / "wlan-stage3" / "brcmfmac-chip.c"	# Linux v6.12 brcmfmac (research 38 s.2: SYS_MEM coreinfo)
HNDSOC, SBCHIPC, BCMDEVS, DHDL = REFS2 / "include_hndsoc.h", REFS2 / "include_sbchipc.h", REFS2 / "include_bcmdevs.h", REFS2 / "dhd_pcie_linux.c"
PCIEC = REFS2 / "include_pcie_core.h"	# research 40: powerctl 0x1E8
REFS4 = REFS2.parent / "wlan-stage4"	# research 40 `G`: Google's own bcm4389 DHD tree (kerneltoast/android_kernel_google_tensynos@af5c65b9, SOURCE.txt there)
G4SIUH, G4SBSYS, G4SIU = REFS4 / "g4389-include_siutils.h", REFS4 / "g4389-include_sbsysmem.h", REFS4 / "g4389-siutils.c"
SRC_NAMES = {PCIEC: "bcm4389/include_pcie_core.h", G4SIUH: "g4389/include_siutils.h", G4SBSYS: "g4389/include_sbsysmem.h", G4SIU: "g4389/siutils.c", AIDMPH: "bcm4389/aidmp.h", BCHIP: "brcmfmac-chip.c", PCIR: "linux/pci_regs.h", PCICFG: "bcm4389/include_pcicfg.h", DHDP: "bcm4389/dhd_pcie.c", SIU: "bcm4389/siutils.c", AIU: "bcm4389/aiutils.c", HNDSOC: "bcm4389/include_hndsoc.h", SBCHIPC: "bcm4389/include_sbchipc.h", BCMDEVS: "bcm4389/include_bcmdevs.h", DHDL: "bcm4389/dhd_pcie_linux.c", CAL: "cal.c", RC: "rc.c", RCH: "rc.h", COM: "common.h", DT_PCIE: "pcie.dtsi", DT_COMMON: "common.dtsi", DT_PINCTRL: "pinctrl.dtsi", DT_WLAN: "wlan.dtsi", DHD: "dhd_cg.c"}
KINDS = ("gpio_dat", "gpio_con", "mmio_rmw", "mmio_write", "smc_iso", "delay", "wait_eq", "wait_mask", "read_only")
BLOCKS = ("GPP14", "GPH2", "PMA", "PCS", "ELBI", "IA", "DBI", "PMU", "ATU", "CFG", "MEM")
FULL = 0xFFFFFFFF
TAG_SRC, TAG_GUESS = "read from source", "guess"

# `--soc gs201` (cheetah): the same generator, the gs201 references (one directory, listed with commits in its SOURCE.txt), soc/google/gs201/wlan_seq.json. Every gs101 name below
# keeps its meaning; the gs101 path (no --soc, or --soc gs101) is untouched by this block. The gs201 table is built by build_gs201() further down.
_SOC_ARG = next((sys.argv[i + 1] for i, a in enumerate(sys.argv[:-1]) if a == "--soc"), "gs101")
if _SOC_ARG not in ("gs101", "gs201"):
    raise SystemExit(f"--soc {_SOC_ARG}: only gs101 or gs201")
GS201 = _SOC_ARG == "gs201"
if GS201:
    REFS = Path(os.environ.get("WLAN_REFS_GS201", str(Path.home() / "pixelios-artifacts/refs/wlan-gs201")))
    WHI = REFS / "dwc-whi"
    CAL, RC, RCH, COM = WHI / "pcie-exynos-gs201-rc-cal.c", WHI / "pcie-exynos-rc.c", WHI / "pcie-exynos-rc.h", WHI / "pcie-exynos-common.h"
    DT_PCIE, DT_COMMON, DT_SOC, DT_CHEETAH = REFS / "dts-gs201-pcie.dtsi", REFS / "dts-gs201-common.dtsi", REFS / "dts-gs201.dtsi", REFS / "dts-gs201-cheetah-common.dtsi"
    DT_PINCTRL, DT_WLAN, DT_PINH = REFS / "dts-gs201-pinctrl.dtsi", REFS / "dts-gs201-cloudripper-wlan.dtsi", REFS / "dts-gs101-pinctrl.h"
    SAMSUNG_H, DHD, DHDH = REFS / "exynos-pinctrl.h", REFS / "dhd_custom_google.c", REFS / "dhd.h"
    PINC, PINS_C, PDEL3, EL3H, SMCH = REFS / "pinctrl-gs201.c", REFS / "gs-pinctrl-samsung.c", REFS / "exynos-pd_el3.c", REFS / "exynos-el3_mon.h", REFS / "exynos-smc.h"
    DWH, DWC, DWHOST, PCIR, PCICFG = REFS / "pcie-designware.h", REFS / "pcie-designware.c", REFS / "pcie-designware-host.c", REFS / "pci_regs.h", REFS / "bcm-pcicfg.h"
    DTS = ROOT / "device/google/cheetah/hardware/kernel-devicetree.dts"	# the DT the cheetah bootloader hands the kernel (in git): the merged truth for the gs201 dtsi facts
    G101 = ROOT / "soc/google/gs101/wlan_seq.json"	# S28 to S36 (the chip side: BCM4389 endpoint, same chip as bluejay) are carried over from the gs101 table, its own sources sha-pinned in it; build_gs201()
    SOC, OUT = ROOT / "soc/google/gs201/soc.json", ROOT / "soc/google/gs201/wlan_seq.json"
    SRC_NAMES = {CAL: "gs201-cal.c", RC: "rc.c", RCH: "rc.h", COM: "common.h", DT_PCIE: "gs201-pcie.dtsi", DT_COMMON: "gs201-common.dtsi", DT_SOC: "gs201.dtsi", DT_CHEETAH: "gs201-cheetah-common.dtsi",
                 DT_PINCTRL: "gs201-pinctrl.dtsi", DT_WLAN: "gs201-cloudripper-wlan.dtsi", DT_PINH: "gs101-pinctrl.h", SAMSUNG_H: "exynos-pinctrl.h", DHD: "dhd_cg.c", DHDH: "dhd.h",
                 PINC: "pinctrl-gs201.c", PINS_C: "pinctrl-samsung.c", PDEL3: "exynos-pd_el3.c", EL3H: "exynos-el3_mon.h", SMCH: "exynos-smc.h", DWH: "dwc-generic/pcie-designware.h",
                 DWC: "dwc-generic/pcie-designware.c", DWHOST: "dwc-generic/pcie-designware-host.c", PCIR: "linux/pci_regs.h", PCICFG: "bcm4389/include_pcicfg.h", DTS: "cheetah-DTS",
                 G101: "gs101-wlan_seq.json"}

_lines_cache = {}


def lines(path):
    if path not in _lines_cache:
        _lines_cache[path] = path.read_text().splitlines()
    return _lines_cache[path]


def anchor(path, line, rx):
    """The cited line must contain the expected text."""
    txt = lines(path)[line - 1]
    if not re.search(rx, txt):
        raise SystemExit(f"anchor failed: {SRC_NAMES.get(path, path.name)}:{line} does not match /{rx}/: {txt.strip()!r}")
    return f"{SRC_NAMES[path]}:{line}"


def find_line(path, rx, start=1):
    for i, t in enumerate(lines(path)[start - 1:], start):
        if re.search(rx, t):
            return i
    raise SystemExit(f"{path.name}: no line matches /{rx}/ after {start}")


# ---- macros of rc.h / common.h ----
_macros = {}
for _p in (RCH, COM):
    for _t in _p.read_text().splitlines():
        m = re.match(r"\s*#define\s+(\w+)\s+(.+?)\s*(?:/\*.*)?$", _t)
        if m:
            _macros.setdefault(m.group(1), m.group(2))
        m = re.match(r"\s*(\w+)\s*=\s*(0x[0-9a-fA-F]+|\d+)\s*,", _t)
        if m:
            _macros.setdefault(m.group(1), m.group(2))


def ev(expr, names=None):
    names = names or {}
    expr = expr.strip()
    tree = ast.parse(expr.replace("BIT(", "_BIT("), mode="eval")

    def walk(n):
        if isinstance(n, ast.Expression):
            return walk(n.body)
        if isinstance(n, ast.Constant) and isinstance(n.value, int):
            return n.value
        if isinstance(n, ast.Name):
            if n.id in names:
                return names[n.id]
            if n.id in _macros:
                return ev(_macros[n.id])
            raise SystemExit(f"unknown name {n.id} in {expr!r}")
        if isinstance(n, ast.UnaryOp) and isinstance(n.op, ast.Invert):
            return ~walk(n.operand) & FULL
        if isinstance(n, ast.BinOp):
            a, b = walk(n.left), walk(n.right)
            return {ast.LShift: lambda: a << b, ast.BitOr: lambda: a | b, ast.BitAnd: lambda: a & b, ast.Add: lambda: a + b}[type(n.op)]()
        if isinstance(n, ast.Call) and isinstance(n.func, ast.Name) and n.func.id == "_BIT":
            return 1 << walk(n.args[0])
        raise SystemExit(f"cannot evaluate {expr!r}")
    return walk(tree)


# ---- device tree facts ----
def dt_blocks():
    """pcie_1 reg block bases from gs101-pcie.dtsi, by the comment names."""
    txt = DT_PCIE.read_text()
    a = txt.index("pcie_1:")
    seg = txt[a:txt.index("};", a)]
    out = {}
    for base, size, name in re.findall(r"0x0\s+(0x[0-9A-Fa-f]+)\s+(0x[0-9A-Fa-f]+)\s*(?:>;)?\s*/\*\s*([^*]+?)\s*\*/", seg):
        out[name.strip()] = int(base, 16)
    return out


def check_dt():
    com = DT_COMMON.read_text()
    a = com.index("&pcie_1 {")
    seg = com[a:com.index("};", a)]
    assert "num-lanes = <1>" in seg and 'use-ia = "true"' in seg and "EP_BCM_WIFI" in seg and 'use-phy-isol-en = "true"' in seg, "pcie_1 DT facts changed"
    assert "ip-ver = <0x984500>" in DT_PCIE.read_text()
    soc = json.loads(SOC.read_text())["wlan"]
    assert re.search(r"0x0\s+0x14800000\s+0x301000\s*/\*\s*DBI base", DT_PCIE.read_text()), "pcie_1 DBI reg is no longer 0x14800000 size 0x301000"
    assert int(soc["atu"], 0) == int(soc["dbi"], 0) + 0x300000, "soc.json wlan atu must be dbi + 0x300000 (pcie-designware.h:202 DEFAULT_DBI_ATU_OFFSET = 0x3 << 20; inside the 0x301000 DBI reg)"
    assert re.search(r"0x0\s+0x60FFE000\s+0x2000\s*/\*\s*configuration space", DT_PCIE.read_text()), "pcie_1 config reg is no longer 0x60FFE000 size 0x2000"
    pcie1 = DT_PCIE.read_text()
    pcie1 = pcie1[pcie1.index("pcie_1:"):]
    assert re.search(r"ranges = <0x82000000 0 0x60000000 0 0x60000000 0 0xFF0000>", pcie1[:pcie1.index("};")]), "pcie_1 MEM ranges changed (pcie.dtsi:76: CPU window = PCI address 0x60000000)"
    assert int(soc["mem"], 0) == 0x60000000, "soc.json wlan mem must be the pcie_1 MEM range start 0x60000000 (pcie.dtsi:76)"
    b = dt_blocks()
    assert int(soc["cfg"], 0) == b["configuration space"] == 0x60FFE000, "soc.json wlan cfg must be the pcie_1 'config' reg 0x60FFE000 (pcie.dtsi:62; pcie_0 has 0x40FFE000 at :20)"
    want = {"elbi base": soc["elbi"], "phy base": soc["pma"], "sysreg base": soc["sysreg"], "DBI base": soc["dbi"], "phy pcs base": soc["pcs"], "I/A space": soc["ia"]}
    for k, v in want.items():
        assert b[k] == int(v, 0), f"soc.json wlan {k} {v} != pcie.dtsi {b[k]:#x}"
    return b


# ---- C statement parsing for the cal.c tables ----
def strip_comments(s):
    s = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), s, flags=re.S)
    return re.sub(r"//[^\n]*", "", s)


def function_body(path, name):
    """(first_line, text) of the function body, comments kept as /*...*/ markers for the step splitting."""
    ls = lines(path)
    start = next(i for i, t in enumerate(ls) if re.match(r"(?:void|int|static\s+\w+)\s+\**" + name + r"\s*\(", t))
    depth, i, seen = 0, start, False
    body = []
    while True:
        for ch in ls[i]:
            if ch == "{":
                depth += 1
                seen = True
            elif ch == "}":
                depth -= 1
        body.append(ls[i])
        i += 1
        if seen and depth == 0:
            break
    return start + 1, body


BASES = {"phy_base_regs": "PMA", "phy_pcs_base_regs": "PCS", "elbi_base_regs": "ELBI"}


def cal_ops(path, fname, markers=None):
    """Ordered ops of a cal.c function for ONE lane (pcie_1: num-lanes = 1, checked in check_dt): ('write', blk, off, val, line), ('rmw', blk, off, mask, val, first_line, last_line),
    ('delay_us', us, line), and ('marker', text, line) for the top-level comments listed in `markers`. Any statement it does not understand is an error."""
    first, body = function_body(path, fname)
    ops, pending = [], None
    depth, skip_until, skip_stmt, in_comment = 0, None, False, False
    for idx, raw in enumerate(body):
        ln = first + idx
        t = raw.strip()
        if in_comment:
            in_comment = "*/" not in t
            continue
        if t.startswith("/*") and "*/" not in t:
            in_comment = True
            continue
        mc = re.fullmatch(r"/\*\s*(.*?)\s*\*/", t)
        if mc:
            if markers and depth == 1 and skip_until is None:
                for mk in markers:
                    if mk in mc.group(1):
                        ops.append(("marker", mk, ln))
            continue
        t = re.sub(r"/\*.*?\*/", "", t).strip()
        if not t:
            continue
        opens, closes = t.count("{"), t.count("}")
        if skip_until is not None:
            depth += opens - closes
            if depth <= skip_until:
                skip_until = None
            continue
        if skip_stmt:
            skip_stmt = not t.endswith(";")
            continue
        if re.match(r"if\s*\(\s*num_lanes\s*==\s*2\s*\)", t):
            if "{" in t:
                skip_until = depth
                depth += opens - closes
            elif not t.endswith(";") or re.fullmatch(r"if\s*\(\s*num_lanes\s*==\s*2\s*\)", t):
                skip_stmt = True
            continue
        depth += opens - closes
        if t in ("{", "}") or re.match(r"(void|int)\s+\w+\s*\(", t) or re.match(r"for\s*\(\s*i\s*=\s*0\s*;\s*i\s*<\s*num_lanes\s*;\s*i\+\+\s*\)", t):
            continue
        if t.startswith(("phy_base_regs += (i * 0x800);", "phy_base_regs = exynos_pcie->phy_base;")):
            continue                # lane 0: i * 0x800 = 0
        if re.match(r"(void __iomem|int|u32|struct)\b.*;$", t):
            continue
        if t.startswith(("pr_debug", "dev_info")):
            skip_stmt = not t.endswith(";")
            continue
        m = re.match(r"val\s*=\s*readl\((?:exynos_pcie->(phy_base|phy_pcs_base)|(\w+))\s*\+\s*(0x[0-9A-Fa-f]+)\);", t)
        if m:
            pbase = {"phy_base": "PMA", "phy_pcs_base": "PCS"}.get(m.group(1)) or BASES[m.group(2)]
            pending = {"blk": pbase, "off": int(m.group(3), 16), "set": 0, "clr": 0, "line": ln}
            continue
        m = re.match(r"val\s*(\|=|&=)\s*(.+);", t)
        if m and pending:
            x = ev(m.group(2))
            if m.group(1) == "|=":
                pending["set"] |= x
                pending["clr"] &= ~x
            else:
                cleared = (~x) & FULL
                pending["clr"] |= cleared
                pending["set"] &= ~cleared
            continue
        m = re.match(r"writel\((\w+),\s*(?:exynos_pcie->(phy_base|phy_pcs_base)|(\w+))\s*\+\s*(0x[0-9A-Fa-f]+)\);", t)
        if m:
            blk = {"phy_base": "PMA", "phy_pcs_base": "PCS"}.get(m.group(2)) or BASES[m.group(3)]
            off = int(m.group(4), 16)
            if m.group(1) == "val":
                assert pending and pending["blk"] == blk and pending["off"] == off, f"{path.name}:{ln}: writel(val) without the matching readl"
                ops.append(("rmw", blk, off, (pending["set"] | pending["clr"]) & FULL, pending["set"] & FULL, pending["line"], ln))
                pending = None
            else:
                ops.append(("write", blk, off, int(m.group(1), 16), ln))
            continue
        m = re.match(r"(u|m)delay\((\d+)\);", t)
        if m:
            ops.append(("delay_us", int(m.group(2)) * (1 if m.group(1) == "u" else 1000), ln))
            continue
        raise SystemExit(f"{path.name}:{ln}: unparsed statement {t!r}")
    assert pending is None and depth == 0 and skip_until is None and not skip_stmt, (pending, depth)
    return ops


def ia_ops():
    """exynos_pcie_rc_use_ia(): exynos_elbi_write / exynos_ia_write statements, in order."""
    first, body = function_body(RC, "exynos_pcie_rc_use_ia")
    b = dt_blocks()
    sym = {"exynos_pcie->elbi_base_physical_addr": b["elbi base"], "exynos_pcie->phy_base_physical_addr": b["phy base"], "exynos_pcie->ia_base_physical_addr": b["I/A space"]}
    out = []
    for i, t in enumerate(body):
        m = re.match(r"\s*exynos_(elbi|ia)_write\(exynos_pcie,\s*(.+?),\s*(0x[0-9A-Fa-f]+)\);", t)
        if not m:
            continue
        v = m.group(2).strip()
        val = sym[v] if v in sym else int(v, 16)
        out.append(("write", "ELBI" if m.group(1) == "elbi" else "IA", int(m.group(3), 16), val, first + i))
    return out


# ---- the table ----
rows, tear, unknown, keymap = [], [], [], {}
STEP_NAMES = {
    0: "preconditions (reads only: the start state the run expects)",
    1: "PERST output low", 2: "WLAN_EN output low", 3: "WLAN_EN high", 4: "wait for the module", 5: "PHY isolation release (EL3 RMW, audited helper)",
    6: "clocks: none in the clock framework", 7: "pinctrl 'active' state", 8: "PHY all-power-down clear", 9: "initial OC status read", 10: "PHY config A (input clk path, PCS mux W/A)",
    11: "PHY reset pulse (ELBI)", 12: "PHY config B (PMA/PCS tables)", 13: "PHY reset release and extras", 14: "I/A (CDR lock helper)", 15: "PHY lock waits (PLL, CDR, offset calibration)",
    16: "soft power reset", 17: "ELBI device type", 18: "non-sticky reset", 19: "DBI 'EQ off'", 20: "PERST high  <-- the first step that lets the endpoint out of reset",
    21: "L1 / Q-channel / NAK options", 22: "RC setup (dw_pcie_setup_rc + exynos_pcie_setup_rc)  DELIBERATELY SKIPPED (one 0 us delay row; was UNKNOWN)", 23: "LTSSM enable and wait for L0",
    24: "READ-ONLY link report: negotiated link + capability chain of the RC, from its own DBI space (explicit --wlan-link=24 only; no writes)",
    25: "READ-ONLY iATU layout (doc 31 Q2): DBI header/version/viewport words + the unrolled outbound region 0 registers at DBI+0x300000 (explicit --wlan-link=25 only; no writes)",
    26: "iATU outbound region 0 = CFG0 -> bus 1 (7 DBI-window writes at ATU 0x14B00000, each read back, CR2 re-checked once) and 4 reads of the CFG window 0x60FFE000 (explicit --wlan-link=26 only; ATU torn down FIRST)",
    27: "READ-ONLY dump of the endpoint config space (56 dwords of bus 1 dev 0 fn 0 through the CFG window left enabled by S26) + the iATU outbound region 1 reset values (7 reads); 0x8C-0xA8 deliberately not read (0xA4 PCI_BACKPLANE_DATA is a backplane access, 0x90/0x98 interrupt/mailbox), 0xAC kept; explicit --wlan-link=27 only; no write",
    28: "BAR0/BAR2 sizing (all-ones write, guarded read-back, original written back; Linux __pci_read_base order) then assignment BAR0 0x60000000 / BAR2 0x60400000 through the CFG window (research 33; the FIRST config writes, Command never touched; explicit --wlan-link=28 only; BAR teardown FIRST, before the ATU disable)",
    29: "iATU outbound region 1 = MEM (CPU 0x60000000..0x6000FFFF -> PCI 0x60000000, BAR0 only; 4 ATU writes, CR2 last), BAR0 window cfg 0x80 := 0x18000000, then Command := MEM only (research 36; the first Command write, MASTER never; explicit --wlan-link=29 only; region 1 disable, Command 0 and the window restore FIRST in the teardown)",
    30: "the FIRST BAR0 read: ChipCommon chipid at MEM 0x60000000 (research 36; one guarded read + logged copy + link/AER logs + one-shot id == 0x4389; explicit --wlan-link=30 only; no write; a bus stall would show as the last line `LINK S30 start`)",
    31: "READ-ONLY on the chip (research 37 s.9.1 run A): ChipCommon eromptr (CC+0xFC), clk_ctl_st (CC+0x1E0) and capabilities_ext (CC+0xAC) through the BAR0 window left at 0x18000000 by S29 (3 logged MEM reads + link/AER logs + one-shot checks: window still 0x18000000, eromptr 4 KiB aligned inside 0x18000000..0x1FFFFFFF, chip id word still 0x10034389; explicit --wlan-link=31 only; no write of any kind, no window move)",
    32: "research 37 s.9.1 run B: the ONE new chip-facing write, PCI_BAR0_WIN cfg 0x80 := 0x18105000 (the EROM page, eromptr observed in run w3a-n31) with a one-shot read-back, then logged READ-ONLY MEM dword reads BAR0+0..0xDFC (up to 896, the EROM up to ER_REMAPCONTROL 0xE00) that STOP at the first EOT dword 0xF (none within 896 = refusal), a first-dword check, link/AER logs; the window is restored to 0x18000000 FIRST in the teardown (explicit --wlan-link=32 only; no other write)",
    33: "research 38 (W-C2), trimmed by research 40 s.1 finding 4: READ-ONLY chip state through three BAR0 window moves (cfg 0x80 := 0x18012000 PMU, 0x18120000 ARM CA7 wrapper, 0x18126000 SYS_MEM wrapper, each only from its predecessor, each read back): PMU caps/control/status/min/max, the IOCTL / RESET_CTL / RESET_ST of the two wrappers, link/AER logs; the SYS_MEM-up gate and the SYS_MEM core page moved to S35 (SYS_MEM is down at power-up, observed run w3a-n33, so a gate here would stop every later step); the window is restored to 0x18000000 FIRST in the teardown by the S32 rows T01/T02 (explicit --wlan-link=33 only; no write except the window moves)",
    34: "research 40 (W-C3) run 1: the FIRST write into a chip register behind BAR0: SRPWR request for power domain 1 (ARM/BP/SDIO) as DHD does for a MULTIBP chip (4389) before it touches the ARM or SYS_MEM wrapper: cfg 0x80 := 0x18001000 (PCIe core page), powerctl (BAR0+0x1E8) RMW bit 0x200 with read-backs, wait ExtPwrStatus bit 0x20000 (15 ms), logs; nothing is undone on the chip, the window is restored FIRST in the teardown (T01/T02) and the module power is cut at T20/T22 (explicit --wlan-link=34 only)",
    35: "research 40 (W-C3) run 2 (S34 + this): SYS_MEM wrapper `_ai_core_reset(0, 0)` as DHD (RESET_CTL := 1, IOCTL := FGC|CLK, RESET_CTL := 0, IOCTL := CLK, each with a read-back or wait), the SYS_MEM-up gate (IOCTL & 3 == 1, RESET_CTL & 1 == 0, RESET_ST == 0), cfg 0x80 := 0x18026000, coreinfo read, bankidx := 0 (only if coreinfo says no ROM bank), bankidx / bankinfo logs (explicit --wlan-link=35 only; restore FIRST in the teardown)",
    36: "research 40 (W-C3) run 3 (S35 + this): ARM CA7 halt as DHD (`si_core_reset(CPUHALT, CPUHALT)` = `_ai_core_reset` with RESET_CTL := 1, IOCTL := 0x23, RESET_CTL := 0, IOCTL := 0x21), the LAST chip write of the series, logged before and after (explicit --wlan-link=36 only; restore FIRST in the teardown)",
}


def add(step, kind, blk=None, off=0, mask=FULL, value=0, us=0, polls=0, cite="", tag=TAG_SRC, note=None, restore=None, probe=False, log=False, eot=0, srp=0):
    assert kind in KINDS and (blk is None or blk in BLOCKS) and step in STEP_NAMES
    r = {"id": len(rows), "step": step, "kind": kind, "blk": blk, "off": off, "mask": mask & FULL, "value": value & FULL, "delay_us": us, "polls": polls, "restore": restore, "cite": cite, "tag": tag}
    if probe:
        r["probe"] = True
    if log:
        assert kind == "read_only" and not probe, "log is for non-probe read_only rows"
        r["log"] = True
    if eot:
        assert kind == "read_only" and log and eot in (1, 2), "eot is for logged read_only rows: 1 = stop the dump after a 0xF dword, 2 = also refuse if the dword is not 0xF (the last row)"
        r["eot"] = eot
    if srp:		# gs201 table only (the gs101 path never passes it, so its rows keep their keys): the S34 / S35 skips, see build_gs201()
        if not ((srp == 1 and kind == "read_only" and log) or (srp == 2 and kind == "mmio_rmw") or (srp == 3 and kind == "read_only" and log)):
            raise ValueError("srp: 1 = logged read_only row that records `SRPWR domain 1 already up`, 2 = the mmio_rmw request row skipped when it was recorded, 3 = logged read_only row (S35 coreinfo) that records `SYS_MEM has ROM banks`")
        r["srp"] = srp
    if note:
        r["note"] = note
    rows.append(r)
    return r


def add_t(requires, kind, blk=None, off=0, mask=FULL, value=0, us=0, polls=0, cite="", tag=TAG_SRC, note=None, key=None):
    t = {"id": f"T{len(tear) + 1:02d}", "requires": requires, "kind": kind, "blk": blk, "off": off, "mask": mask & FULL, "value": value & FULL, "delay_us": us, "polls": polls, "cite": cite, "tag": tag}
    if note:
        t["note"] = note
    tear.append(t)
    if key and key not in keymap:
        keymap[key] = t["id"]
    return t["id"]


def pin_regs():
    """Samsung exynos850_bank_type_off register layout (linux-pinctrl-exynos-arm64.c:47-50): offsets and field widths."""
    txt = (REFS / "linux-pinctrl-exynos-arm64.c").read_text()
    m = re.search(r"exynos850_bank_type_off\s*=\s*\{\s*\.fld_width\s*=\s*\{\s*([\d, ]+),\s*\},\s*\.reg_offset\s*=\s*\{\s*([^}]+),\s*\},", txt)
    widths = [int(x) for x in m.group(1).replace(" ", "").strip(",").split(",")]
    offs = [int(x, 16) for x in m.group(2).replace(" ", "").strip(",").split(",")]
    return dict(zip(("CON", "DAT", "PUD", "DRV", "CONPDN", "PUDPDN"), zip(offs, widths)))


def dt_node(path, name):
    """(properties, line) of `name: name { samsung,KEY = <tok>; ... };`"""
    txt = path.read_text()
    m = re.search(re.escape(name) + r":\s*" + re.escape(name) + r"\s*\{(.*?)\};", txt, re.S)
    assert m, name
    props = {k: v.strip() for k, v in re.findall(r"samsung,([\w-]+)\s*=\s*<([^>]+)>;", m.group(1))}
    return props, txt.count("\n", 0, m.start()) + 1


def dt_value(tok):
    tok = tok.strip()
    consts = {}
    for p in (SAMSUNG_H, DT_PINH):
        for a, b in re.findall(r"#define\s+(\w+)\s+(\w+)", p.read_text()):
            consts[a] = b

    def res(t):
        t = t.strip()
        if re.fullmatch(r"0x[0-9a-fA-F]+|\d+", t):
            return int(t, 0)
        return res(consts[t])
    return res(tok)


def build():
    EL = find_line(RC, r"^static int exynos_pcie_rc_establish_link")
    soc = json.loads(SOC.read_text())["wlan"]
    check_dt()
    pr = pin_regs()
    stp = {}
    pcie = dt_blocks()
    # ---- S00 preconditions ----
    cdt = anchor(DT_COMMON, find_line(DT_COMMON, r"pcie,wlan-gpio = <&gpp14 2"), r"gpp14 2")
    pdt = anchor(DT_PCIE, find_line(DT_PCIE, r"gpios = <&gph2 0 0x1"), r"gph2 0")
    obs = "run w1/wlanen1: WLAN_EN input low, PERST input low (docs/research/29 sections 11, 13)"
    add(0, "wait_eq", "GPP14", pr["DAT"][0], 1 << 2, 0, polls=1, cite=cdt, tag="observed", note="WLAN_EN gpp14-2 reads low; " + obs)
    add(0, "wait_eq", "GPP14", pr["CON"][0], 0xF << 8, 0, polls=1, cite=cdt, tag="observed", note="WLAN_EN CON field 0 = input (the pin config we restore to)")
    add(0, "wait_eq", "GPH2", pr["DAT"][0], 1, 0, polls=1, cite=pdt, tag="observed", note="PERST gph2-0 reads low")
    add(0, "wait_eq", "GPH2", pr["CON"][0], 0xFF, 0, polls=1, cite=pdt, tag="observed", note="PERST (pin 0) and CLKREQ (pin 1) CON fields 0 = input (the pin config we restore to)")
    add(0, "wait_eq", "PMU", 0x3EC4, 1, 0, polls=1, cite=anchor(RCH, find_line(RCH, r"define PCIE_PHY_CONTROL_MASK"), r"0x1"), tag="observed", note="PHY isolation word 0x17463EC4 bit 0 = 0 (isolated), run w1/iso1")
    add(0, "read_only", "PMU", 0x3EC0, cite=anchor(DT_PCIE, find_line(DT_PCIE, r"pmu-offset = <0x3ec0>"), r"0x3ec0"), note="PCIe0 isolation word, logged")

    # ---- S01..S04 gpio ----
    l = find_line(RC, r"devm_gpio_request_one\(dev, exynos_pcie->perst_gpio")
    c01 = anchor(RC, l + 1, r"GPIOF_OUT_INIT_LOW")
    add(1, "gpio_dat", "GPH2", pr["DAT"][0], 1 << 0, 0, cite=c01, note="gpio_request_one OUT_INIT_LOW: DAT first (pinctrl-samsung.c:693-696)", restore="perst_low")
    add(1, "gpio_con", "GPH2", pr["CON"][0], 0xF << 0, 1 << 0, cite=c01, note="then the CON field := OUTPUT (1)", restore="perst_in")
    l = find_line(RC, r"gpio_direction_output\(exynos_pcie->wlan_gpio, 0\)")
    c02 = anchor(RC, l, r"gpio_direction_output")
    add(2, "gpio_dat", "GPP14", pr["DAT"][0], 1 << 2, 0, cite=c02, restore="wlan_low")
    add(2, "gpio_con", "GPP14", pr["CON"][0], 0xF << 8, 1 << 8, cite=c02, restore="wlan_in")
    l = find_line(DHD, r"gpio_direction_output\(wlan_reg_on, 1\)", 595)
    add(3, "gpio_dat", "GPP14", pr["DAT"][0], 1 << 2, 1 << 2, cite=anchor(DHD, l, r"wlan_reg_on, 1"), restore="wlan_low")
    lt = find_line(DHD, r"msleep\(WIFI_TURNON_DELAY\)")
    add(4, "delay", us=200000, cite=anchor(DHD, lt, r"WIFI_TURNON_DELAY") + "; dhd.h:3137-3140 (200 ms)")
    add(5, "smc_iso", "PMU", 0x3EC4, 1, 1, cite=anchor(RC, find_line(RC, r"exynos_pcie_phy_isolation\(exynos_pcie,\s*PCIE_PHY_BYPASS\)", 3380), r"PCIE_PHY_BYPASS"),
        note="EL3 RMW through the audited helper (x1=0x17463EC4 x2=2 x3=1 x4=1); the rc.c:393-407 call", restore="iso_clear")
    add(6, "delay", us=0, cite=anchor(DT_PCIE, find_line(DT_PCIE, r"pcie-clk-num = <0>"), r"pcie-clk-num"), note="no clk-framework clocks: pcie-clk-num = phy-clk-num = 0 (rc.c:1212-1248)")

    # ---- S07 pinctrl active state (DT -> registers) ----
    def pins(path, node, bank_blk, pin, order):
        props, line = dt_node(path, node)
        out = []
        for key, reg in order:
            if key in props:
                v = dt_value(props[key])
                off, w = pr[reg]
                out.append((reg, off, ((1 << w) - 1) << (pin * w), v << (pin * w), line))
        return out
    for node, path, blk, pin in (("pcie1_perst", DT_PINCTRL, "GPH2", 0), ("pcie1_clkreq", DT_PINCTRL, "GPH2", 1), ("cfg_wlanen", DT_WLAN, "GPP14", 2)):
        props, line = dt_node(path, node)
        v = dt_value(props["pin-function"])
        off, w = pr["CON"]
        c = f"{SRC_NAMES[path]}:{line}"
        add(7, "gpio_con", blk, off, ((1 << w) - 1) << (pin * w), v << (pin * w), cite=c, note=f"{node}: pinctrl 'active' mux (pcie_1 pinctrl-0, common-wlan.dtsi:143)", restore={"pcie1_clkreq": "clkreq_in"}.get(node))
    for node, path, blk, pin in (("pcie1_clkreq", DT_PINCTRL, "GPH2", 1), ("pcie1_perst", DT_PINCTRL, "GPH2", 0)):  # M1 (Opus review): no WLAN_EN pad-config rows (pud/drv/conpdn), the pad keeps its S2 state
        for reg, off, mask, val, line in pins(path, node, blk, pin, (("pin-pud", "PUD"), ("pin-drv", "DRV"), ("pin-con-pdn", "CONPDN"), ("pin-pud-pdn", "PUDPDN"))):
            add(7, "mmio_rmw", blk, off, mask, val, cite=f"{SRC_NAMES[path]}:{line}", note=f"{node} {reg} (pinctrl-samsung.c:437-488 writes the raw DT value into the field)")

    # ---- S08 PHY all-power-down clear (cal.c:69-96) ----
    ops = cal_ops(CAL, "exynos_pcie_rc_phy_all_pwrdn_clear")
    add(8, "read_only", "PMA", 0x3F0, cite=anchor(RC, find_line(RC, r"0x03F0, BIT\(3\)"), r"0x03F0"), probe=True, tag=TAG_GUESS, note="BLOCK PROBE: the first access to the PMA; Linux reads this register (PLL lock). Unreadable = stop")
    for op in ops:
        c = f"cal.c:{op[-1]}"
        if op[0] == "write":
            add(8, "mmio_write", op[1], op[2], FULL, op[3], cite=c, restore="phy_pwrdn")
        elif op[0] == "delay_us":
            add(8, "delay", us=op[1], cite=c)
    # ---- S09 ----
    add(9, "read_only", "PMA", 0x5FC, cite=anchor(RC, find_line(RC, r"OC Initial Status check"), r"OC Initial") + " (0x5FC at the next line)", note="logged only")
    # ---- S10..S13 phy_config (cal.c:106-322) ----
    ops = cal_ops(CAL, "exynos_pcie_rc_pcie_phy_config", markers=["PHY CMN_RST, INIT_RST, PORT_RST Assert", "pma_setting", "PHY CMN_RST, PORT_RST Release"])
    step = 10
    probes = {10: ("PCS", 0x008, "the first access to the PCS (the phy_config RMW reads it)"), 11: ("ELBI", 0x2C8, "the first access to the ELBI (RDLH_LINKUP, rc.c:3233)")}
    started = set()
    for op in ops:
        if op[0] == "marker":
            step = {"PHY CMN_RST, INIT_RST, PORT_RST Assert": 11, "pma_setting": 12, "PHY CMN_RST, PORT_RST Release": 13}[op[1]]
            continue
        if step in probes and step not in started:
            started.add(step)
            blk, off, why = probes[step]
            add(step, "read_only", blk, off, cite=f"cal.c:{op[-1]}", probe=True, tag=TAG_GUESS, note="BLOCK PROBE: " + why + ". Unreadable = stop")
        c = f"cal.c:{op[-1]}"
        if op[0] == "write":
            add(step, "mmio_write", op[1], op[2], FULL, op[3], cite=c, restore="phy_pwrdn")
        elif op[0] == "rmw":
            add(step, "mmio_rmw", op[1], op[2], op[3], op[4], cite=f"cal.c:{op[5]}-{op[6]}", restore="phy_pwrdn")
        else:
            add(step, "delay", us=op[1], cite=c)
    # ---- S14 I/A ----
    iops = ia_ops()
    assert iops[0][1] == "ELBI" and iops[0][2] == 0x388
    add(14, "mmio_write", "ELBI", 0x388, FULL, iops[0][3], cite=f"rc.c:{iops[0][4]}", restore="phy_pwrdn")
    add(14, "read_only", "IA", 0x000, cite=f"rc.c:{iops[-1][4]}", probe=True, tag=TAG_GUESS, note="BLOCK PROBE: the first access to the I/A block; Linux only WRITES it (IA_EN = the last write), so readability is a guess. Unreadable = stop")
    for op in iops[1:]:
        add(14, "mmio_write", "IA", op[2], FULL, op[3], cite=f"rc.c:{op[4]}", restore="phy_pwrdn")
    # ---- S15 waits ----
    l0 = find_line(RC, r"check pll lock", EL)
    for name, rx, mask in (("PLL", r"0x03F0", None), ("CDR", r"0x0E0C", None), ("OC", r"0x0DE8", None)):
        l = find_line(RC, rx, l0)
        m = re.search(r"(0x[0-9A-Fa-f]+),\s*(BIT\(\d+\)|0x[0-9a-f]+),\s*(BIT\(\d+\)|0x[0-9a-f]+),", " ".join(lines(RC)[l - 1:l + 1]))
        off, msk, val = int(m.group(1), 16), ev(m.group(2)), ev(m.group(3))
        assert msk == val
        stl = find_line(RC, r"for \(i = 0; i < 10000; i\+\+\)", find_line(RC, r"^static int check_exynos_pcie_reg_status"))
        add(15, "wait_mask", "PMA", off, msk, val, us=1, polls=10000, cite=f"rc.c:{l} (loop rc.c:{stl}-{stl + 8}: 10000 x udelay(1))", note=f"{name}; Linux only logs a failure and goes on, the shim STOPS (later steps need the lock)")
    # ---- S16 soft power reset (rc.c:3143-3152) ----
    spr = ev("SOFT_PWR_RESET")
    ls = find_line(RC, r"Soft Power RST", EL)
    add(16, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), spr, 0, cite=anchor(RC, ls + 2, r"val &= ~SOFT_PWR_RESET"), restore="soft_reset")
    add(16, "delay", us=1000, cite=anchor(RC, ls + 5, r"mdelay\(1\)"))
    add(16, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), spr, spr, cite=anchor(RC, ls + 6, r"val \|= SOFT_PWR_RESET"), restore="soft_reset")
    add(16, "read_only", "PMA", 0xE18, cite=anchor(RC, ls + 9, r"0x0E18"), note="OC ok after the soft power reset: bit 7; logged only")
    # ---- S17 ----
    l = find_line(RC, r"exynos_elbi_write\(exynos_pcie, 0x04, 0x80\)", EL)
    add(17, "mmio_write", "ELBI", 0x80, FULL, 0x04, cite=anchor(RC, l, r"0x04, 0x80"), restore="soft_reset", note="DEVICE_TYPE of the sub controller = RC")
    # ---- S18 non-sticky (rc.c:3164-3173) ----
    ns = ev("SOFT_NON_STICKY_RESET")
    l = find_line(RC, r"NON-sticky RST", EL)
    add(18, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), ns, ns, cite=anchor(RC, l + 2, r"val \|= SOFT_NON_STICKY_RESET"), restore="soft_reset")
    add(18, "delay", us=12, cite=anchor(RC, l + 4, r"usleep_range\(10, 12\)"), note="upper bound of usleep_range(10, 12)")
    add(18, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), ns, 0, cite=anchor(RC, l + 5, r"val &= ~SOFT_NON_STICKY_RESET"), restore="soft_reset")
    add(18, "delay", us=1000, cite=anchor(RC, l + 7, r"mdelay\(1\)"))
    add(18, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), ns, ns, cite=anchor(RC, l + 8, r"val \|= SOFT_NON_STICKY_RESET"), restore="soft_reset")
    # ---- S19 ----
    l = find_line(RC, r"exynos_pcie_rc_wr_own_conf\(pp, 0x890, 4, 0x12000\)", EL)
    add(19, "read_only", "DBI", 0x000, cite=f"rc.c:{l}", probe=True, tag=TAG_GUESS, note="BLOCK PROBE: the first access to the DBI (vendor/device id word); unreadable = stop. Linux's DBI access is refused while the PHY is isolated (rc.c:1323-1324)")
    add(19, "mmio_write", "DBI", 0x890, FULL, 0x12000, cite=anchor(RC, l, r"0x890, 4, 0x12000"), note="EQ off", restore="soft_reset")
    # ---- S20 PERST high ----
    l = find_line(RC, r"gpio_set_value\(exynos_pcie->perst_gpio, 1\)", EL)
    add(20, "gpio_dat", "GPH2", pr["DAT"][0], 1, 1, cite=anchor(RC, l, r"perst_gpio, 1"), restore="perst_low")
    lu = find_line(RC, r"usleep_range\(20000, 22000\)", EL)
    add(20, "delay", us=22000, cite=anchor(RC, lu, r"20000, 22000") + " (EP_BCM_WIFI branch rc.c:3183)", note="upper bound of usleep_range(20000, 22000)")
    # ---- S21 options (rc.c:3189-3213) ----
    lq = find_line(RC, r"val = exynos_elbi_read\(exynos_pcie, PCIE_APP_REQ_EXIT_L1_MODE\)", EL)
    add(21, "mmio_rmw", "ELBI", ev("PCIE_APP_REQ_EXIT_L1_MODE"), ev("APP_REQ_EXIT_L1_MODE") | ev("L1_REQ_NAK_CONTROL_MASTER"), ev("APP_REQ_EXIT_L1_MODE") | ev("L1_REQ_NAK_CONTROL_MASTER"), cite=f"rc.c:{lq}-{lq + 3}", restore="soft_reset")
    add(21, "mmio_write", "ELBI", ev("PCIE_LINKDOWN_RST_CTRL_SEL"), FULL, ev("PCIE_LINKDOWN_RST_MANUAL"), cite=anchor(RC, lq + 4, r"PCIE_LINKDOWN_RST_MANUAL, PCIE_LINKDOWN_RST_CTRL_SEL"), restore="soft_reset")
    lc = find_line(RC, r"val = exynos_elbi_read\(exynos_pcie, PCIE_QCH_SEL\)", EL)
    anchor(RC, lc + 1, r"ip_ver >= 0x889500")
    add(21, "mmio_rmw", "ELBI", ev("PCIE_QCH_SEL"), ev("CLOCK_GATING_PMU_MASK") | ev("CLOCK_GATING_APB_MASK") | ev("CLOCK_GATING_AXI_MASK"), 0, cite=f"rc.c:{lc + 1}-{lc + 7} (ip_ver 0x984500 >= 0x889500, pcie.dtsi:77)", restore="soft_reset")
    add(21, "mmio_write", "ELBI", ev("PCIE_MSTR_PEND_SEL_NAK"), FULL, ev("NACK_ENABLE"), cite=anchor(RC, find_line(RC, r"exynos_elbi_write\(exynos_pcie, NACK_ENABLE", EL), r"NACK_ENABLE"), restore="soft_reset")
    add(21, "mmio_write", "ELBI", ev("PCIE_DBI_L1_EXIT_DISABLE"), FULL, ev("DBI_L1_EXIT_DISABLE"), cite=anchor(RC, find_line(RC, r"exynos_elbi_write\(exynos_pcie, DBI_L1_EXIT_DISABLE", EL), r"DBI_L1_EXIT_DISABLE"), restore="soft_reset")
    # ---- S22: DOCUMENTED SKIP (driver decision 2026-10-23) ----
    # The step exists with exactly ONE delay row (0 us, no write): the interpreter refuses a step without rows, and S23 must stay reachable. The blocker text below is kept in `unknown`.
    add(22, "delay", us=0, cite=anchor(RC, find_line(RC, r"dw_pcie_setup_rc\(pp\);", EL), r"dw_pcie_setup_rc") + " (call site; exynos_pcie_setup_rc on the next line)", tag=TAG_GUESS,
        note="S22 deliberately skipped: RC config-space setup not transcribed (capability offset and MSI address are runtime values, see unknown text); not required for LTSSM link training; "
             "speed target stays at the hardware default; the endpoint is NOT enumerable until S22 exists")
    unknown.append({"step": 22, "what": "dw_pcie_setup_rc() (generic DWC host code, rc.c:3216) and the DBI writes of exynos_pcie_setup_rc() (rc.c:2720-2790)",
                    "why": "SOURCE NOW READ (dwc-generic, android14-6.1) but S22 stays UNKNOWN (and is SKIPPED, see its delay row): it needs runtime values. "
                           "(1) dw_pcie_msi_init() (pcie-designware-host.c:273-284, called at :740) writes DBI 0x820/0x824 (PCIE_MSI_ADDR_LO/HI, rc.h:206-207) with pp->msi_data, a dmam_alloc_coherent() DMA address (pcie-designware-host.c:383-391); "
                           "it runs because pci_msi_enabled() is true by default, no msi_host_init/msi-parent/msi-map exists (rc.c:2805-2807, dts), so has_msi_ctrl is true (:462); a non-constant, and the Exynos driver rewrites it itself (rc.c:2982-2983). "
                           "(2) dw_pcie_setup() -> dw_pcie_link_set_max_speed() (pcie-designware.c:489-521, link_gen = DT max-link-speed GEN2 from common.dtsi:373 via :449) addresses LNKCAP/LNKCTL2 at dw_pcie_find_capability(PCI_CAP_ID_EXP)+off, a DBI cap-list walk (:73-82) whose result is read, not constant (expected 0x70 = PCIE_CAP_OFFSET, rc.h:124: a guess until measured). "
                           "(3) the numeric LINK_SPEED_GEN2 (dt-bindings) and PCI_VENDOR_ID_SAMSUNG (linux pci_ids.h) defines are not in the fetched refs. "
                           "(4) every Linux DBI access on this path is bracketed by clock enable + PCS rx-elecidle ignore/enable (rd_own_conf rc.c:1269-1312, wr_own_conf rc.c:1314-1356), i.e. extra PCS writes the shim would have to replay. "
                           "Resolved for later (read from source): iATU skipped (child_ops = exynos ops, rc.c:2800, vs pcie-designware-host.c:770); N_FTS and cdm-check skipped (not set / not in dts); num-lanes=1 (common.dtsi:368) gives PCIE_PORT_LINK_CONTROL(0x710) RMW and 0x80C width=1; "
                           "dbi_ro_wr_en/dis = RMW of 0x8BC bit0 (pcie-designware.h:390-410); exynos_pcie_rc_wr/rd_own_conf = rc_dbi_base + where, refused while phy_control == PCIE_PHY_ISOLATION (rd :1278, wr :1323-1324). Details: docs/research/29 section 14, S22 row."})
    # ---- S23 ----
    add(23, "mmio_write", "ELBI", ev("PCIE_APP_LTSSM_ENABLE"), FULL, ev("PCIE_ELBI_LTSSM_ENABLE"), cite=anchor(RC, find_line(RC, r"PCIE_ELBI_LTSSM_ENABLE, PCIE_APP_LTSSM_ENABLE", EL), r"LTSSM_ENABLE"), restore="ltssm_off")
    lw = find_line(RC, r"while \(count < MAX_TIMEOUT\)", EL)
    add(23, "wait_eq", "ELBI", ev("PCIE_ELBI_RDLH_LINKUP"), ev("PCIE_ELBI_LTSSM_STATE_MASK"), ev("S_L0"), us=12, polls=ev("MAX_TIMEOUT"), cite=f"rc.c:{lw}-{lw + 9} (MAX_TIMEOUT common.h:20 polls of usleep_range(10, 12))", note="LTSSM == L0")

    # ---- S24: READ-ONLY link report (explicit --wlan-link=24 only). Every row: DBI/ELBI read, logged as `LINK R24 row=<i> rd=0x..`. No write, no teardown row. DBI was probed at S19. ----
    PCI_REGS = "linux/pci_regs.h"
    GEN = REFS / "dwc-generic"

    def gc(path, rx, start=1):
        n = find_line(path, rx, start)
        return f"{SRC_NAMES[path] if path == PCIR else path.parent.name + chr(47) + path.name}:{n}"	# PCIR keeps its old cite name linux/pci_regs.h
    own = gc(RC, r"rd_own_conf\(pp, PCI_VENDOR_ID, 4, &val\)", 3400)
    pcc = gc(RC, r"rc_dbi_base \+ PCI_CAPABILITY_LIST")
    pmo, pco = gc(RCH, r"define PM_CAP_OFFSET\s+0x40"), gc(RCH, r"define PCIE_CAP_OFFSET\s+0x70")
    use_pm, use_pc = gc(RC, r"u32 pm_cap_off = PM_CAP_OFFSET"), gc(RC, r"u32 pcie_cap_off = PCIE_CAP_OFFSET")
    lnkcap, lnkctl2 = gc(RC, r"pcie_cap_off \+ PCI_EXP_LNKCAP, 4, &val", 2700), gc(RC, r"pcie_cap_off \+ PCI_EXP_LNKCTL2, 4, &val", 2700)
    lnkctl = gc(RC, r"exp_cap_off \+ PCI_EXP_LNKCTL,", 3837)
    log = dict(log=True)
    add(24, "read_only", "DBI", 0x000, cite=f"{own} (PCI_VENDOR_ID = 0x00, {PCI_REGS}:38)", note="vendor/device id word (driver writes Samsung/Exynos ids there, rc.c:2738-2740); S19 read 0xA5A5144D (observed)", **log)
    add(24, "read_only", "DBI", 0x004, cite=f"{gc(GEN / 'pcie-designware-host.c', r'dw_pcie_readl_dbi\(pci, PCI_COMMAND\)')} (PCI_COMMAND = 0x04, {PCI_REGS}:40; status in the high half, :53)", note="command/status", **log)
    add(24, "read_only", "DBI", 0x008, cite=f"{gc(REFS / 'dwc' / 'pcie-exynos-rc.c', r'where == PCI_CLASS_REVISION')} (PCI_CLASS_REVISION = 0x08, {PCI_REGS}:71)", note="class (high 24 bits; expect 0x0604xx = PCI bridge) / revision", **log)
    add(24, "read_only", "DBI", 0x034, cite=f"{pcc} (PCI_CAPABILITY_LIST = 0x34, {PCI_REGS}:122)", note="capability pointer (low byte): the runtime start of the chain S22 needs", **log)
    add(24, "read_only", "DBI", 0x040, cite=f"{pmo}, used {use_pm}", tag=TAG_GUESS, note="expected PM capability header (id 0x01, next at byte 1): driver constant, not yet measured", **log)
    add(24, "read_only", "DBI", 0x070, cite=f"{pco}, used {use_pc}", tag=TAG_GUESS, note="expected PCIe capability header (id 0x10): driver constant PCIE_CAP_OFFSET, not yet measured", **log)
    add(24, "read_only", "DBI", 0x07C, cite=f"{lnkcap} (0x70 + PCI_EXP_LNKCAP 0x0c, {PCI_REGS}:534)", tag=TAG_GUESS, note="expected LNKCAP (max speed [3:0], max width [9:4]); valid only if the PCIe capability is at 0x70", **log)
    add(24, "read_only", "DBI", 0x080, cite=f"{lnkctl} (0x70 + PCI_EXP_LNKCTL 0x10, {PCI_REGS}:553; LNKSTA 0x12 :566 = high half)", tag=TAG_GUESS, note="expected LNKCTL (low) / LNKSTA (high: current speed [3:0], negotiated width [9:4]); valid only if the capability is at 0x70", **log)
    add(24, "read_only", "DBI", 0x0A0, cite=f"{lnkctl2} (0x70 + PCI_EXP_LNKCTL2 0x30, {PCI_REGS}:689; LNKSTA2 0x32 :700 = high half)", tag=TAG_GUESS, note="expected LNKCTL2 (target speed [3:0]) / LNKSTA2; valid only if the capability is at 0x70", **log)
    add(24, "read_only", "DBI", 0x710, cite=f"{gc(GEN / 'pcie-designware.h', r'define PCIE_PORT_LINK_CONTROL\s+0x710')}, {gc(RCH, r'define PCIE_PORT_LINK_CONTROL\s+0x710')}", note="DWC port logic PORT_LINK_CONTROL (link mode / lane count)", **log)
    add(24, "read_only", "DBI", 0x80C, cite=f"{gc(GEN / 'pcie-designware.h', r'define PCIE_LINK_WIDTH_SPEED_CONTROL\s+0x80C')}, {gc(RCH, r'define PCIE_LINK_WIDTH_SPEED_CONTROL\s+0x80C')}", note="DWC PCIE_LINK_WIDTH_SPEED_CONTROL (GEN2_CTRL): number of lanes, speed-change bit", **log)
    add(24, "read_only", "DBI", 0x890, cite=f"rc.c:{find_line(RC, r'exynos_pcie_rc_wr_own_conf.pp, 0x890, 4, 0x12000.', EL)} (the S19 write target)", note="read back what S19 wrote (0x12000 expected)", **log)
    add(24, "read_only", "ELBI", ev("PCIE_ELBI_RDLH_LINKUP"), cite=f"{gc(RCH, r'define PCIE_ELBI_RDLH_LINKUP\s+0x2C8')}; same register S23 waits on", note="LTSSM state again (low 6 bits; 0x11 = L0)", **log)

    # ---- S25: READ-ONLY iATU layout (doc 31 Q2). New block ATU = DBI + 0x300000 (probed by a guarded read first). Every other row: read, logged. No write, no teardown row. DBI/ELBI were probed at S19. ----
    pc = lambda path, rx, start=1: gc(path, rx, start)
    dwh, dwc = GEN / "pcie-designware.h", GEN / "pcie-designware.c"
    hostc = GEN / "pcie-designware-host.c"
    ver_n, ver_t = pc(dwh, r"define PCIE_VERSION_NUMBER\s+0x8F8"), pc(dwh, r"define PCIE_VERSION_TYPE\s+0x8FC")
    vd = find_line(dwc, r"readl_dbi\(pci, PCIE_VERSION_NUMBER\)")
    vw = pc(dwh, r"define PCIE_ATU_VIEWPORT\s+0x900")
    vdet = find_line(dwc, r"val = dw_pcie_readl_dbi\(pci, PCIE_ATU_VIEWPORT\)")
    atu_off = pc(dwh, r"define DEFAULT_DBI_ATU_OFFSET \(0x3 << 20\)")
    unr = pc(dwh, r"define PCIE_ATU_UNROLL_BASE")
    add(25, "read_only", "DBI", 0x018, cite=f"{pc(hostc, r'dw_pcie_readl_dbi\(pci, PCI_PRIMARY_BUS\)')} (PCI_PRIMARY_BUS = 0x18, {PCI_REGS}:131; secondary 0x19 :132)", note="primary/secondary/subordinate bus numbers (low 24 bits); Linux sets 0x00ff0100 in dw_pcie_setup_rc", **log)
    add(25, "read_only", "DBI", 0x03C, cite=f"{pc(hostc, r'dw_pcie_readl_dbi\(pci, PCI_INTERRUPT_LINE\)')} (PCI_INTERRUPT_LINE = 0x3c, {PCI_REGS}:125; PIN :126, BRIDGE_CONTROL 0x3e :161 = high half)", note="interrupt line/pin (low half) and bridge control (high half)", **log)
    add(25, "read_only", "DBI", ev("PCIE_MISC_CONTROL"), cite=f"{gc(RCH, r'define PCIE_MISC_CONTROL\s+0x8BC')}, written {gc(RC, r'wr_own_conf.pp, PCIE_MISC_CONTROL, 4, DBI_RO_WR_EN')}", note="PCIE_MISC_CONTROL_1 (DBI_RO_WR_EN = bit 0)", **log)
    add(25, "read_only", "DBI", 0x8F8, cite=f"{ver_n}, read dwc-generic/pcie-designware.c:{vd}-{vd + 12} (dw_pcie_version_detect)", note="DWC IP version number (ASCII, e.g. 0x3532302a = 5.20a; table DW_PCIE_VER_* pcie-designware.h:24-29); zero = older than 4.70a", **log)
    add(25, "read_only", "DBI", 0x8FC, cite=f"{ver_t}, read dwc-generic/pcie-designware.c:{vd + 10}", note="DWC IP version type", **log)
    add(25, "read_only", "DBI", 0x900, cite=f"{vw}, test dwc-generic/pcie-designware.c:{vdet}-{vdet + 1} (== 0xffffffff means unrolled iATU)", note="legacy iATU viewport: 0xFFFFFFFF = unrolled ATU (the Exynos driver hard-codes unrolled offsets, rc.h:286-308)", **log)
    add(25, "read_only", "ATU", ev("PCIE_ATU_CR1_OUTBOUND0") - 0x300000, cite=f"{gc(RCH, r'define PCIE_ATU_CR1_OUTBOUND0\s+0x300000')}; ATU window = DBI + 0x300000 (DEFAULT_DBI_ATU_OFFSET = 0x3 << 20, {atu_off}), inside the 0x301000 DBI reg (pcie.dtsi:60)", probe=True, tag=TAG_GUESS, note="BLOCK PROBE: the first access to the iATU window (phys DBI + 0x300000 = 0x14B00000); unreadable = stop. That the window answers reads is a guess until measured", )
    atu_regs = (("PCIE_ATU_CR1_OUTBOUND0", "CR1 (region type; 0x4 = CFG0 once programmed)"), ("PCIE_ATU_CR2_OUTBOUND0", "CR2 (bit 31 = region enable)"), ("PCIE_ATU_LOWER_BASE_OUTBOUND0", "LOWER_BASE"),
                ("PCIE_ATU_UPPER_BASE_OUTBOUND0", "UPPER_BASE"), ("PCIE_ATU_LIMIT_OUTBOUND0", "LIMIT"), ("PCIE_ATU_LOWER_TARGET_OUTBOUND0", "LOWER_TARGET"), ("PCIE_ATU_UPPER_TARGET_OUTBOUND0", "UPPER_TARGET"))
    for mac, what in atu_regs:
        add(25, "read_only", "ATU", ev(mac) - 0x300000, cite=f"{gc(RCH, 'define ' + mac + r'\s+0x3000')} (DBI + 0x300000 + off; unroll stride 0x200 per region: {unr}-{int(unr.split(':')[1]) + 1})", note=f"outbound region 0 {what}", **log)
    add(25, "read_only", "ELBI", ev("PCIE_ELBI_RDLH_LINKUP"), cite=f"{gc(RCH, r'define PCIE_ELBI_RDLH_LINKUP\s+0x2C8')}; same register S23 waits on", note="LTSSM state again (low 6 bits; 0x11 = L0)", **log)

    # ---- S26: iATU outbound region 0 = CFG0 (doc 31 s.2.2, Linux's exynos_pcie_rc_prog_viewport_cfg0, rc.c:1361-1387 order). New block CFG = the pcie_1 'config' window (probed by a guarded read first).
    # The ATU block was probed in S25. Each write is followed by a logged read-back; CR2 (enable) is last. Every write has a restore (teardown FIRST, before PERST low). ----
    busdev = 1 << 24
    bus_c = gc(RCH, r"define EXYNOS_PCIE_ATU_BUS\(x\)\s+\(\(\(x\) & 0xff\) << 24\)")
    cfg_dt = gc(DT_PCIE, r"0x0\s+0x60FFE000\s+0x2000\s*/\* configuration space")
    cfg_base, cfg_size = 0x60FFE000, 0x2000
    wr_atu = (("PCIE_ATU_LOWER_BASE_OUTBOUND0", cfg_base, "LOWER_BASE := cfg0_base (the 'config' reg)", "atu_lbase", r"LOWER_BASE_OUTBOUND0, 4, pp->cfg0_base"),
              ("PCIE_ATU_UPPER_BASE_OUTBOUND0", 0, "UPPER_BASE := cfg0_base >> 32 = 0", "atu_ubase", r"UPPER_BASE_OUTBOUND0, 4, \(pp->cfg0_base >> 32\)"),
              ("PCIE_ATU_LIMIT_OUTBOUND0", cfg_base + cfg_size - 1, "LIMIT := cfg0_base + cfg0_size - 1 (32-bit write, no UPPER_LIMIT)", "atu_limit", r"pp->cfg0_base \+ pp->cfg0_size - 1"),
              ("PCIE_ATU_LOWER_TARGET_OUTBOUND0", busdev, f"LOWER_TARGET := busdev = BUS(1) (secondary bus 1, dev 0, fn 0; {bus_c})", "atu_ltarget", r"LOWER_TARGET_OUTBOUND0, 4, busdev"),
              ("PCIE_ATU_UPPER_TARGET_OUTBOUND0", 0, "UPPER_TARGET := 0", "atu_utarget", r"UPPER_TARGET_OUTBOUND0, 4, 0\)"),
              ("PCIE_ATU_CR1_OUTBOUND0", 4, "CR1 := PCIE_ATU_TYPE_CFG0 (0x4)", "atu_cr1", r"CR1_OUTBOUND0, 4, PCIE_ATU_TYPE_CFG0"),
              ("PCIE_ATU_CR2_OUTBOUND0", 1 << 31, "CR2 := EXYNOS_PCIE_ATU_ENABLE (bit 31): region 0 ENABLED, the last ATU write", "atu_cr2", r"CR2_OUTBOUND0, 4, EXYNOS_PCIE_ATU_ENABLE"))
    vp = find_line(RC, r"static void exynos_pcie_rc_prog_viewport_cfg0")
    for mac, val, what, key, rx in wr_atu:
        o = ev(mac) - 0x300000
        c = f"{anchor(RC, find_line(RC, rx, vp), rx)}; {gc(RCH, 'define ' + mac + r'\s+0x3000')}; offset = DBI + 0x300000 + {o:#x} (ATU block, S25)" + {
            "PCIE_ATU_CR1_OUTBOUND0": f"; value 0x4 = PCIE_ATU_TYPE_CFG0 defined at {gc(GEN / 'pcie-designware.h', r'define PCIE_ATU_TYPE_CFG0\s+0x4')} (Exynos twin {gc(RCH, r'define EXYNOS_PCIE_ATU_TYPE_CFG0\s+\(0x4')})",
            "PCIE_ATU_CR2_OUTBOUND0": f"; bit 31 = EXYNOS_PCIE_ATU_ENABLE defined at {gc(RCH, r'define EXYNOS_PCIE_ATU_ENABLE\s+\(0x1 << 31\)')}"}.get(mac, "")
        add(26, "mmio_write", "ATU", o, FULL, val, cite=c, tag=TAG_SRC, note=what + "; research 31 s.2.2", restore=key + ("_off" if key == "atu_cr2" else "_rst"))
        add(26, "read_only", "ATU", o, cite=f"read-back of the row above (doc 31 s.2.3 step 3; Linux has no read-back for region 0: rc.c:1379-1386)", tag=TAG_GUESS, note=f"read back {what.split(' ')[0]} (expect {val:#010x})", **log)
    add(26, "wait_eq", "ATU", 0x004, FULL, 1 << 31, us=0, polls=1, tag=TAG_GUESS, cite=f"{gc(RCH, r'define EXYNOS_PCIE_ATU_ENABLE\s+\(0x1 << 31\)')}; review 7 finding 2 (our own gate: Linux has no read-back for region 0, rc.c:1379-1386)",
        note="ONE-SHOT precondition before the CFG probe: ATU CR2 must read back 0x80000000 (region 0 enabled); otherwise the run stops (refused) instead of issuing an untranslated read to 0x60FFE000")
    add(26, "read_only", "CFG", 0x000, cite=f"{cfg_dt} (pcie_1 reg 'config' 0x60FFE000 size 0x2000; the Linux read is {anchor(RC, find_line(RC, r'dw_pcie_read.va_cfg_base . where, size, val.', vp), r'va_cfg_base')}, doc 31 s.2.3 step 2)",
        probe=True, tag=TAG_GUESS, note="BLOCK PROBE: the first access to the CFG window 0x60FFE000 (outbound CFG0 TLP to bus 1 dev 0 fn 0 once region 0 is enabled); unreadable = stop. That the window answers (not hangs / SError) is a guess (doc 31 Q3)")
    for o, what in ((0x00, "vendor (low half) / device (high half); vendor 0x14E4 expected (guess)"), (0x04, "command (low) / status (high)"), (0x08, "revision (low byte) / class code (high 24 bits)"), (0x0C, "cache line / latency / header type (bits 23:16) / BIST")):
        add(26, "read_only", "CFG", o, cite=f"{cfg_dt}; window offset = config register offset (rc.c:1524 va_cfg_base + where; standard PCI type-1 header layout); doc 31 s.2.3 step 4", tag=TAG_GUESS, note=f"CFG window +{o:#x}: {what}", **log)

    # ---- S27: READ-ONLY endpoint config dump (research 32 s.4.2 "step A") through the CFG window S26 left enabled (block already probed in S26), then iATU outbound region 1 reset values (ATU probed in S25).
    # Every row is a 32-bit read printed as `LINK R27 row=<i> rd=0x..`; no write, no restore, no teardown row (S26's ATU teardown covers the run). An offset is a row only if its source is cited, or it is tagged guess with the capability-walk cite (0x40-0x7C, 0xC0-0xFC).
    # 0x8C-0xA8 are DELIBERATELY NOT read: 0xA4 PCI_BACKPLANE_DATA (include_pcicfg.h:496-497) is a backplane access (a read can touch the backplane), 0x90/0x98 are interrupt/mailbox registers (:493, :495); 0xAC (candidate PCIe capability header) is kept. ----
    PCIP = PCIR
    pcr = lambda nm: gc(PCIP, r"define " + nm + r"\s")
    pcg = lambda rx: anchor(PCICFG, find_line(PCICFG, rx), rx)
    rcw = lambda nm: gc(RCH, r"define " + nm + r"\s+0x")
    ss = "research 32 s.4.2 step A"
    capw = f"{ss}: capability walk, id at +0 ({pcr('PCI_CAP_LIST_ID')}), next at +1 ({pcr('PCI_CAP_LIST_NEXT')}); whether this dword is a capability header is read off the dump, not assumed"
    cfg27 = [  # (offset, cite, tag, note)
        *[(0x10 + 4 * n, f"{pcr(f'PCI_BASE_ADDRESS_{n}')}; {ss}", TAG_SRC, f"BAR{n} as left by the chip (unsized, original value to restore later)") for n in range(6)],
        (0x28, f"{pcr('PCI_CARDBUS_CIS')}; {ss}", TAG_SRC, "CardBus CIS pointer (0 expected on PCIe: guess)"),
        (0x2C, f"{pcr('PCI_SUBSYSTEM_VENDOR_ID')}; {ss}", TAG_SRC, "subsystem vendor (low) / subsystem id (high)"),
        (0x34, f"{pcr('PCI_CAPABILITY_LIST')}; {pcg(r'define PCI_CFG_CAPPTR\s+0x34')}; {ss}", TAG_SRC, "capability pointer (low byte): head of the capability chain"),
        (0x3C, f"{pcr('PCI_INTERRUPT_LINE')}; {ss}", TAG_SRC, "interrupt line / pin (low half), min_gnt / max_lat (high half)"),
        *[(o, capw, TAG_GUESS, f"config dword {o:#x} (capability area 0x40..0x7C)") for o in range(0x40, 0x80, 4)],
        (0x80, f"{pcg(r'define\s+PCI_BAR0_WIN\s+0x80')}; {ss}", TAG_SRC, "PCI_BAR0_WIN: backplane address seen through BAR0 (reset value decides whether step C needs a write)"),
        (0x84, f"{pcg(r'define\s+PCI_BAR1_WIN\s+0x84')}; {ss}", TAG_SRC, "PCI_BAR1_WIN: backplane address seen through BAR1"),
        (0x88, f"{pcg(r'define\s+PCI_SPROM_CONTROL\s+0x88')}, PCIE_CFG_SUBSYSTEM_CONTROL on PCIe devices {pcg(r'define\s+PCIE_CFG_SUBSYSTEM_CONTROL\s+0x88')}; read by the attach code, 0xFFFFFFFF aborts attach ({anchor(DHDP, find_line(DHDP, r'val = OSL_PCI_READ_CONFIG.osh, PCI_SPROM_CONTROL'), r'PCI_SPROM_CONTROL')}-{find_line(DHDP, r'goto fail', find_line(DHDP, r'val = OSL_PCI_READ_CONFIG.osh, PCI_SPROM_CONTROL'))}: read + goto fail; {anchor(SIU, find_line(SIU, r'PCI_SPROM_CONTROL, sizeof'), r'PCI_SPROM_CONTROL')}: there it switches to SI_BUS instead); {ss}", TAG_SRC, "PCI_SPROM_CONTROL / PCIE_CFG_SUBSYSTEM_CONTROL (the attach code reads it; 0xFFFFFFFF aborts attach)"),
        (0xAC, f"{pcg(r'define\s+PCI_BAR0_WIN2\s+0xac')} is the non-Gen2 register ({anchor(AIU, find_line(AIU, r'PCI_BAR0_WIN2, 4, wrap') - 3, r'PCIE_GEN2')}-{find_line(AIU, r'PCI_BAR0_WIN2, 4, wrap')}: Gen2 cores use PCIE2_BAR0_WIN2 0x70); {pcg(r'define\s+PCIE_CFG_DEVICE_CAPABILITY\s+0xb0')}, {pcg(r'define\s+PCIE_CFG_DEVICE_CONTROL\s+0xb4')} put DEVCAP/DEVCTL at 0xB0/0xB4 in PCIE devices, so the capability header is at 0xAC; {rcw('WIFI_L1SS_LINKCTRL')} = 0xAC+0x10 ({gc(PCIP, r'define\s+PCI_EXP_LNKCTL\s')}), {rcw('WIFI_PCI_EXP_DEVCTL2')} = 0xAC+0x28 ({gc(PCIP, r'define\s+PCI_EXP_DEVCTL2\s')}); {ss}", TAG_GUESS, "PCIe capability header (cap id 0x10 expected: guess)"),
        (0xB0, f"{pcg(r'define\s+PCIE_CFG_DEVICE_CAPABILITY\s+0xb0')}; {ss}", TAG_SRC, "device capability in PCIE devices (PCIe capability + 0x04 if the capability is at 0xAC: guess)"),
        (0xB4, f"{pcg(r'define\s+PCIE_CFG_DEVICE_CONTROL\s+0xb4')}; {ss}", TAG_SRC, "device control in PCIE devices (MPS / MRRS for step B/C; PCIe capability + 0x08 if the capability is at 0xAC: guess)"),
        (0xB8, f"{pcg(r'define\s+PCIE_CFG_DEVICE_CONTROL\s+0xb4')} (0xB8 = DEVCTL+4); {gc(PCIP, r'define\s+PCI_EXP_LNKCAP\s')}; {ss}", TAG_GUESS, "LNKCAP if the PCIe capability is at 0xAC (guess; the non-PCIe meaning is PCI_GPIO_OUTEN)"),
        (0xBC, f"{rcw('WIFI_L1SS_LINKCTRL')} (link status 0xBE = high half, {rcw('WIFI_LINK_STATUS')}; speed [3:0] = {gc(PCIP, r'define\s+PCI_EXP_LNKSTA_CLS\s')}, width [9:4] = {gc(PCIP, r'define\s+PCI_EXP_LNKSTA_NLW\s')}); {ss}", TAG_SRC, "EP link control (low) / link status (high: speed [3:0], width [9:4])"),
        *[(o, capw, TAG_GUESS, f"config dword {o:#x} (rest of the PCIe capability / any capability above 0x7C)") for o in (0xC0, 0xC4, 0xC8, 0xCC, 0xD0)],
        (0xD4, f"{rcw('WIFI_PCI_EXP_DEVCTL2')}; {ss}", TAG_SRC, "EP device control 2 (completion timeout range)"),
        *[(o, capw, TAG_GUESS, f"config dword {o:#x} (rest of the PCIe capability / any capability above 0x7C)") for o in range(0xD8, 0x100, 4)],
        (0x100, f"{pcg(r'define PCIE_EXTCFG_OFFSET\s+0x100')}, {pcg(r'define PCI_ADV_ERR_CAP\s+0x100')}; {ss}", TAG_SRC, "first extended capability header (AER expected)"),
        (0x1B4, f"{rcw('WIFI_L1SS_LTR_LATENCY')}; {ss}", TAG_SRC, "L1SS LTR latency"),
        *[(0x240 + 4 * n, f"{rcw(nm)}; {ss}", TAG_SRC, f"L1SS {what}") for n, (nm, what) in enumerate((("WIFI_L1SS_CAPID", "capability header"), ("WIFI_L1SS_CAP", "capabilities"), ("WIFI_L1SS_CONTROL", "control 1"), ("WIFI_L1SS_CONTROL2", "control 2")))],
    ]
    extra = {0x48: f"{ss}: PM capability guessed at 0x48 from {rcw('WIFI_PM_MNG_STATUS_CON')} (PM CSR = cap + 4; research 32 s.1.1 item 5)",
             0x4C: f"{rcw('WIFI_PM_MNG_STATUS_CON')}; {pcg(r'define\s+PCIE_CFG_PMCSR\s+0x4C')}; {ss}",
             0x70: f"{pcg(r'define PCIE2_BAR0_WIN2\s+0x70')}; {ss}", 0x74: f"{pcg(r'define PCIE2_BAR0_CORE2_WIN\s+0x74')}; {ss}", 0x78: f"{pcg(r'define PCIE2_BAR0_CORE2_WIN2\s+0x78')}; {ss}"}
    note_x = {0x48: "PM capability header? (guess)", 0x4C: "PM control/status (D-state in the low bits)", 0x70: "PCIE2_BAR0_WIN2 (config register mapping the 2nd 4 KiB of BAR0)", 0x74: "PCIE2_BAR0_CORE2_WIN", 0x78: "PCIE2_BAR0_CORE2_WIN2"}
    for o, c, tg, nt in cfg27:
        if o in extra:
            c, tg, nt = extra[o], (TAG_GUESS if o == 0x48 else TAG_SRC), note_x[o]
        add(27, "read_only", "CFG", o, cite=c, tag=tg, note=f"CFG window +{o:#x}: {nt}", **log)
    for n, what in (("CR1", "CR1 (type)"), ("CR2", "CR2 (bit 31 = enable)"), ("LOWER_BASE", "LOWER_BASE"), ("UPPER_BASE", "UPPER_BASE"), ("LIMIT", "LIMIT"), ("LOWER_TARGET", "LOWER_TARGET"), ("UPPER_TARGET", "UPPER_TARGET")):
        mac = f"PCIE_ATU_{n}_OUTBOUND1"
        add(27, "read_only", "ATU", ev(mac) - 0x300000, cite=f"{gc(RCH, 'define ' + mac + r'\s+0x3002')} (DBI + 0x300000 + off; unroll stride 0x200: region 1 = +0x200); {ss}; research 32 s.2e", tag=TAG_SRC, note=f"outbound region 1 {what}: reset value (needed for the later restore rows; unobserved so far)", **log)

    # ---- S28 (research 33): BAR sizing + assignment; rows come from draft28() ----
    for d in draft28():
        w = d["kind"] in ("wait_eq", "wait_mask")
        add(28, d["kind"], d["blk"], d["off"], d["mask"], d["value"], polls=1 if w else 0, cite=d["cite"], tag=d["tag"], note=d["note"], restore=d.get("restore"), log=d["kind"] == "read_only")

    # ---- S29 / S30 (research 36): region 1, BAR0 window, Command MEM, then the first MEM read; rows come from draft29() ----
    for d in draft29():
        w = d["kind"] in ("wait_eq", "wait_mask")
        add(d["step"], d["kind"], d["blk"], d["off"], d["mask"], d["value"], us=d.get("us", 0), polls=d.get("polls", 1 if w else 0), cite=d["cite"], tag=d["tag"], note=d["note"], restore=d.get("restore"), probe=d.get("probe", False), log=d.get("log", False), eot=d.get("eot", 0))

    # ---- teardown (Linux rc_poweroff order, rc.c:3622-3669; PERST low, LTSSM off first; the isolation LAST) ----
    # S29 rows FIRST of all (research 36 s.5.2 R2, s.6): region 1 DISABLE (RC-local, cannot stall), Command := 0, BAR0 window := observed original; unconditional (idempotent); the region 1 resets follow the BAR rows
    O1 = lambda mac: ev(mac) - 0x300000
    # S32 rows FIRST of all (LIFO: the window move is the last chip-facing write): cfg 0x80 := 0x18000000 with a one-shot read-back; the S29 head below still ends with 0x18001000, so a failed read-back here cannot leave the window moved
    add_t(32, "mmio_write", "CFG", 0x80, FULL, 0x18000000, cite="undoes the S32 window move; 0x18000000 = the window S29 selected (observed run w3a-n30, HO:255); research 37 s.9.1 step 10", tag="observed", note="BAR0 window back to ChipCommon (S32 teardown, first row)", key="bar0win_s32")
    add_t(32, "wait_eq", "CFG", 0x80, FULL, 0x18000000, polls=1, cite="read-back of the S32 restore (one-shot; a mismatch is reported as restore=FAILED)", tag="guess", note="read-back PCI_BAR0_WIN must be 0x18000000")
    add_t(29, "mmio_write", "ATU", O1("PCIE_ATU_CR2_OUTBOUND1"), FULL, 0, cite="reset value 0 observed (run w3a-n28c R27 row=344); undoes the S29 enable (rc.c:1414); research 36 s.6 T1", tag="observed", note="ATU region 1 DISABLE: the first teardown row of S29 (RC-local)", key="atu1_cr2_off")
    add_t(29, "mmio_write", "CFG", 0x04, FULL, 0, cite="Command 0x0000 observed (run w3a-n28c R26 row=284 = 0x00100000); research 36 s.1; written by S29", tag="observed", note="Command := observed original (MEM decode off); status half 0 cannot clear an RW1C bit", key="cmd_rst")
    add_t(29, "mmio_write", "CFG", 0x80, FULL, 0x18001000, cite="PCI_BAR0_WIN 0x18001000 observed (run w3a-n28c R27 row=313); research 36 s.3; written by S29", tag="observed", note="BAR0 window := observed original", key="bar0win_rst")
    # S28 BAR rows FIRST of all: they need the CFG window, which the ATU disable below closes. Unconditional (idempotent) writes of the originals observed in run w3a-n27 (BAR0 = BAR2 = 0x4, BAR1 = BAR3 = 0)
    for off, val, key, nm in ((0x10, 4, "BAR0_lo", "BAR0 low"), (0x14, 0, "BAR0_hi", "BAR0 high"), (0x18, 4, "BAR2_lo", "BAR2 low"), (0x1C, 0, "BAR2_hi", "BAR2 high")):
        add_t(28, "mmio_write", "CFG", off, FULL, val, cite=f"original observed in run w3a-n27 (CFG+{off:#x} = {val:#x}); research 33 s.3 teardown; written by S28", tag="observed", note=f"{nm} back to its observed original (S28 teardown, before the ATU disable)", key=key)
    for off, val, key, nm in ((O1("PCIE_ATU_LOWER_BASE_OUTBOUND1"), 0, "atu1_lbase_rst", "LOWER_BASE"), (O1("PCIE_ATU_LIMIT_OUTBOUND1"), 0xFFF, "atu1_limit_rst", "LIMIT"), (O1("PCIE_ATU_LOWER_TARGET_OUTBOUND1"), 0, "atu1_ltarget_rst", "LOWER_TARGET")):
        add_t(29, "mmio_write", "ATU", off, FULL, val, cite=f"reset value observed in run w3a-n28c (R27 ATU region 1 +{off:#x} = {val:#x}); written by the S29 row {nm}", tag="observed", note=f"ATU region 1 {nm} back to its reset value", key=key)
    # ATU region 0 (before PERST low): disable it (CR2 := 0, as Linux's poweroff resets atu_ok and re-programs: rc.c:3647), then the reset values observed in run w3a-n25 (CR1 0, bases 0, LIMIT 0xFFF, targets 0)
    cr2 = anchor(RC, find_line(RC, r"CR2_OUTBOUND0, 4, EXYNOS_PCIE_ATU_ENABLE", vp), r"EXYNOS_PCIE_ATU_ENABLE")
    add_t(26, "mmio_write", "ATU", 0x004, FULL, 0, cite=f"{cr2} (the enable write, undone); reset value 0 observed (run w3a-n25 ATU+0x004)", tag="observed", note="ATU region 0 DISABLE: the first teardown row", key="atu_cr2_off")
    for off, val, key, nm in ((0x000, 0, "atu_cr1_rst", "CR1"), (0x008, 0, "atu_lbase_rst", "LOWER_BASE"), (0x00C, 0, "atu_ubase_rst", "UPPER_BASE"), (0x010, 0xFFF, "atu_limit_rst", "LIMIT"),
                              (0x014, 0, "atu_ltarget_rst", "LOWER_TARGET"), (0x018, 0, "atu_utarget_rst", "UPPER_TARGET")):
        add_t(26, "mmio_write", "ATU", off, FULL, val, cite=f"reset value observed in run w3a-n25 (ATU+{off:#x} = {val:#x}); written by the S26 row {nm}", tag="observed", note=f"ATU {nm} back to its reset value", key=key)
    lp = find_line(RC, r"gpio_set_value\(exynos_pcie->perst_gpio, 0\)", 3560)
    add_t(20, "gpio_dat", "GPH2", pr["DAT"][0], 1, 0, cite=anchor(RC, lp, r"perst_gpio, 0"), note="PERST low", key="perst_low")
    add_t(23, "mmio_write", "ELBI", ev("PCIE_APP_LTSSM_ENABLE"), FULL, ev("PCIE_ELBI_LTSSM_DISABLE"), cite=anchor(RC, lp + 7, r"PCIE_ELBI_LTSSM_DISABLE, PCIE_APP_LTSSM_ENABLE"), note="LTSSM disable", key="ltssm_off")
    ld = find_line(DHD, r"gpio_direction_output\(wlan_reg_on, 0\)", 595)
    add_t(3, "gpio_dat", "GPP14", pr["DAT"][0], 1 << 2, 0, cite=anchor(DHD, ld, r"wlan_reg_on, 0"), note="WLAN_EN low (dhd_wlan_power(0))", key="wlan_low")
    lf = find_line(RC, r"force SOFT_PWR_RESET", 3560)
    add_t(11, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), spr, 0, cite=anchor(RC, lf + 2, r"val &= ~SOFT_PWR_RESET"), note="soft power reset pulse", key="soft_reset")
    add_t(11, "delay", us=20, cite=anchor(RC, lf + 4, r"udelay\(20\)"))
    add_t(11, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), spr, spr, cite=anchor(RC, lf + 5, r"val \|= SOFT_PWR_RESET"))
    for op in cal_ops(CAL, "exynos_pcie_rc_phy_all_pwrdn"):
        c = f"cal.c:{op[-1]}"
        if op[0] == "write":
            add_t(8, "mmio_write", op[1], op[2], FULL, op[3], cite=c, note="phy_all_pwrdn", key="phy_pwrdn")
        elif op[0] == "rmw":
            add_t(8, "mmio_rmw", op[1], op[2], op[3], op[4], cite=f"cal.c:{op[5]}-{op[6]}", note="phy_all_pwrdn: disable PHY PMA")
    add_t(5, "smc_iso", "PMU", 0x3EC4, 1, 0, cite=anchor(RC, find_line(RC, r"PCIE_PHY_ISOLATION\);", 3640), r"PCIE_PHY_ISOLATION"), note="isolation clear: LAST of Linux's rc_poweroff (rc.c:3667-3669)", key="iso_clear")
    add_t(2, "gpio_con", "GPP14", pr["CON"][0], 0xF << 8, 0, cite="wlanen.c baseline; S00 precondition; pinctrl-samsung.c:656-676", tag=TAG_GUESS, note="WLAN_EN back to an input (the observed start state); Linux itself leaves it an output", key="wlan_in")
    add_t(1, "gpio_con", "GPH2", pr["CON"][0], 0xF << 0, 0, cite="S00 precondition (PERST was an input)", tag=TAG_GUESS, note="PERST back to an input (the observed start state)", key="perst_in")
    add_t(7, "gpio_con", "GPH2", pr["CON"][0], 0xF << 4, 0, cite="S00 precondition (CLKREQ was an input)", tag=TAG_GUESS, note="CLKREQ function back to an input; the pad registers (PUD/DRV/CONPDN/PUDPDN) of S07 stay as the Linux 'active' state (their start values were not recorded: UNKNOWN)", key="clkreq_in")
    for r in rows:
        if r["restore"]:
            r["restore"] = keymap[r["restore"]]
    return {"steps": {str(k): v for k, v in STEP_NAMES.items()}, "unknown": unknown}


def draft28():
    """S28 rows (research 33): BAR0/BAR2 sizing + assignment through the CFG window (build() adds them to the table)."""
    LP = REFS2 / "linux_pci_probe.c"	# Linux probe.c of the bluejay android13 5.10 tree (sha256 816b5395d48c...)
    pc = lambda nm: anchor(PCIR, find_line(PCIR, r"define\s+" + nm + r"\s"), nm)
    out, ob = [], {"BAR0": 4, "BAR1": 0, "BAR2": 4, "BAR3": 0}	# originals OBSERVED in run w3a-n27
    def row(kind, off, mask, value, cite, tag, note, restore=None):
        out.append({"kind": kind, "blk": "CFG", "off": off, "mask": mask, "value": value, "cite": cite, "tag": tag, "note": note, **({"restore": restore} if restore else {})})
    sz = "Linux __pci_read_base order: write all ones, read, write original (probe.c:198-200; high half 239-242)"
    row("wait_eq", 0x04, 0xFFFF, 0, f"{pc('PCI_COMMAND')}; probe.c:188-191 (Linux itself clears the decode bits while sizing); observed command 0x0000 (w3a-n26/27)", TAG_SRC, "precondition: Command == 0 (MEM/IO decode off) before ANY BAR write")
    for nm, lo, sz_guard in (("BAR0", 0x10, 0xFFC00000), ("BAR2", 0x18, 0xFFC00000)):
        hi = lo + 4
        row("wait_eq", lo, FULL, ob[nm], "observed w3a-n27 (BAR0 = BAR2 = 0x00000004)", "observed", f"precondition: {nm} low still holds the observed original")
        row("wait_eq", hi, FULL, 0, "observed w3a-n27 (BAR1 = BAR3 = 0)", "observed", f"precondition: {nm} high half still 0")
        row("mmio_write", lo, FULL, FULL, f"{pc('PCI_BASE_ADDRESS_' + str(lo // 4 - 4))}; {sz}", TAG_SRC, f"{nm} low := 0xFFFFFFFF (sizing)", restore=f"{nm}_lo")
        row("wait_mask", lo, sz_guard, sz_guard, f"{sz}; size = lowest set bit of (read & ~0xF) (probe.c:116-118)", TAG_SRC, f"{nm} low read-back: bits [31:22] all 1 = size <= 4 MiB (the layout of 2b needs it; else STOP, restore)")
        row("read_only", lo, FULL, 0, "same", TAG_SRC, f"log {nm} low sizing readback (decode: size = ~(v & 0xFFFFFFF0) + 1)")
        row("mmio_write", lo, FULL, ob[nm], f"probe.c:200 (restore the original)", TAG_SRC, f"{nm} low := original", restore=f"{nm}_lo")
        row("mmio_write", hi, FULL, FULL, f"probe.c:240 (only valid because the type bits read 0x4 = 64-bit: {pc('PCI_BASE_ADDRESS_MEM_TYPE_64')})", TAG_SRC, f"{nm} high := 0xFFFFFFFF (sizing)", restore=f"{nm}_hi")
        row("wait_mask", hi, FULL, FULL, "probe.c:241-243; a high half that is not all ones means size > 4 GiB", TAG_SRC, f"{nm} high read-back must be 0xFFFFFFFF (size < 4 GiB) else STOP, restore")
        row("read_only", hi, FULL, 0, "same", TAG_SRC, f"log {nm} high sizing readback")
        row("mmio_write", hi, FULL, 0, "probe.c:242", TAG_SRC, f"{nm} high := original (0)", restore=f"{nm}_hi")
    for nm, lo, addr in (("BAR0", 0x10, 0x60000000), ("BAR2", 0x18, 0x60400000)):
        row("mmio_write", lo, FULL, addr | 4, "research 33 s.3: PCI address == CPU address (pcie.dtsi:75-76), type bits kept as read", TAG_GUESS, f"{nm} low := {addr:#x} | type bits (0x4)", restore=f"{nm}_lo")
        row("wait_eq", lo, FULL, addr | 4, "review 9 M2: the assignment must latch (exact for any size <= 4 MiB: address bits below the size are zero); one-shot, else STOP + restore", TAG_GUESS, f"{nm} low read-back must be {addr | 4:#010x}")
        row("wait_eq", lo + 4, FULL, 0, "review 9 M2: the high half was never written and must still be 0", TAG_GUESS, f"{nm} high read-back must still be 0")
    return out


def draft29():
    """S29..S33 rows (research 36 s.6, 37, 38): iATU outbound region 1 = MEM for BAR0, BAR0 window select, Command := MEM, then the first MEM read (build() adds them to the table). Every offset of region 1 comes from the rc.h macros."""
    an = lambda path, rx, start=1: anchor(path, find_line(path, rx, start), rx)
    O1 = lambda mac: ev(mac) - 0x300000
    vm = find_line(RC, r"static void exynos_pcie_rc_prog_viewport_mem_outbound")
    rcm = lambda rx: an(RC, rx, vm)
    rch = lambda mac: an(RCH, r"define " + mac + r"\s+0x30")
    out = []
    ob = "observed in run w3a-n28c"

    def row(step, kind, blk, off, mask, value, cite, tag, note, restore=None, **kw):
        out.append({"step": step, "kind": kind, "blk": blk, "off": off, "mask": mask, "value": value, "cite": cite, "tag": tag, "note": note, **({"restore": restore} if restore else {}), **kw})

    cr1, cr2, lb, ub, lim, lt, ut = (O1(f"PCIE_ATU_{n}_OUTBOUND1") for n in ("CR1", "CR2", "LOWER_BASE", "UPPER_BASE", "LIMIT", "LOWER_TARGET", "UPPER_TARGET"))
    assert (cr1, cr2, lb, ub, lim, lt, ut) == (0x200, 0x204, 0x208, 0x20C, 0x210, 0x214, 0x218)
    # preconditions (reads only)
    row(29, "wait_eq", "CFG", 0x04, 0xFFFF, 0, f"{ob} (R26 row=284: 0x00100000, Command 0x0000); {an(PCIR, r'define\s+PCI_COMMAND_MEMORY\s+0x2')}", "observed", "precondition: Command == 0 before the arm")
    row(29, "wait_eq", "CFG", 0x10, FULL, 0x60000004, f"{ob} (S28 assignment read back in-table); research 36 s.0", "observed", "precondition: BAR0 low holds the S28 assignment")
    row(29, "wait_eq", "CFG", 0x14, FULL, 0, f"{ob} (S28: BAR0 high 0)", "observed", "precondition: BAR0 high still 0")
    row(29, "wait_eq", "CFG", 0x80, FULL, 0x18001000, f"{ob} (R27 row=313 = 0x18001000); equals the restore constant", "observed", "precondition: PCI_BAR0_WIN still at its observed original")
    row(29, "wait_eq", "ATU", cr2, 0x80000000, 0, f"{ob} (R27 row=344 = 0); {rch('PCIE_ATU_CR2_OUTBOUND1')}", "observed", "precondition: region 1 disabled")
    row(29, "wait_eq", "ATU", cr1, FULL, 0, f"{ob} (R27 row=343 = 0); TYPE_MEM = 0: {an(RCH, r'define EXYNOS_PCIE_ATU_TYPE_MEM\s+\(0x0')}; Linux writes it at {rcm(r'CR1_OUTBOUND1, 4, EXYNOS_PCIE_ATU_TYPE_MEM')}", "observed", "precondition: CR1 is already TYPE_MEM (no write)")
    row(29, "wait_eq", "ATU", ub, FULL, 0, f"{ob} (R27 row=346 = 0); Linux writes res->start >> 32 = 0 at {rcm(r'UPPER_BASE_OUTBOUND1, 4, ')}", "observed", "precondition: UPPER_BASE already 0 (no write)")
    row(29, "wait_eq", "ATU", ut, FULL, 0, f"{ob} (R27 row=349 = 0); Linux writes upper_32_bits(start - offset) = 0 at {rcm(r'UPPER_TARGET_OUTBOUND1, 4,')}", "observed", "precondition: UPPER_TARGET already 0 (no write)")
    # region 1 = MEM window over BAR0 (Linux order, rc.c:1402-1414: base, limit, target, enable last; CR1/UPPER_* skipped, already at the written value)
    for off, val, nm, rx, key, tag, extra in (
            (lb, 0x60000000, "LOWER_BASE := 0x60000000 (MEM range start, pcie.dtsi:76)", r"LOWER_BASE_OUTBOUND1, 4, entry->res->start", "atu1_lbase_rst", TAG_SRC, ""),
            (lim, 0x6000FFFF, "LIMIT := 0x6000FFFF (BAR0 = 64 KiB observed, base + 0x10000 - 1; Linux uses start + SZ_2M - 1)", r"LIMIT_OUTBOUND1, 4, entry->res->start \+ SZ_2M - 1", "atu1_limit_rst", TAG_GUESS, "; BAR0 size 64 KiB: sizing readback 0xFFFF0004 (run w3a-n28c R28 row=355)"),
            (lt, 0x60000000, "LOWER_TARGET := 0x60000000 (PCI address == CPU address; offset 0 is a guess from the equal ranges numbers)", r"LOWER_TARGET_OUTBOUND1, 4,", "atu1_ltarget_rst", TAG_GUESS, "; value S28 wrote into BAR0 (observed)"),
            (cr2, 0x80000000, "CR2 := EXYNOS_PCIE_ATU_ENABLE (bit 31): region 1 ENABLED, the last ATU write", r"CR2_OUTBOUND1, 4, EXYNOS_PCIE_ATU_ENABLE", "atu1_cr2_off", TAG_SRC, f"; {an(RCH, r'define EXYNOS_PCIE_ATU_ENABLE\s+\(0x1 << 31\)')}")):
        mac = {lb: "LOWER_BASE", lim: "LIMIT", lt: "LOWER_TARGET", cr2: "CR2"}[off]
        row(29, "mmio_write", "ATU", off, FULL, val, f"{rcm(rx)}; {rch('PCIE_ATU_' + mac + '_OUTBOUND1')}{extra}; research 36 s.2", tag, nm, restore=key)
        row(29, "wait_eq", "ATU", off, FULL, val, "read-back of the row above (Linux has none, rc.c:1389-1415; our own gate; one-shot)", TAG_GUESS, f"read-back {nm.split(' ')[0]} must be {val:#010x}")
    # BAR0 window select -> ChipCommon (DHD does it before the first chip access)
    row(29, "mmio_write", "CFG", 0x80, FULL, 0x18000000, f"{an(DHDP, r'dhdpcie_bus_cfg_set_bar0_win.bus, si_enum_base.devid.')}; {an(SIU, r'OSL_PCI_WRITE_CONFIG.sii->osh, PCI_BAR0_WIN, 4, SI_ENUM_BASE')}; {an(HNDSOC, r'define SI_ENUM_BASE_DEFAULT\s+0x18000000')}", TAG_SRC, "PCI_BAR0_WIN := 0x18000000 (SI_ENUM_BASE: ChipCommon), as DHD", restore="bar0win_rst")
    row(29, "wait_eq", "CFG", 0x80, FULL, 0x18000000, "read-back of the row above (one-shot)", TAG_GUESS, "read-back PCI_BAR0_WIN must be 0x18000000")
    spr = an(DHDP, r"val = OSL_PCI_READ_CONFIG.osh, PCI_SPROM_CONTROL")
    row(29, "read_only", "CFG", 0x88, FULL, 0, f"{spr}: DHD aborts attach if all ones; {ob} 0x00080080 before the window write (R27 row=315)", TAG_SRC, "log PCI_SPROM_CONTROL after the window write (all ones = stop)", log=True)
    row(29, "wait_eq", "CFG", 0x88, FULL, 0x00080080, f"review 10 L3: research 36 s.3 stop condition, enforced (one-shot): a changed or all-ones PCI_SPROM_CONTROL aborts DHD attach ({spr}); {ob} 0x00080080 (R27 row=315)", "observed", "PCI_SPROM_CONTROL must still read 0x00080080 after the window write, else STOP + restore")
    row(29, "read_only", "CFG", 0xBC, FULL, 0, f"{ob} (R27 row=320: LNKSTA 0x1011 high half)", "observed", "log EP link control/status before the arm", log=True)
    row(29, "wait_eq", "CFG", 0xBC, 0xFFFF0000, 0x10110000, f"review 10 L3: research 36 R4 stop condition, enforced (one-shot): a changed LNKSTA (high half) means STOP; {ob} (R27 row=320: 0x1011 high half)", "observed", "LNKSTA (0xBE) must still read 0x1011 before the arm, else STOP + restore")
    row(29, "read_only", "CFG", 0x104, FULL, 0, f"{an(PCIR, r'define PCI_ERR_UNCOR_STATUS\s+0x04')} (AER base 0x100, header {ob} R27 row=337 = 0x13C10001)", TAG_GUESS, "log EP AER uncorrectable status before the arm", log=True)
    # ARM: MEM only
    row(29, "mmio_write", "CFG", 0x04, FULL, 0x00000002, f"{an(PCIR, r'define\s+PCI_COMMAND_MEMORY\s+0x2')}; DHD enables the device before the first BAR0 access ({an(DHDL, r'pci_enable_device', 1940)}); MASTER (0x4) is deliberately NOT set (research 36 s.1.1)", TAG_GUESS, "ARM: Command := MEM only (status half 0)", restore="cmd_rst")
    row(29, "wait_eq", "CFG", 0x04, 0xFFFF, 0x0002, "read-back of the row above (one-shot)", TAG_GUESS, "Command low half must read 0x0002")
    # S30: the read, in its own step so the pstore checkpoint and the `LINK S30 start` line precede the only risky access
    row(30, "read_only", "MEM", 0x0, FULL, 0, f"ChipCommon chipid at offset 0: {an(SBCHIPC, r'uint32\s+chipid;\s*/\* 0x0 \*/')}; DHD reads it as {an(SIU, r'w = R_REG.osh, &cc->chipid.')}", TAG_GUESS, "BLOCK PROBE: the first MEM TLP (BAR0+0 = ChipCommon chipid); a fault stops the run; a bus stall would not be recoverable (research 36 s.4)", probe=True)
    row(30, "read_only", "MEM", 0x0, FULL, 0, f"same; decode {an(SIU, r'sih->chip = w & CID_ID_MASK')}: id = low 16 bits, rev/pkg/cc/type above", TAG_GUESS, "log the chip id word (expect low 16 bits 0x4389; upper bits unpredicted)", log=True)
    row(30, "read_only", "CFG", 0xBC, FULL, 0, "link status again (a retrain or a lost link would show here)", TAG_GUESS, "log EP link control/status after the read", log=True)
    row(30, "read_only", "CFG", 0x104, FULL, 0, f"{an(PCIR, r'define PCI_ERR_UNCOR_STATUS\s+0x04')}; UR = bit 20 {an(PCIR, r'define\s+PCI_ERR_UNC_UNSUP\s+0x00100000')}, CTO = bit 14 {an(PCIR, r'define\s+PCI_ERR_UNC_COMP_TIME\s+0x00004000')}", TAG_GUESS, "log EP AER uncorrectable status after the read", log=True)
    row(30, "wait_eq", "MEM", 0x0, 0xFFFF, 0x4389, f"{an(BCMDEVS, r'define BCM4389_CHIP_ID\s+0x4389')}; any other value (including all ones) is a refusal", TAG_GUESS, "chip id must be 0x4389 (one-shot)")
    # S31 (research 37 s.9.1 run A, READ-ONLY, window stays 0x18000000): the three values first (so the logs exist even when a check stops the run), then the link / AER logs, then the one-shot checks
    r37 = "research 37 s.9.1 run A"
    row(31, "wait_eq", "CFG", 0x80, FULL, 0x18000000, f"{r37} precondition: no window move in run A; S29 wrote and read back 0x18000000 (observed run w3a-n30, HO:255; research 37 s.0)", "observed", "precondition: PCI_BAR0_WIN still 0x18000000 (ChipCommon), else STOP + restore")
    row(31, "read_only", "MEM", 0xFC, FULL, 0, f"{r37} step 2; ChipCommon eromptr: {an(SBCHIPC, r'uint32\s+eromptr;\s*/\* 0xfc')}, {an(SBCHIPC, r'define\s+CC_EROMPTR\s+0xfc')}; DHD reads it at {an(AIU, r'erombase = R_REG.sii->osh, &cc->eromptr.')}", TAG_SRC, "log eromptr = backplane address of the EROM (unknown, research 37 U1)", log=True)
    row(31, "read_only", "MEM", 0x1E0, FULL, 0, f"{r37} step 4; ChipCommon clk_ctl_st: {an(SBCHIPC, r'uint32\s+clk_ctl_st;\s*/\* 0x1e0')}, {an(HNDSOC, r'define\s+SI_CLK_CTL_ST\s+0x1e0')}; bits {an(HNDSOC, r'define\s+CCS_ALPAVAIL\s+0x00010000')}, {an(HNDSOC, r'define\s+CCS_HTAVAIL\s+0x00020000')}", TAG_SRC, "log clk_ctl_st (bit 16 ALPAVAIL, 17 HTAVAIL, 18/19 backplane on ALP/HT; research 37 U6)", log=True)
    row(31, "read_only", "MEM", 0xAC, FULL, 0, f"{r37} step 3; ChipCommon capabilities_ext: {an(SBCHIPC, r'uint32\s+capabilities_ext;\s*/\* 0xac')}; AOB_PRESENT (separate PMU core) = bit 0x40: brcmfmac v6.12 bcma_cc.h:226 (wlan-stage3, outside the hashed sources; research 37 s.1.4). DHD reads it only for ccrev >= 35 (siutils.c:495-496, cccaps_ext = R_REG); brcmfmac reads it unconditionally (brcmfmac-chip.c:1099-1101, wlan-stage3); ccrev of 4389 unknown (U1, settled by run B)", TAG_SRC, "log capabilities_ext (bit 0x40 = AOB present = separate PMU core)", log=True)
    row(31, "read_only", "CFG", 0xBC, FULL, 0, f"{r37} step 6; as S30", TAG_GUESS, "log EP link control/status after the reads", log=True)
    row(31, "read_only", "CFG", 0x104, FULL, 0, f"{r37} step 6; {an(PCIR, r'define PCI_ERR_UNCOR_STATUS\s+0x04')}", TAG_GUESS, "log EP AER uncorrectable status after the reads", log=True)
    row(31, "wait_eq", "MEM", 0xFC, 0xF8000FFF, 0x18000000, f"{r37} step 2 stop rule: all ones, low 12 bits != 0 or outside 0x18000000..0x1FFFFFFF is a refusal (a re-read of the logged word; the range is a guess: backplane enum range, SI_ENUM_BASE {an(HNDSOC, r'define SI_ENUM_BASE_DEFAULT\s+0x18000000')}; 4 KiB alignment: SI_CORE_SIZE {an(HNDSOC, r'define\s+SI_CORE_SIZE\s+0x1000')})", TAG_GUESS, "eromptr must be 4 KiB aligned inside 0x18000000..0x1FFFFFFF (one-shot; all ones fails it)")
    row(31, "wait_eq", "MEM", 0x0, FULL, 0x10034389, f"{r37} step 1: ChipCommon still answers after the reads, the FULL word as observed (run w3a-n30 R30 rd=0x10034389, HO:255; low 16 bits {an(BCMDEVS, r'define BCM4389_CHIP_ID\s+0x4389')}); any other word (including all ones) is a refusal", "observed", "chip id word must still be 0x10034389 (one-shot)")
    # S32 (research 37 s.9.1 run B): pin E = the eromptr observed in run w3a-n31 (S31 R31 eromptr word 0x18105000), the ONE new write cfg 0x80 := E (DHD ai_scan writes the full erombase), 896 read_only MEM dwords (BAR0+0..0xDFC, below ER_REMAPCONTROL), never more
    r37b = "research 37 s.9.1 run B"
    AIDMP = "RMerl/asuswrt-merlin.ng@bf4f84bb430fb9e3bcc482847f97b3201a1959f1 release/src-rt-5.04axhnd.675x/bcmdrivers/broadcom/net/wl/impl87/sys/src/include/aidmp.h:43 `#define ER_REMAPCONTROL 0xe00` (same value in yodaos-project/yodaos@d0d7bbc27 hardware/wifi/bcmdhd/driver/include/aidmp.h:49)"
    e_rd = an(AIU, r"erombase = R_REG.sii->osh, &cc->eromptr.")
    e_wr = an(AIU, r"OSL_PCI_WRITE_CONFIG.sii->osh, PCI_BAR0_WIN, 4, erombase", 190)
    winreg = an(PCICFG, r"define\s+PCI_BAR0_WIN\s+0x80")
    obs31 = "eromptr (CC+0xFC) = 0x18105000 observed in run w3a-n31 (S31 R31 log; low 12 bits 0, inside 0x18000000..0x1FFFFFFF)"
    row(32, "wait_eq", "CFG", 0x80, FULL, 0x18000000, f"{r37b} step 7 precondition: window still 0x18000000 (S29 wrote and read back it, observed run w3a-n30, HO:255)", "observed", "precondition: PCI_BAR0_WIN == 0x18000000 before the move, else STOP + restore")
    row(32, "wait_eq", "MEM", 0xFC, FULL, 0x18105000, f"{r37b} step 7: the window is moved only to the value the chip itself reports; {obs31}; DHD reads it at {e_rd}", "observed", "eromptr must still read exactly 0x18105000 through the 0x18000000 window (one-shot), else STOP")
    row(32, "mmio_write", "CFG", 0x80, FULL, 0x18105000, f"{r37b} step 7; DHD points the window at the EROM with the full erombase: {e_wr}; register {winreg} (BAR0 window = backplane address accessed by BAR0, 4 KiB core pages SI_CORE_SIZE {an(HNDSOC, r'define\s+SI_CORE_SIZE\s+0x1000')}); {obs31}", TAG_SRC, "PCI_BAR0_WIN := 0x18105000 (the EROM page): the only new write of run B", restore="bar0win_s32")
    row(32, "wait_eq", "CFG", 0x80, FULL, 0x18105000, "read-back of the row above (one-shot; our own gate, DHD has none)", TAG_GUESS, "read-back PCI_BAR0_WIN must be 0x18105000, else STOP + restore")
    cia1 = an(AIU, r"cia = get_erom_ent.sih, &eromptr, ER_TAG, ER_CI.", 200)
    dump_cite = f"{r37b} step 8: EROM dword i at BAR0+4*i, ascending, one 32-bit load each (DHD walk reads eromptr++ from the mapped page: {e_rd.split(':')[0]}:100, eromlim = eromptr + ER_REMAPCONTROL/4 {an(AIU, r'eromlim = eromptr . .ER_REMAPCONTROL', 200)}; ER_REMAPCONTROL = 0xE00: Broadcom aidmp.h {AIDMP} (review 13 M1); 0xE00..0xFFF are EROM-controller / integration-test registers, never read); STOP AT EOT: the first dword == 0x0000000F ends the dump (every later dump row is skipped, the window is restored); the table end without an EOT is a refusal. Observed run w3a-n32: EOT 0x0000000F at 0-based dword 217 (offset 0x364, row 637), reads past it returned zeros up to dword 340, then the capture ended: probe-run --timeout 600 expired at fboot+596 s (last usb line), so 'the phone hung' is a GUESS and unlikely, the host timeout is the likely cause (review 14 H1; the console pauses 3 s per 49 lines); the EOT type 0xF: brcmfmac-chip.c:27 DMP_DESC_EOT"
    for i in range(0xE00 // 4):
        row(32, "read_only", "MEM", 4 * i, FULL, 0, dump_cite if i == 0 else f"{r37b} step 8: EROM dword {i} (BAR0+{4 * i:#x})", TAG_GUESS, f"log EROM dword {i}" + (" (first descriptor: expected COMPONENT CIA)" if i == 0 else "") + " (EOT 0xF ends the dump)", log=True, eot=2 if i == 0xE00 // 4 - 1 else 1)
        if i == 0:
            row(32, "wait_eq", "MEM", 0x0, 0xF, 0x1, f"{r37b} step 9 (review 13 L2): stop on all-ones or zeros (read failure, R36 hazard R1); the first valid EROM entry is a component CIA (low nibble 0x1 = type COMPONENT + valid bit): {cia1}; brcmfmac DMP_DESC_COMPONENT = 0x1 (brcmfmac-chip.c:27-28, :920-929); the spec's zero-run stop is not expressible in a static table", TAG_GUESS, "first EROM dword: low nibble must be 0x1 (a COMPONENT descriptor; refuses all-ones, zeros, any other type), one-shot, else STOP + restore")
    row(32, "read_only", "CFG", 0xBC, FULL, 0, f"{r37b}; as S30", TAG_GUESS, "log EP link control/status after the dump", log=True)
    row(32, "read_only", "CFG", 0x104, FULL, 0, f"{r37b}; {an(PCIR, r'define PCI_ERR_UNCOR_STATUS\s+0x04')}", TAG_GUESS, "log EP AER uncorrectable status after the dump", log=True)
    # S33 (research 38, W-C2, READ-ONLY chip state): precondition = the S32 end state (window 0x18105000); four window moves, each only from its predecessor (the allowlist twin in wlanlink.c cfg_ok), each read back (one-shot); the exact offsets of research 38 s.3 per
    # window; the SYS_MEM core page (W4) is entered only after the SYS_MEM wrapper gate rows (core up: IOCTL & 3 == 1 and RESET_CTL & 1 == 0, aiutils.c:936-937) passed. The restore to 0x18000000 is the S32 teardown row T01 (it takes any of the new windows as old value)
    r38 = "research 38 s.3/s.4"
    ai = lambda rx: an(AIDMPH, rx)
    ioc, rcl, rst = ai(r"uint32\s+ioctrl;\s*/\* 0x408"), ai(r"uint32\s+resetctrl;\s*/\* 0x800"), ai(r"uint32\s+resetstatus;\s*/\* 0x804")
    pmu = lambda rx: an(SBCHIPC, rx, 50)
    up = f"core up iff (IOCTL & (FGC|CLK)) == CLK and (RESET_CTL & RESET) == 0 ({an(AIU, r'&ai->ioctrl\) & \(SICF_FGC \| SICF_CLOCK_EN\)', 900)}); AIRC_RESET = 1 ({an(AIDMPH, r'define\s+AIRC_RESET\s+1')})"
    def move(frm, to, nm, cite):
        row(33, "mmio_write", "CFG", 0x80, FULL, to, f"{r38} (decision s.1: cfg 0x80 = 4 KiB page base, brcmfmac masks addresses the same way); {cite}; only from {frm:#010x}", TAG_GUESS, f"PCI_BAR0_WIN := {to:#010x} ({nm})", restore="bar0win_s32")
        row(33, "wait_eq", "CFG", 0x80, FULL, to, "read-back of the row above (one-shot; our own gate), else STOP + restore", TAG_GUESS, f"read-back PCI_BAR0_WIN must be {to:#010x}")
    def rd(off, nm, cite):
        row(33, "read_only", "MEM", off, FULL, 0, f"{r38}; {nm}: {cite}", TAG_GUESS, f"log {nm} (BAR0+{off:#x})", log=True)
    row(33, "wait_eq", "CFG", 0x80, FULL, 0x18105000, f"{r38} precondition: S32 leaves cfg 0x80 = 0x18105000 (observed run w3a-n32b, restore only in the teardown)", "observed", "precondition: PCI_BAR0_WIN == 0x18105000 (S32 end state), else STOP + restore")
    move(0x18105000, 0x18012000, "PMU core", "PMU core base 0x18012000 decoded from the EROM (observed run w3a-n32b, erom-decode)")
    pc = pmu(r"uint32\s+pmucontrol;\s*/\* 0x600")
    rd(0x604, "PMU pmucapabilities", f"{pmu(r'uint32\s+pmucapabilities;\s*/\* 0x604')}; low byte = pmurev ({an(SBCHIPC, r'define PCAP_REV_MASK\s+0x000000ff')})")
    rd(0x600, "PMU pmucontrol", pc)
    rd(0x608, "PMU pmustatus", f"{pmu(r'uint32\s+pmustatus;\s*/\* 0x608')}; ALPAVAIL 0x8 {an(SBCHIPC, r'define\s+PST_ALPAVAIL\s+0x0008')}, HTAVAIL 0x4 {an(SBCHIPC, r'define\s+PST_HTAVAIL\s+0x0004')}")
    rd(0x618, "PMU min_res_mask", pmu(r"uint32\s+min_res_mask;\s*/\* 0x618"))
    rd(0x61C, "PMU max_res_mask", pmu(r"uint32\s+max_res_mask;\s*/\* 0x61C"))
    row(33, "wait_eq", "MEM", 0x604, 0xFF, 0x28, f"{r38} s.4 step 3: pmurev == the EROM PMU component rev 40 = 0x28 (observed run w3a-n32b, erom-decode) is a GUESS; placed AFTER the logs so a wrong guess loses no data; all ones fails it", TAG_GUESS, "pmucapabilities low byte must be 0x28 (one-shot), else STOP + restore")
    move(0x18012000, 0x18120000, "ARM CA7 wrapper", "ARM_CA7 wrapper 0x18120000 decoded from the EROM (observed run w3a-n32b)")
    rd(0x408, "ARM CA7 wrapper IOCTL", ioc)
    rd(0x800, "ARM CA7 wrapper RESET_CTL", rcl)
    rd(0x804, "ARM CA7 wrapper RESET_ST", rst)
    row(33, "wait_eq", "MEM", 0x800, 0xFFFFFFFF, 1, f"{r38} s.4 step 5, tightened by review 16 finding 3: the ARM CA7 must still be HELD IN RESET (RESET_CTL == 1, observed run w3a-n33) before S35 resets SYS_MEM and S36 halts it; a persisted out-of-reset (possibly running) CA7 becomes an S33 stop before any chip write; data already logged ({an(AIDMPH, r'define\s+AIRC_RESET\s+1')})", "observed", "ARM CA7 RESET_CTL must read 1 (held in reset, observed w3a-n33), else STOP + restore")
    move(0x18120000, 0x18126000, "SYS_MEM wrapper", "SYS_MEM wrapper 0x18126000 decoded from the EROM (observed run w3a-n32b)")
    rd(0x408, "SYS_MEM wrapper IOCTL", ioc)
    rd(0x800, "SYS_MEM wrapper RESET_CTL", rcl)
    rd(0x804, "SYS_MEM wrapper RESET_ST", rst)
    row(33, "wait_eq", "MEM", 0x800, 0xFFFFFFFE, 0, f"{r38} s.4 step 7: as the ARM CA7 RESET_CTL guard", TAG_GUESS, "SYS_MEM RESET_CTL & 0xFFFFFFFE must be 0 (one-shot), else STOP + restore")
    row(33, "read_only", "CFG", 0xBC, FULL, 0, f"{r38} step 10; as S30", TAG_GUESS, "log EP link control/status after the reads", log=True)
    row(33, "read_only", "CFG", 0x104, FULL, 0, f"{r38} step 10; {an(PCIR, r'define PCI_ERR_UNCOR_STATUS\s+0x04')}", TAG_GUESS, "log EP AER uncorrectable status after the reads", log=True)
    # ---- S34..S36 (research 40, W-C3): the first chip register writes. Each step is a strict prefix of the next run (--wlan-link=34|35|36). Every write has a read-back or a wait that stops the run; nothing is undone on the chip (the teardown restores the
    # window FIRST, T01/T02, and drops PERST at T20 and the module power WLAN_EN at T22: persistence of the chip state across WLAN_EN low is a GUESS, research 40 s.5/U-N5). The allowlist twin is wlanlink.c memw_ok (exact window / offset / value / predecessor tuples). ----
    r40 = "research 40 s.3/s.4"
    ai40 = lambda rx, start=1: an(AIU, rx, start)
    core_reset = {"rst1": ai40(r"W_REG.sii->osh, &ai->resetctrl, AIRC_RESET", 1240), "io1": ai40(r"W_REG.sii->osh, &ai->ioctrl, .bits . resetbits . SICF_FGC . SICF_CLOCK_EN.", 1240), "rst0": ai40(r"W_REG.sii->osh, &ai->resetctrl, 0.;", 1280),
                  "io2": ai40(r"W_REG.sii->osh, &ai->ioctrl, .bits . SICF_CLOCK_EN.", 1300), "wait": ai40(r"SPINWAIT\(\(R_REG.sii->osh, &ai->resetstatus\) != 0\), 300\);", 1260), "dly10": ai40(r"OSL_DELAY\(10\);", 1240), "dly1": ai40(r"OSL_DELAY\(1\);", 1320)}
    fgc, clk = an(HNDSOC, r"define\s+SICF_FGC\s+0x0002"), an(HNDSOC, r"define\s+SICF_CLOCK_EN\s+0x0001")
    halt = an(G4SIUH, r"define\s+SICF_CPUHALT\s+\(0x0020\)")

    def mv(step, frm, to, nm, cite):
        row(step, "mmio_write", "CFG", 0x80, FULL, to, f"{r40} (window = 4 KiB core page base, as S33); {cite}; only from {frm:#010x} (cfg_ok)", TAG_GUESS, f"PCI_BAR0_WIN := {to:#010x} ({nm})", restore="bar0win_s32")
        row(step, "wait_eq", "CFG", 0x80, FULL, to, "read-back of the row above (one-shot; our own gate), else STOP + restore", TAG_GUESS, f"read-back PCI_BAR0_WIN must be {to:#010x}")

    def rl(step, off, nm, cite):
        row(step, "read_only", "MEM", off, FULL, 0, f"{r40}; {nm}: {cite}", TAG_GUESS, f"log {nm} (BAR0+{off:#x})", log=True)

    def lg(step):
        row(step, "read_only", "CFG", 0xBC, FULL, 0, f"{r40}; as S30", TAG_GUESS, "log EP link control/status after the writes", log=True)
        row(step, "read_only", "CFG", 0x104, FULL, 0, f"{r40}; {an(PCIR, r'define PCI_ERR_UNCOR_STATUS\s+0x04')}", TAG_GUESS, "log EP AER uncorrectable status after the writes", log=True)

    def wq(step, off, mask, val, why, polls=1, us=0, cite=None, tag=TAG_GUESS, kind="wait_eq"):
        row(step, kind, "MEM", off, mask, val, cite or f"{r40}: {why}", tag, why, polls=polls, us=us)

    def dly(step, us, cite):
        row(step, "delay", None, 0, FULL, 0, cite, TAG_SRC, f"delay {us} us (DHD OSL_DELAY)", us=us)

    def ai_reset(step, nm, want, sfx):
        """DHD _ai_core_reset(bits, resetbits) for the wrapper window selected before (D/aiutils.c:1242-1325): the table unrolls ONE iteration of the release loop (U-N8). want = IOCTL after the assert (bits | resetbits | FGC | CLK), want & ~FGC after the release."""
        fin = want & ~0x2
        wq(step, 0x804, FULL, 0, f"{nm} RESET_ST == 0 before the reset assert (SPINWAIT 300 us, our table stops instead of continuing)", polls=30, us=10, cite=f"{r40}; {ai40(r'ensure there are no pending backplane operations', 1240)}")
        row(step, "mmio_write", "MEM", 0x800, FULL, 1, f"{r40}; _ai_core_reset step 2 {core_reset['rst1']}; AIRC_RESET = 1 ({an(AIDMPH, r'define\s+AIRC_RESET\s+1')}); allowlist: memw_ok", TAG_SRC, f"{nm} RESET_CTL := 1 (put the core into reset)")
        dly(step, 10, core_reset["dly10"])
        wq(step, 0x800, 1, 1, f"{nm} RESET_CTL & 1 must read 1 (the write took; one-shot)")
        wq(step, 0x804, FULL, 0, f"{nm} RESET_ST == 0 after the assert (DHD {core_reset['wait']})", polls=30, us=10)
        row(step, "mmio_write", "MEM", 0x408, FULL, want, f"{r40}; _ai_core_reset step 5 {core_reset['io1']}; FGC {fgc}; CLK {clk}" + sfx, TAG_SRC, f"{nm} IOCTL := {want:#x} (bits | resetbits | FGC | CLK)")
        wq(step, 0x408, 0x3FFF, want, f"{nm} IOCTL & 0x3FFF must read {want:#x} (DHD reads it back without a check, :1269; ours stops; one-shot)")
        wq(step, 0x804, FULL, 0, f"{nm} RESET_ST == 0 (DHD :1279)", polls=30, us=10)
        wq(step, 0x804, FULL, 0, f"{nm} RESET_ST == 0 before the release (DHD :1288)", polls=30, us=10)
        row(step, "mmio_write", "MEM", 0x800, FULL, 0, f"{r40}; _ai_core_reset step 7 {core_reset['rst0']} (ONE iteration of the DHD retry loop, U-N8)", TAG_SRC, f"{nm} RESET_CTL := 0 (take the core out of reset)")
        wq(step, 0x804, FULL, 0, f"{nm} RESET_ST == 0 after the release (DHD :1299)", polls=30, us=10)
        wq(step, 0x800, 1, 0, f"{nm} RESET_CTL & 1 must clear (poll 10 x 10 us)", polls=10, us=10)
        row(step, "mmio_write", "MEM", 0x408, FULL, fin, f"{r40}; _ai_core_reset step 8 {core_reset['io2']}; FGC dropped" + sfx, TAG_SRC, f"{nm} IOCTL := {fin:#x} (bits | CLK)")
        wq(step, 0x408, 0x3FFF, fin, f"{nm} IOCTL & 0x3FFF must read {fin:#x} (one-shot)")
        dly(step, 1, core_reset["dly1"])

    # S34: SRPWR request for domain 1 (ARM/BP/SDIO) through the PCIe core page
    srp = f"si_srpwr_request(0x2, 0x2): {an(SIU, r'r = .r . ~mask. . val;', 9300)}; DHD calls it with SRPWR_DMN1_ARMBPSD_MASK for a MULTIBP chip: {an(DHDP, r'mask = SRPWR_DMN1_ARMBPSD_MASK;', 790)}; 4389 is MULTIBP: {an(G4SIUH, r'BCM4389_CHIP.sih->chip.')}, {an(G4SIU, r'sih->_multibp_enable = TRUE;')}"
    pwr = an(PCIEC, r"uint32\s+powerctl;\s*/\* 0x1E8 \*/")
    req = an(SBCHIPC, r"define\s+SRPWR_REQON_SHIFT\s+\(8\)")
    stat = an(SBCHIPC, r"define\s+SRPWR_STATUS_SHIFT\s+\(16\)")
    row(34, "wait_eq", "CFG", 0x80, FULL, 0x18126000, f"{r40} precondition: S33 ends with cfg 0x80 = 0x18126000 (the SYS_MEM wrapper, observed run w3a-n33 before the trim)", "observed", "precondition: PCI_BAR0_WIN == 0x18126000 (S33 end state), else STOP + restore")
    mv(34, 0x18126000, 0x18001000, "PCIe core page", f"PCIe core page 0x18001000 decoded from the EROM (observed run w3a-n33, erom-decode); powerctl {pwr} (U-N3: the core page + 0x1E8 is the register DHD reaches via BAR0+0x2000+0x1E8 is a GUESS)")
    rl(34, 0x1E8, "PCIe powerctl before", f"{pwr}; PowerOnRequest[11:8] {req}, ExtPwrStatus[19:16] {stat}")
    row(34, "mmio_rmw", "MEM", 0x1E8, 0x200, 0x200, f"{r40}; {srp}; request value 0x2 << 8 = 0x200; allowlist: memw_ok (only bit 0x200, 0 -> 1)", TAG_SRC, "SRPWR domain 1 request: powerctl |= 0x200")
    wq(34, 0x1E8, 0x200, 0x200, "powerctl & 0x200 must read back 1 (the request write took; one-shot)")
    wq(34, 0x1E8, 0x20000, 0x20000, f"ExtPwrStatus bit 17 (domain 1 on) within 15 ms (150 x 100 us); DHD SPINWAITs PMU_MAX_TRANSITION_DLY = 15000 us: {an(SBCHIPC, r'define\s+PMU_MAX_TRANSITION_DLY\s+15000')}; a timeout means domain 1 did not power: STOP + restore, no wrapper write follows", polls=150, us=100, kind="wait_mask", tag=TAG_SRC)
    rl(34, 0x1E8, "PCIe powerctl after", f"{pwr}; status bit 17 set = domain 1 up (U-N3/U-N4)")
    lg(34)
    # S35: SYS_MEM wrapper core reset sequence, the up-gate, coreinfo / bankidx / bankinfo
    sm = "SYS_MEM wrapper"
    mv(35, 0x18001000, 0x18126000, sm, "SYS_MEM wrapper 0x18126000 decoded from the EROM (observed run w3a-n33)")
    rl(35, 0x408, f"{sm} IOCTL before", "pre-state 0 (observed run w3a-n33)")
    rl(35, 0x800, f"{sm} RESET_CTL before", "pre-state 1 (observed run w3a-n33)")
    rl(35, 0x804, f"{sm} RESET_ST before", "pre-state 0 (observed run w3a-n33)")
    ai_reset(35, sm, 0x3, "; bits = resetbits = 0 for si_core_reset(sysmem, 0, 0)")
    rl(35, 0x408, f"{sm} IOCTL after", "expect 0x1")
    rl(35, 0x800, f"{sm} RESET_CTL after", "expect 0")
    rl(35, 0x804, f"{sm} RESET_ST after", "expect 0")
    up = f"core up iff (IOCTL & (FGC|CLK)) == CLK and (RESET_CTL & RESET) == 0 ({an(AIU, r'&ai->ioctrl\) & \(SICF_FGC \| SICF_CLOCK_EN\)', 900)})"
    wq(35, 0x408, 3, 1, f"SYS_MEM up gate 1/3: IOCTL & 3 == 1 (one-shot), else STOP + restore: the core page is not entered; {up}", tag=TAG_SRC)
    wq(35, 0x800, 1, 0, f"SYS_MEM up gate 2/3: RESET_CTL & 1 == 0 (one-shot), else STOP + restore; {up}", tag=TAG_SRC)
    wq(35, 0x804, FULL, 0, "SYS_MEM up gate 3/3: RESET_ST == 0 (one-shot), else STOP + restore (review 15 finding 2)", tag=TAG_SRC)
    mv(35, 0x18126000, 0x18026000, "SYS_MEM core", "SYS_MEM core base 0x18026000 decoded from the EROM (observed run w3a-n33); entered only after the SYS_MEM up gate")
    ci = f"{an(G4SBSYS, r'uint32\s+coreinfo;')}; rev 9 < 12 uses the OLD masks nb = coreinfo & 0x1F ({an(G4SBSYS, r'define\s+SYSMEM_SRCI_SRNB_MASK\s+0x1f')}), nrb = (coreinfo & 0x3E0) >> 5 ({an(G4SBSYS, r'define\s+SYSMEM_SRCI_ROMNB_MASK\s+0x3e0')}); {an(SIU, r'if .si_corerev.sih. < 12.', 7030)}; brcmfmac decodes the same word with 0xF0 (U-N2)"
    rl(35, 0x000, "SYS_MEM coreinfo", ci)
    row(35, "mmio_write", "MEM", 0x10, FULL, 0, f"{r40}; bankidx := 0 for bank index i + nrb with i = 0 and nrb = 0: {an(SIU, r'W_REG.sii->osh, &regs->bankidx, bankidx.;', 6955)} ({an(G4SBSYS, r'define\s+SYSMEM_BANKIDX_REG\s+0x10')}); allowlist memw_ok: only 0, only if live coreinfo != all ones, nrb == 0 and nb >= 1", TAG_SRC, "bankidx := 0 (select RAM bank 0)")
    dly(35, 10, an(SIU, r"define SI_BANKINFO_DELAY_USEC\s+10u", 6955))
    rl(35, 0x10, "SYS_MEM bankidx", "read back, expect 0 (U-N6)")
    rl(35, 0x40, "SYS_MEM bankinfo (bank 0)", f"{an(G4SBSYS, r'define\s+SYSMEM_BANKINFO_REG\s+0x40')}; banksize = 8192 * ((bankinfo & 0x7F) + 1): {an(G4SBSYS, r'define\s+SYSMEM_BANKINFO_SZMASK\s+0x7f')}, {an(G4SBSYS, r'define\s+SYSMEM_BANKINFO_SZBASE\s+8192')}")
    wq(35, 0x10, FULL, 0, "bankidx must read back 0 (one-shot; placed AFTER the logs so a mismatch loses no data)")
    lg(35)
    # S36: ARM CA7 halt
    arm = "ARM CA7 wrapper"
    mv(36, 0x18026000, 0x18120000, arm, "ARM CA7 wrapper 0x18120000 decoded from the EROM (observed run w3a-n33)")
    rl(36, 0x408, f"{arm} IOCTL before", "pre-state 0 (observed run w3a-n33)")
    rl(36, 0x800, f"{arm} RESET_CTL before", "pre-state 1 (observed run w3a-n33)")
    rl(36, 0x804, f"{arm} RESET_ST before", "pre-state 0 (observed run w3a-n33)")
    ai_reset(36, arm, 0x23, f"; bits = resetbits = SICF_CPUHALT 0x20: {an(DHDP, r'si_core_reset.bus->sih, SICF_CPUHALT, SICF_CPUHALT.', 10100)}; {halt}")
    rl(36, 0x408, f"{arm} IOCTL after", "expect 0x21 (CPUHALT | CLK); a different word means CPUHALT did not latch (U-N1)")
    rl(36, 0x800, f"{arm} RESET_CTL after", "expect 0")
    rl(36, 0x804, f"{arm} RESET_ST after", "expect 0")
    lg(36)
    return out


def finish():
    meta = build()
    srcs = {SRC_NAMES[p]: hashlib.sha256(p.read_bytes()).hexdigest()[:16] for p in SRC_NAMES}
    core = {"rows": rows, "teardown": tear}
    sha = hashlib.sha256(json.dumps(core, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
    doc = {"_doc": "GENERATED by tools/gen_wlan_seq.py from ~/pixelios-artifacts/refs/wlan-stage1 and wlan-stage2 (docs/research/29 sections 2 and 14); do not edit. sha256 covers rows + teardown and is pinned in tools/test-bluejay-boot.py.",
           "table_sha256": sha, "sources_sha256_16": srcs, "default_last_step": 19, "last_step": 36, "steps": meta["steps"], "unknown": meta["unknown"],
           "kinds": list(KINDS), "blocks": list(BLOCKS), "rows": rows, "teardown": tear}
    return doc


def dump(doc):
    out = ["{"]
    keys = list(doc)
    for i, k in enumerate(keys):
        v = doc[k]
        comma = "," if i < len(keys) - 1 else ""
        if k in ("rows", "teardown"):
            out.append(f' "{k}": [')
            for j, r in enumerate(v):
                out.append("  " + json.dumps(r, sort_keys=True, separators=(", ", ": ")) + ("," if j < len(v) - 1 else ""))
            out.append(" ]" + comma)
        else:
            out.append(f' "{k}": ' + json.dumps(v, sort_keys=True, separators=(", ", ": ")) + comma)
    out.append("}")
    return "\n".join(out) + "\n"


# ======================================================================= gs201 (cheetah, `--soc gs201`) =======================================================================
# The gs201 table: S00 to S27 (bluejay milestones A1-A5: link L0, link report, iATU layout, CFG0 region + endpoint id, endpoint config dump). Same interpreter, same row kinds, same step numbers
# as gs101. What differs (device/google/cheetah/docs/WIFI-BT-RESEARCH-2026-11-19.md, section "Wi-Fi PCIe link-up on gs201"): WLAN_EN is gph2-4 (the PERST bank), the PHY isolation word is
# PMU 0x18063EC4 and Linux releases it in resumed_phydown() at probe (use-phy-isol-en is absent on gs201, so rc_poweron never touches it), the PHY cal is pcie-exynos-gs201-rc-cal.c (reset-value
# check, PCS 0x184 in the power-down pair, a lane-1 loop, UDBG debug writes), the pinctrl pad values come from the gs201 dtsi. rc.c / rc.h / common.h are byte-identical to bluejay's.
# Steps whose gs201 behaviour has no exact source stay out (everything listed in GS201_DEVIATIONS / GS201_OPEN).
# S28 to S36 (BAR sizing/assignment, iATU region 1, BAR0 window, chip id, EROM, chip state, SRPWR, SYS_MEM reset, ARM halt) talk to the BCM4389 endpoint, which is the same chip as bluejay's (observed
# run cycle-20261119T214112Z: 14E4:4441, subsystem 4389/14E4, BAR0/BAR2 type 0x4, the same config words as bluejay A5), through the same RC (rc.c/rc.h byte-identical, the same CFG/MEM/ATU addresses).
# Their rows are CARRIED OVER from the gs101 table (G101, sha-pinned in sources_sha256_16): same kinds, blocks, offsets, masks, values and order; only the cites/tags change (an "observed" value is kept
# observed when the cheetah S26/S27 run read the same value, else it becomes a guess and stays a one-shot gate), plus the gs201 deltas of g_chip_rows(): two exact BAR sizing gates (the BAR0 64 KiB /
# BAR2 4 MiB layout S29 and the /sweet-wlan tcm rely on) and the S34 / S35 skips (srp) that bluejay needed to reach S36 (runs w3a-n34 / w3a-n35).
GS201_LAST = 36
GS201_RUN27 = "cycle-20261119T214112Z"	# cheetah --wlan-link=27, table sha 02d6ffc18b166482, observed 2026-11-19 (logs/, not in git): `LINK R26/R27 row=N rd=V` lines
# (blk, off) -> (row id in the gs201 table, value read) of that run: the reset / original values the S28 / S29 preconditions and their teardown rows rely on. The row ids are checked against the table below.
GS201_OBS27 = {("CFG", 0x04): (328, 0x00100000), ("CFG", 0x10): (331, 0x4), ("CFG", 0x14): (332, 0x0), ("CFG", 0x18): (333, 0x4), ("CFG", 0x1C): (334, 0x0), ("CFG", 0x80): (357, 0x18001000),
               ("CFG", 0x88): (359, 0x00080080), ("CFG", 0xBC): (364, 0x10110000), ("CFG", 0x100): (381, 0x13C10001), ("ATU", 0x200): (387, 0x0), ("ATU", 0x204): (388, 0x0), ("ATU", 0x208): (389, 0x0),
               ("ATU", 0x20C): (390, 0x0), ("ATU", 0x210): (391, 0xFFF), ("ATU", 0x214): (392, 0x0), ("ATU", 0x218): (393, 0x0)}
GS201_OBS = "run cycle-20261119T193303Z (cheetah WLBT_STATE, observed 2026-11-19: gph2 CON 0x0, DAT 0x2, PUD 0x00111101, DRV 0x0, CONPDN 0xAAA, PUDPDN 0x00111111; PMU 0x18063EC4 = 0)"
GS201_DEVIATIONS = []	# (step, what, cite): Linux accesses the generator deliberately does NOT turn into rows
GS201_OPEN = []		# (step, what): behaviour with no exact gs201 source; left out


def g_an(path, rx, start=1):
    return anchor(path, find_line(path, rx, start), rx)


def g_dts_node(start_rx, path=None):
    """(first_line, text) of the DTS node whose header line matches start_rx (to its closing `};` at the same indent)."""
    path = path or DTS
    ls = lines(path)
    a = find_line(path, start_rx)
    ind = len(ls[a - 1]) - len(ls[a - 1].lstrip("\t"))
    for b in range(a, len(ls)):
        if ls[b].rstrip() == "\t" * ind + "};":
            return a, "\n".join(ls[a - 1:b + 1])
    raise SystemExit(f"{path.name}: node {start_rx!r} not closed")


def g_need(cond, msg):
    if not cond:
        raise SystemExit("gs201 source check failed: " + msg)


def check_dt_gs201():
    """The DT facts the gs201 rows rely on, from the captured cheetah DT (merged truth) and the gs201 dtsi (names), against soc.json "wlan". Returns cites."""
    soc = json.loads(SOC.read_text())["wlan"]
    n0, node = g_dts_node(r"^\tpcie@14520000 \{$")
    for prop in ("num-lanes = <0x01>;", 'use-ia = "true";', "ip-ver = <0x984500>;", "pcie-clk-num = <0x00>;", "phy-clk-num = <0x00>;", "pmu-offset = <0x3ec4>;", "ch-num = <0x01>;",
                 "gpios = <0x190 0x00 0x01>;", "pcie,wlan-gpio = <0x190 0x04 0x01>;", "samsung,syscon-phandle = <0xf3>;", "ranges = <0x82000000 0x00 0x60000000 0x00 0x60000000 0x00 0xff0000>;",
                 "max-link-speed = <0x02>;", "ep-device-type = <0x01>;", "pinctrl-0 = <0x191 0x192 0x3ac 0x3ad 0x3ae>;"):
        g_need(prop in node, f"DTS pcie@14520000 lost `{prop}`")
    g_need("use-phy-isol-en" not in node, "DTS pcie@14520000 now has use-phy-isol-en: rc_poweron would RMW the isolation itself (rc.c:3388), S05's cite changes")
    reg = re.search(r"\breg = <([^>]+)>;", node).group(1).split()
    names = re.findall(r'"([^"]+)"', re.search(r"reg-names = ([^;]+);", node).group(1))
    regs = {nm: int(reg[3 * i + 1], 16) for i, nm in enumerate(names)}
    want = {"elbi": "elbi", "phy": "pma", "dbi": "dbi", "pcs": "pcs", "config": "cfg", "ia": "ia"}
    for dtn, key in want.items():
        g_need(regs[dtn] == int(soc[key], 0), f"soc.json wlan {key} {soc[key]} != DTS reg '{dtn}' {regs[dtn]:#x}")
    b = dt_blocks()		# the gs201-pcie.dtsi pcie_1 reg list by comment names (same values as the DTS)
    for nm, key in (("elbi base", "elbi"), ("phy base", "pma"), ("DBI base", "dbi"), ("phy pcs base", "pcs"), ("configuration space", "cfg"), ("I/A space", "ia")):
        g_need(b[nm] == int(soc[key], 0), f"gs201-pcie.dtsi '{nm}' {b[nm]:#x} != soc.json wlan {key}")
    g_need(int(soc["mem"], 0) == 0x60000000 and int(soc["atu"], 0) == int(soc["dbi"], 0) + ev(re.search(r"\((0x3 << 20)\)", lines(DWH)[find_line(DWH, r"define DEFAULT_DBI_ATU_OFFSET") - 1]).group(1)),
           "soc.json wlan mem must be the ranges start 0x60000000, atu = dbi + DEFAULT_DBI_ATU_OFFSET")
    _, pmu = g_dts_node(r"^\tsystem-controller@18060000 \{$")
    g_need("reg = <0x00 0x18060000 0x10000>;" in pmu and "phandle = <0xf3>;" in pmu and int(soc["pmu_alive"], 0) == 0x18060000, "pmu syscon 0xf3 is no longer 0x18060000")
    g_need(int(soc["pmu_pcie1_iso"], 0) == int(soc["pmu_alive"], 0) + 0x3EC4 and int(soc["pmu_pcie0_iso"], 0) == int(soc["pmu_alive"], 0) + 0x3EC0, "pmu_pcie1/0_iso != pmu_alive + 0x3ec4/0x3ec0")
    _, gph2 = g_dts_node(r"^\t\tgph2 \{$")
    g_need("phandle = <0x190>;" in gph2, "DTS gph2 is no longer phandle 0x190")
    g_need(int(soc["gph2"], 0) == 0x14440000 and int(soc["gph2_perst_pin"], 0) == 0 and int(soc["gph2_en_pin"], 0) == 4, "soc.json wlan gph2 / pins changed")
    cites = {
        "node": f"cheetah-DTS:{n0}",
        "lanes": g_an(DT_COMMON, r"num-lanes = <1>;", find_line(DT_COMMON, r"pcie,wlan-gpio") - 10),
        "en": g_an(DT_COMMON, r"pcie,wlan-gpio = <&gph2 4 0x1"),
        "perst": g_an(DT_PCIE, r"gpios = <&gph2 0 0x1", find_line(DT_PCIE, r"pcie_1:")),
        "pmuoff": g_an(DT_PCIE, r"pmu-offset = <0x3ec4>"),
        "pmu0": g_an(DT_PCIE, r"pmu-offset = <0x3ec0>"),
        "syscon": g_an(DT_SOC, r"pmu_system_controller: system-controller@18060000"),
        "clk": g_an(DT_PCIE, r"pcie-clk-num = <0>", find_line(DT_PCIE, r"pcie_1:")),
        "ipver": g_an(DT_PCIE, r"ip-ver = <0x984500>", find_line(DT_PCIE, r"pcie_1:")),
        "cfg": g_an(DT_PCIE, r"0x0\s+0x60FFE000\s+0x2000\s*/\*\s*configuration space", find_line(DT_PCIE, r"pcie_1:")),
        "ranges": g_an(DT_PCIE, r"ranges = <0x82000000 0 0x60000000 0 0x60000000 0 0xFF0000>", find_line(DT_PCIE, r"pcie_1:")),
        "wlanpins": g_an(DT_WLAN, r"pinctrl-0 = <&pcie1_clkreq &pcie1_perst &cfg_wlanen &wlan_host_wake &wlan_dev_wake>"),
        "isol_parse": g_an(RC, r'of_property_read_string\(np, "use-phy-isol-en"'),
    }
    g_need("gs201/gs201-cloudripper-wlan.dtsi" in DT_CHEETAH.read_text(), "gs201-cheetah-common.dtsi no longer includes gs201-cloudripper-wlan.dtsi")
    cites["wlaninc"] = g_an(DT_CHEETAH, r'#include "gs201/gs201-cloudripper-wlan.dtsi"')
    return cites


def pin_regs_gs201():
    """bank_type_6 of pinctrl-gs201.c (the gph2 bank's type): register offsets and field widths, plus the cite."""
    txt = PINC.read_text()
    m = re.search(r"bank_type_6\s*=\s*\{\s*\.fld_width\s*=\s*\{\s*([\d, ]+),\s*\},\s*\.reg_offset\s*=\s*\{\s*([^}]+),\s*\},", txt)
    g_need(m is not None, "pinctrl-gs201.c bank_type_6 not found")
    widths = [int(x) for x in m.group(1).replace(" ", "").strip(",").split(",")]
    offs = [int(x, 16) for x in m.group(2).replace(" ", "").strip(",").split(",")]
    g_need(re.search(r'EXYNOS9_PIN_BANK_EINTG\(bank_type_6, 6, 0x0, "gph2"', txt) is not None, "gph2 is no longer bank_type_6 at pctl offset 0x0")
    return dict(zip(("CON", "DAT", "PUD", "DRV", "CONPDN", "PUDPDN"), zip(offs, widths))), g_an(PINC, r"static struct samsung_pin_bank_type bank_type_6")


def dts_pin_props(name):
    """samsung,* values of the compiled DTS pin node `name` under pinctrl@14440000 (the cross-check of the dtsi tokens)."""
    _, node = g_dts_node(r"^\t\t" + re.escape(name) + r" \{$")
    return {k: int(v, 16) for k, v in re.findall(r"samsung,([\w-]+) = <(0x[0-9a-f]+)>;", node)}


def cal_ops2(fname, markers=()):
    """Ordered ops of a gs201 cal function for ONE lane (num-lanes = 1, check_dt_gs201): ('write', blk, off, val, line), ('rmw', blk, off, mask, val, l0, l1), ('delay_us', us, line), ('marker', text, line),
    ('reset_check', off, val, line) for the PMA reset-value loop, ('udbg', off, val, line) for exynos_udbg_write, ('dbg_read', blk, off, line) for a register read inside a dev_dbg argument.
    `for (i = 0; i < num_lanes; ...)` runs once (i = 0); `for (i = 0; i < 2; ...)` is unrolled (i = 0, 1); `phy_base_regs += (i * 0x800)` moves the PMA base. Any other statement is an error."""
    first, body = function_body(CAL, fname)
    toks, buf, bl, in_c = [], "", 0, False
    for idx, raw in enumerate(body):
        ln, t = first + idx, raw.strip()
        if in_c:
            if "*/" not in t:
                continue
            in_c, t = False, t.split("*/", 1)[1].strip()
        mc = re.fullmatch(r"/\*\s*(.*?)\s*\*/", t)
        if mc:
            toks += [(ln, "#marker " + mk) for mk in markers if mk in mc.group(1)]
            continue
        if t.startswith("/*") and "*/" not in t:
            in_c = True
            continue
        t = re.sub(r"/\*.*?\*/", "", t).strip()
        if not t:
            continue
        buf, bl = ((buf + " " + t) if buf else t), (bl or ln)
        if buf.endswith((";", "{", "}")):
            toks.append((bl, buf))
            buf, bl = "", 0
    g_need(not buf and toks[0][1].endswith("{") and toks[-1][1] == "}", f"{fname}: body not parsed")
    ops, st = [], {"pma": 0, "pend": None}
    bases = {"phy_base_regs": "PMA", "phy_pcs_base_regs": "PCS", "elbi_base_regs": "ELBI", "exynos_pcie->phy_base": "PMA", "exynos_pcie->phy_pcs_base": "PCS"}

    def block(seq, k):
        depth, j = 0, k
        while j < len(seq):
            t = seq[j][1]
            depth += t.endswith("{") - (t == "}")
            if depth == 0:
                return seq[k + 1:j], j + 1
            j += 1
        raise SystemExit(f"{fname}: unbalanced block at {seq[k][0]}")

    def addr(base, off):
        blk = bases[base]
        return blk, int(off, 16) + (st["pma"] if base == "phy_base_regs" else 0)

    def run(seq, i_val):
        k = 0
        while k < len(seq):
            ln, t = seq[k]
            k += 1
            if t.startswith("#marker "):
                ops.append(("marker", t[8:], ln))
                continue
            m = re.fullmatch(r"for \(i = 0; i < (num_lanes|\d+); i\+\+\) \{", t)
            if m:
                inner, k = block(seq, k - 1)
                if any("reset_table[i]" in x for _, x in inner):
                    tab0 = find_line(CAL, r"static const struct pcie_reg reset_table\[(\d+)\] = \{")
                    n = int(re.search(r"\[(\d+)\]", lines(CAL)[tab0 - 1]).group(1))
                    ents = []
                    for j in range(tab0, tab0 + n):
                        me = re.fullmatch(r"\s*\{\s*(0x[0-9A-Fa-f]+),\s*(0x[0-9A-Fa-f]+)\s*\},?", lines(CAL)[j])
                        g_need(me is not None, f"reset_table entry at gs201-cal.c:{j + 1}")
                        ents.append((int(me.group(1), 16), int(me.group(2), 16), j + 1))
                    g_need(m.group(1) == str(n) and [x for _, x in inner] == ["val = readl(phy_base_regs + reset_table[i].offset);",
                           'if (val != reset_table[i].val) dev_err(exynos_pcie->pci->dev, "off=%x, exp=0x%x, act=0x%x\\n", reset_table[i].offset, reset_table[i].val, val);'],
                           "the reset-value loop changed")
                    ops.extend(("reset_check", o, v, ln, jl) for o, v, jl in ents)
                    continue
                for iv in range(1 if m.group(1) == "num_lanes" else int(m.group(1))):
                    run(inner, iv)
                continue
            if re.fullmatch(r"if \(num_lanes == 2\) \{", t):
                _, k = block(seq, k - 1)
                continue
            if re.fullmatch(r"if \(num_lanes == 2\) [^{]*;", t):
                continue
            if re.fullmatch(r"(void __iomem \*\w+ = [\w>-]+|int num_lanes = exynos_pcie->num_lanes|u32 \w+);", t):
                continue
            if t == "phy_base_regs = exynos_pcie->phy_base;":
                st["pma"] = 0
                continue
            if t == "phy_base_regs += (i * 0x800);":
                st["pma"] += i_val * 0x800
                continue
            if t.startswith(("dev_dbg(", "logbuffer_log(", "dev_err(", "dev_info(")):
                for b, o in re.findall(r"readl\(([\w>-]+) \+ (0x[0-9A-Fa-f]+)\)", t):
                    blk, off = addr(b, o)
                    ops.append(("dbg_read", blk, off, ln))
                continue
            m = re.fullmatch(r"val = readl\(([\w>-]+) \+ (0x[0-9A-Fa-f]+)\);", t)
            if m:
                blk, off = addr(m.group(1), m.group(2))
                st["pend"] = {"blk": blk, "off": off, "set": 0, "clr": 0, "line": ln}
                continue
            m = re.fullmatch(r"val (\|=|&=) (.+);", t)
            if m and st["pend"]:
                x, p = ev(m.group(2)), st["pend"]
                if m.group(1) == "|=":
                    p["set"], p["clr"] = p["set"] | x, p["clr"] & ~x
                else:
                    p["clr"], p["set"] = p["clr"] | ((~x) & FULL), p["set"] & ~((~x) & FULL)
                continue
            m = re.fullmatch(r"writel\((\w+), ([\w>-]+) \+ (0x[0-9A-Fa-f]+)\);", t)
            if m:
                blk, off = addr(m.group(2), m.group(3))
                if m.group(1) == "val":
                    p = st["pend"]
                    g_need(p and p["blk"] == blk and p["off"] == off, f"gs201-cal.c:{ln}: writel(val) without the matching readl")
                    ops.append(("rmw", blk, off, (p["set"] | p["clr"]) & FULL, p["set"] & FULL, p["line"], ln))
                    st["pend"] = None
                else:
                    ops.append(("write", blk, off, int(m.group(1), 16), ln))
                continue
            m = re.fullmatch(r"(u|m)delay\((\d+)\);", t)
            if m:
                ops.append(("delay_us", int(m.group(2)) * (1 if m.group(1) == "u" else 1000), ln))
                continue
            m = re.fullmatch(r"exynos_udbg_write\(exynos_pcie, (0x[0-9A-Fa-f]+), (0x[0-9A-Fa-f]+)\);", t)
            if m:
                ops.append(("udbg", int(m.group(2), 16), int(m.group(1), 16), ln))
                continue
            raise SystemExit(f"gs201-cal.c:{ln}: unparsed statement {t!r}")
    run(toks[1:-1], 0)
    g_need(st["pend"] is None, f"{fname}: a readl without its writel")
    return ops


def g_retag(x, obs, cmp_mask=FULL):
    """cite/tag of a carried-over gs101 row or teardown row x on gs201: `observed` stays observed only when the cheetah run GS201_RUN27 read the same value at (blk, off) (under the row's mask), else it
    becomes a guess (the row is a one-shot gate or a write of the bluejay value); other tags are kept. Returns (cite, tag)."""
    src = f"carried over from the gs101 table {x['id'] if isinstance(x['id'], str) else 'row ' + str(x['id'])} (S{x.get('step', x.get('requires')):02d}; same BCM4389 endpoint, same RC): {x['cite']}"
    if x["tag"] != "observed":
        return src, x["tag"]
    o = obs.get((x["blk"], x["off"]))
    m = x["mask"] & cmp_mask
    if o is not None and (o[1] & m) == (x["value"] & m):
        return f"observed on gs201 too: run {GS201_RUN27} row={o[0]} rd={o[1]:#010x} (compared under mask {m:#x}); {src}", "observed"
    return f"bluejay observation, UNOBSERVED on gs201 (the row is a one-shot gate / the bluejay value; a different gs201 value stops the run before the next write): {src}", TAG_GUESS


def g_chip_rows():
    """S28 to S36 on gs201: the gs101 table's rows, same order and access set (kind, blk, off, mask, value, delay, polls, probe/log/eot), re-tagged by g_retag, the teardown links kept by name; plus the
    gs201 deltas: the exact sizing gates after the two BAR low sizing logs of S28, and the srp flags of S34 (powerctl log + request) and S35 (coreinfo log). Returns (the gs101 doc, the observation map)."""
    g101 = json.loads(G101.read_text())
    g_need(g101["last_step"] == 36 and [t["id"] for t in g101["teardown"] if t["requires"] >= 28] == [f"T{i:02d}" for i in range(1, 13)], "gs101 table: S36 last, T01..T12 = the S28/S29/S32 teardown head")
    obs = {}
    for (blk, off), (rid, val) in GS201_OBS27.items():		# the run's row ids must be the logged rows of this (unchanged) S26/S27 part of the table
        r = rows[rid]
        g_need(r["blk"] == blk and r["off"] == off and r["kind"] == "read_only" and r.get("log") and r["step"] in (26, 27), f"GS201_OBS27 {blk} {off:#x}: row {rid} is not its logged S26/S27 read")
        obs[(blk, off)] = (rid, val)
    n28 = 0
    for d in (x for x in g101["rows"] if x["step"] >= 28):
        cite, tag = g_retag(d, obs)
        srp = 0
        if d["step"] == 34 and d["kind"] == "read_only" and d["blk"] == "MEM" and d["off"] == 0x1E8 and "before" in d.get("note", ""):
            srp, cite = 1, cite + "; gs201: the run records `domain 1 already up` when ExtPwrStatus bit 17 and PowerOnRequest bit 9 are both set and the word is not all ones (bluejay run w3a-n34 read 0x00030300; wlanlink.c memw_ok refuses that word: PowerDomain id [31:28] = 0), and then skips the request row (srp 2)"
        if d["step"] == 34 and d["kind"] == "mmio_rmw":
            srp, cite = 2, cite + "; gs201: skipped (no write) when the powerctl log row recorded `domain 1 already up`; the read-back and the status wait below still run"
        if d["step"] == 35 and d["kind"] == "read_only" and d["blk"] == "MEM" and d["off"] == 0x0 and "coreinfo" in d.get("note", ""):
            srp, cite = 3, cite + "; gs201: the run records `ROM banks present` when the word is not all ones and (coreinfo & 0x3E0) != 0 (bluejay run w3a-n35 read 0x00000115 = nrb 8), then skips the bankidx write and its read-back wait (memw_ok refuses bankidx with nrb != 0; S36 needs no bank)"
        add(d["step"], d["kind"], d["blk"], d["off"], d["mask"], d["value"], us=d["delay_us"], polls=d["polls"], cite=cite, tag=tag, note=d.get("note"),
            restore=f"g101_{d['restore']}" if d["restore"] else None, probe=d.get("probe", False), log=d.get("log", False), eot=d.get("eot", 0), srp=srp)
        if d["step"] == 28 and d["kind"] == "read_only" and d["blk"] == "CFG" and d["off"] in (0x10, 0x18):
            want = {0x10: 0xFFFF0004, 0x18: 0xFFC00004}[d["off"]]
            add(28, "wait_eq", "CFG", d["off"], FULL, want, polls=1, tag=TAG_GUESS,
                cite=f"gs201 gate (not in the gs101 table): the exact sizing read-back bluejay showed (run w3a-n28c R28: BAR0 0xFFFF0004 = 64 KiB, BAR2 0xFFC00004 = 4 MiB, 64-bit memory BAR); S29's region 1 LIMIT 0x6000FFFF and the /sweet-wlan tcm range rest on it; unobserved on gs201",
                note=f"ONE-SHOT gate: BAR{0 if d['off'] == 0x10 else 2} low sizing read-back must be exactly {want:#010x}, else STOP + restore (the BAR originals are written back by the teardown)")
            n28 += 1
    g_need(n28 == 2, "S28: the two BAR low sizing log rows")
    GS201_DEVIATIONS.extend([
        (28, "two exact one-shot sizing gates after the BAR0 / BAR2 low sizing logs (0xFFFF0004 / 0xFFC00004): Linux accepts any size (probe.c:116-118); the shim's fixed layout does not", "gs101 table S28 rows"),
        (34, "the SRPWR request write is skipped when powerctl already reads ExtPwrStatus bit 17 + PowerOnRequest bit 9 (DHD si_srpwr_request writes regardless, siutils.c:9336); bluejay's memw_ok refused the observed word 0x00030300", "gs101 table S34 rows"),
        (35, "the bankidx select (write + read-back wait) is skipped when coreinfo shows ROM banks (DHD selects bank i + nrb, siutils.c:6971); memw_ok only allows bankidx := 0 with nrb == 0", "gs101 table S35 rows"),
    ])
    return g101, obs


def g_chip_teardown(g101, obs):
    """The gs101 teardown head T01..T12 (requires S28/S29/S32), same rows and order, re-tagged (the Command word is compared on its low half: the status half is RW1C), keyed g101_Txx."""
    for t in g101["teardown"]:
        if t["requires"] < 28:
            continue
        cite, tag = g_retag(t, obs, 0xFFFF if (t["blk"], t["off"]) == ("CFG", 0x04) else FULL)
        add_t(t["requires"], t["kind"], t["blk"], t["off"], t["mask"], t["value"], us=t["delay_us"], polls=t["polls"], cite=cite, tag=tag, note=t.get("note"), key=f"g101_{t['id']}")


STEP_NAMES_GS201 = {k: v for k, v in STEP_NAMES.items() if k <= GS201_LAST}
STEP_NAMES_GS201.update({
    0: "preconditions (one-shot reads: the start state the run expects, incl. the gph2 pad fields S07 changes and the teardown restores)",
    2: "WLAN_EN (gph2-4) output low", 3: "WLAN_EN (gph2-4) high", 4: "wait for the module",
    5: "PHY isolation release (EL3 RMW, audited helper; Linux: resumed_phydown at probe, rc.c:2686)",
    7: "pinctrl 'active' state (pcie1_perst, pcie1_clkreq, cfg_wlanen mux; perst/clkreq pads)",
    8: "PHY all-power-down clear (PMA + PCS 0x184)",
    10: "PHY config A: the gs201 PMA reset-value check (one-shot gates), input clk path, PCS mux W/A",
    13: "PHY reset release and extras (XO config, AFC; the UDBG debug writes are left out)",
    25: "READ-ONLY iATU layout: DBI header/version/viewport words + the unrolled outbound region 0 registers at DBI+0x300000, logged, then 7 one-shot gates (region 0 holds the reset values S26's teardown writes back) (explicit --wlan-link=25 only; no writes)",
    28: STEP_NAMES[28] + "; gs201: carried over from the gs101 table, plus one-shot gates on the exact sizing read-backs (BAR0 0xFFFF0004 = 64 KiB, BAR2 0xFFC00004 = 4 MiB, bluejay's layout)",
    34: STEP_NAMES[34] + "; gs201: the request write is skipped (no write) when powerctl already shows ExtPwrStatus bit 17 and PowerOnRequest bit 9 (srp, as bluejay after run w3a-n34)",
    35: STEP_NAMES[35] + "; gs201: the bankidx write and its read-back wait are skipped (no write) when coreinfo shows ROM banks (srp, as bluejay after run w3a-n35)",
})


def build_gs201():
    EL = find_line(RC, r"^static int exynos_pcie_rc_establish_link")
    dtc = check_dt_gs201()
    pr, prc = pin_regs_gs201()
    soc = json.loads(SOC.read_text())["wlan"]
    EN, PE = int(soc["gph2_en_pin"], 0), int(soc["gph2_perst_pin"], 0)
    CON, DAT = pr["CON"][0], pr["DAT"][0]
    fm = lambda reg, pin: ((1 << pr[reg][1]) - 1) << (pin * pr[reg][1])		# the field of `pin` in register `reg`
    fv = lambda reg, pin, v: v << (pin * pr[reg][1])
    lay = f"{prc} (CON +0x0 w4, DAT +0x4 w1, PUD +0x8 w4, DRV +0xC w4, CONPDN +0x10 w2, PUDPDN +0x14 w4)"
    logrow = dict(log=True)

    # ---- S00 preconditions: one-shot, nothing written if one fails ----
    add(0, "wait_eq", "GPH2", DAT, fm("DAT", EN), 0, polls=1, cite=f"observed {GS201_OBS}; {dtc['en']}; {lay}", tag="observed", note="WLAN_EN gph2-4 reads low")
    add(0, "wait_eq", "GPH2", CON, fm("CON", EN), 0, polls=1, cite=f"observed {GS201_OBS}; {dtc['en']}; {lay}", tag="observed", note="WLAN_EN CON field 0 = input (the pin config the teardown restores)")
    add(0, "wait_eq", "GPH2", DAT, fm("DAT", PE), 0, polls=1, cite=f"observed {GS201_OBS}; {dtc['perst']}; {lay}", tag="observed", note="PERST gph2-0 reads low")
    add(0, "wait_eq", "GPH2", CON, fm("CON", PE) | fm("CON", 1), 0, polls=1, cite=f"observed {GS201_OBS}; {dtc['perst']}; {lay}", tag="observed", note="PERST (pin 0) and CLKREQ (pin 1) CON fields 0 = input (the pin config the teardown restores)")
    pads = {"PUD": 0x00111101, "DRV": 0x0, "CONPDN": 0xAAA, "PUDPDN": 0x00111111}		# observed GS201_OBS; the fields of pins 0/1 are what S07 changes and the teardown restores
    for reg, word in pads.items():
        m01 = fm(reg, PE) | fm(reg, 1)
        add(0, "wait_eq", "GPH2", pr[reg][0], m01, word & m01, polls=1, cite=f"observed {GS201_OBS}; {lay}; bits = the pin 0/1 fields", tag="observed",
            note=f"gph2 {reg} pins 0/1 hold the observed start value ({word & m01:#x} of {word:#x}): the S07 pad teardown writes exactly this back (CR-17)")
    add(0, "wait_eq", "PMU", 0x3EC4, 1, 0, polls=1, cite=f"observed {GS201_OBS}; {g_an(RCH, r'define PCIE_PHY_CONTROL_MASK')}; {dtc['pmuoff']}", tag="observed", note="PHY isolation word 0x18063EC4 bit 0 = 0 (isolated)")
    add(0, "read_only", "PMU", 0x3EC0, cite=dtc["pmu0"], note="PCIe0 isolation word 0x18063EC0, logged")

    # ---- S01 to S04 gpio (rc.c is bluejay's, byte-identical) ----
    l = find_line(RC, r"devm_gpio_request_one\(dev, exynos_pcie->perst_gpio")
    c01 = anchor(RC, l + 1, r"GPIOF_OUT_INIT_LOW")
    add(1, "gpio_dat", "GPH2", DAT, fm("DAT", PE), 0, cite=c01, note="gpio_request_one OUT_INIT_LOW: DAT first", restore="perst_low")
    add(1, "gpio_con", "GPH2", CON, fm("CON", PE), fv("CON", PE, 1), cite=c01, note="then the CON field := OUTPUT (1)", restore="perst_in")
    c02 = g_an(RC, r"gpio_direction_output\(exynos_pcie->wlan_gpio, 0\)")
    add(2, "gpio_dat", "GPH2", DAT, fm("DAT", EN), 0, cite=f"{c02}; wlan gpio = {dtc['en']}", restore="wlan_low")
    add(2, "gpio_con", "GPH2", CON, fm("CON", EN), fv("CON", EN, 1), cite=c02, restore="wlan_in")
    add(3, "gpio_dat", "GPH2", DAT, fm("DAT", EN), fm("DAT", EN), cite=f"{anchor(DHD, find_line(DHD, r'gpio_direction_output\(wlan_reg_on, 1\)', 595), r'wlan_reg_on, 1')} (dhd_wlan_power(1); wl_reg_on = <&gph2 4> {g_an(DT_WLAN, r'wl_reg_on = <&gph2 4 0x1>')})", restore="wlan_low")
    add(4, "delay", us=200000, cite=f"{g_an(DHD, r'msleep\(WIFI_TURNON_DELAY\)')}; {g_an(DHDH, r'define DEFAULT_WIFI_TURNON_DELAY\s+200')} (200 ms)")
    # ---- S05 isolation: Linux on gs201 releases it in resumed_phydown() at probe (unconditional), not in rc_poweron (use_phy_isol_con false: no use-phy-isol-en in the DT) ----
    iso = g_an(RC, r"exynos_pcie_phy_isolation\(exynos_pcie, PCIE_PHY_BYPASS\);", find_line(RC, r"^void exynos_pcie_rc_resumed_phydown"))
    rmw = g_an(PDEL3, r"PRIV_REG_OPTION_RMW,", find_line(PDEL3, r"^int rmw_priv_reg"))
    add(5, "smc_iso", "PMU", 0x3EC4, 1, 1, cite=f"{iso} (exynos_pcie_rc_resumed_phydown, called from probe {g_an(RC, r'exynos_pcie_rc_resumed_phydown\(pp\);')}); {g_an(RC, r'ret = rmw_priv_reg\(exynos_pcie->pmu_alive_pa \+')} -> {rmw} "
        f"({g_an(SMCH, r'define SMC_CMD_PRIV_REG\s+\(0x82000504\)')}, {g_an(EL3H, r'define PRIV_REG_OPTION_RMW\s+2')}); pa = syscon {dtc['syscon']} + {dtc['pmuoff']}; bit 0 = {g_an(RCH, r'define PCIE_PHY_CONTROL_MASK')}, value BYPASS = {g_an(COM, r'define PCIE_PHY_BYPASS')}",
        note="EL3 RMW through the audited helper (x1 = WLAN_PMU_PCIE1_ISO = 0x18063EC4, x2 = 2, x3 = 1, x4 = 1). gs201 has no use-phy-isol-en (" + dtc["isol_parse"] + " leaves use_phy_isol_con false), so rc_poweron skips its own call (rc.c:3388-3389); Linux releases the isolation once at probe and keeps it released", restore="iso_clear")
    add(6, "delay", us=0, cite=f"{dtc['clk']} (DTS pcie-clk-num = phy-clk-num = <0x00>, {dtc['node']})", note="no clk-framework clocks: pcie-clk-num = phy-clk-num = 0 (rc.c:1212-1248)")

    # ---- S07 pinctrl 'active' (pcie_1 pinctrl-0 of gs201-cloudripper-wlan.dtsi; values = the dtsi tokens, cross-checked against the compiled DTS nodes) ----
    for node, path, pin in (("pcie1_perst", DT_PINCTRL, PE), ("pcie1_clkreq", DT_PINCTRL, 1), ("cfg_wlanen", DT_WLAN, EN)):
        props, line = dt_node(path, node)
        v = dt_value(props["pin-function"])
        g_need(dts_pin_props(node)["pin-function"] == v, f"{node}: dtsi pin-function != DTS")
        add(7, "gpio_con", "GPH2", CON, fm("CON", pin), fv("CON", pin, v), cite=f"{SRC_NAMES[path]}:{line}; {dtc['wlanpins']}", note=f"{node}: pinctrl 'active' mux", restore={"pcie1_clkreq": "clkreq_in"}.get(node))
    for node, pin in (("pcie1_clkreq", 1), ("pcie1_perst", PE)):		# as gs101 review M1: no WLAN_EN pad rows, its pad keeps its start state
        props, line = dt_node(DT_PINCTRL, node)
        dp = dts_pin_props(node)
        for key, reg in (("pin-pud", "PUD"), ("pin-drv", "DRV"), ("pin-con-pdn", "CONPDN"), ("pin-pud-pdn", "PUDPDN")):
            if key in props:
                v = dt_value(props[key])
                g_need(dp[key] == v, f"{node} {key}: dtsi {v} != DTS {dp[key]}")
                add(7, "mmio_rmw", "GPH2", pr[reg][0], fm(reg, pin), fv(reg, pin, v), cite=f"gs201-pinctrl.dtsi:{line} ({key} = {props[key]} = {v}); {g_an(PINS_C, r'static int samsung_pinconf_rw')}", note=f"{node} {reg}", restore=f"pad_{reg}")
    GS201_DEVIATIONS.append((7, "wlan_host_wake (gpa6-1, FAR_ALIVE pinctrl, func EINT, pull-down) and wlan_dev_wake (gph2-5 input, pull-down) are in pcie_1 pinctrl-0 but not applied; cfg_wlanen pad fields (pud none, con-pdn prev, pud-pdn none) not applied (gs101 review M1)", dtc["wlanpins"]))
    GS201_DEVIATIONS.append((7, "Linux applies pinctrl 'active' (and turns on the SysMMU, use-sysmmu = true) after the isolation release; the SysMMU enable (rc.c:3416-3418) is not replayed: it guards endpoint DMA, which A1-A5 never start (guess that link training does not need it)", g_an(RC, r"pcie_sysmmu_enable\(pcie_ch_to_hsi\(ch_num\)\)")))

    # ---- S08 to S13: the gs201 cal ----
    probed = set()
    probe_at = {"PMA": (0x3F0, g_an(RC, r"0x03F0, BIT\(3\)"), "the first access to the PMA; Linux reads this register (PLL lock)"),
                "PCS": (0x184, g_an(CAL, r"val = readl\(phy_pcs_base_regs \+ 0x184\);"), "the first access to the PCS; Linux reads this register in phy_all_pwrdn"),
                "ELBI": (0x2C8, g_an(RCH, r"define PCIE_ELBI_RDLH_LINKUP\s+0x2C8"), "the first access to the ELBI (RDLH_LINKUP)")}

    def probe(step, blk):
        if blk in probe_at and blk not in probed:
            probed.add(blk)
            off, c, why = probe_at[blk]
            add(step, "read_only", blk, off, cite=c, probe=True, tag=TAG_GUESS, note=f"BLOCK PROBE: {why}. Unreadable = stop")

    def emit(step, op):
        if op[0] in ("write", "rmw", "reset_check", "dbg_read"):
            probe(step, op[1] if op[0] in ("write", "rmw", "dbg_read") else "PMA")
        if op[0] == "write":
            add(step, "mmio_write", op[1], op[2], FULL, op[3], cite=f"gs201-cal.c:{op[-1]}", restore="phy_pwrdn")
        elif op[0] == "rmw":
            add(step, "mmio_rmw", op[1], op[2], op[3], op[4], cite=f"gs201-cal.c:{op[5]}-{op[6]}", restore="phy_pwrdn")
        elif op[0] == "delay_us":
            add(step, "delay", us=op[1], cite=f"gs201-cal.c:{op[-1]}")
        elif op[0] == "reset_check":
            add(step, "wait_eq", "PMA", op[1], FULL, op[2], polls=1, cite=f"gs201-cal.c:{op[4]} (reset_table) checked at gs201-cal.c:{op[3]}-{op[3] + 5}: readl != val -> dev_err",
                note=f"PMA +{op[1]:#x} must read its reset value {op[2]:#x} (whole word, as Linux compares); Linux only logs a mismatch, the shim STOPS before the PHY config (one-shot gate)")
        elif op[0] == "dbg_read":
            add(step, "read_only", op[1], op[2], cite=f"gs201-cal.c:{op[3]} (the readl inside dev_dbg: 'XO clock configuration')", note="logged read-back of the RMW above", **logrow)
        elif op[0] == "udbg":
            pass
        else:
            raise SystemExit(f"unexpected op {op}")
    for op in cal_ops2("exynos_pcie_rc_phy_all_pwrdn_clear"):
        emit(8, op)
    add(9, "read_only", "PMA", 0x5FC, cite=g_an(RC, r"OC Initial Status check") + " (0x5FC at the next line)", note="logged only")
    step, udbg = 10, []
    for op in cal_ops2("exynos_pcie_rc_pcie_phy_config", markers=("PHY CMN_RST, INIT_RST, PORT_RST Assert", "pma_setting", "PHY CMN_RST, PORT_RST Release")):
        if op[0] == "marker":
            step = {"PHY CMN_RST, INIT_RST, PORT_RST Assert": 11, "pma_setting": 12, "PHY CMN_RST, PORT_RST Release": 13}[op[1]]
            continue
        if op[0] == "udbg":
            udbg.append(op)
        emit(step, op)
    g_need(len(udbg) > 0, "no UDBG writes found (the deviation text below would be stale)")
    GS201_DEVIATIONS.append((13, f"{len(udbg)} exynos_udbg_write() debug-dump writes (UDBG block 0x14560000 + 0xC000..0xC618, gs201-cal.c:{udbg[0][-1]}-{udbg[-1][-1]}: 'Debug settings. Enabling internal dump function', trace signal selection, dump_enable, interrupt_enable) are NOT rows: a debug trace unit, not part of link bring-up (guess); the UDBG block is not in the allowlist", f"gs201-cal.c:{udbg[0][-1]}"))

    # ---- S14 to S23: rc.c (byte-identical to bluejay's) ----
    iops = ia_ops()
    g_need(iops[0][1] == "ELBI" and iops[0][2] == 0x388, "I/A sequence start changed")
    add(14, "mmio_write", "ELBI", 0x388, FULL, iops[0][3], cite=f"rc.c:{iops[0][4]} (use-ia = \"true\", {dtc['node']})", restore="phy_pwrdn")
    add(14, "read_only", "IA", 0x000, cite=f"rc.c:{iops[-1][4]}", probe=True, tag=TAG_GUESS, note="BLOCK PROBE: the first access to the I/A block; Linux only WRITES it (IA_EN = the last write), so readability is a guess. Unreadable = stop")
    for op in iops[1:]:
        add(14, "mmio_write", "IA", op[2], FULL, op[3], cite=f"rc.c:{op[4]}", restore="phy_pwrdn")
    l0 = find_line(RC, r"check pll lock", EL)
    for name, rx in (("PLL", r"0x03F0"), ("CDR", r"0x0E0C"), ("OC", r"0x0DE8")):
        l = find_line(RC, rx, l0)
        m = re.search(r"(0x[0-9A-Fa-f]+),\s*(BIT\(\d+\)|0x[0-9a-f]+),\s*(BIT\(\d+\)|0x[0-9a-f]+),", " ".join(lines(RC)[l - 1:l + 1]))
        off, msk, val = int(m.group(1), 16), ev(m.group(2)), ev(m.group(3))
        g_need(msk == val, f"{name} wait mask != value")
        stl = find_line(RC, r"for \(i = 0; i < 10000; i\+\+\)", find_line(RC, r"^static int check_exynos_pcie_reg_status"))
        add(15, "wait_mask", "PMA", off, msk, val, us=1, polls=10000, cite=f"rc.c:{l} (loop rc.c:{stl}-{stl + 8}: 10000 x udelay(1)); bits = {m.group(2)}", note=f"{name}; Linux only logs a failure and goes on, the shim STOPS (later steps need the lock)")
    spr = ev("SOFT_PWR_RESET")
    ls = find_line(RC, r"Soft Power RST", EL)
    add(16, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), spr, 0, cite=anchor(RC, ls + 2, r"val &= ~SOFT_PWR_RESET"), restore="soft_reset")
    add(16, "delay", us=1000, cite=anchor(RC, ls + 5, r"mdelay\(1\)"))
    add(16, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), spr, spr, cite=anchor(RC, ls + 6, r"val \|= SOFT_PWR_RESET"), restore="soft_reset")
    add(16, "read_only", "PMA", 0xE18, cite=anchor(RC, ls + 9, r"0x0E18"), note="OC ok after the soft power reset: bit 7; logged only")
    l = find_line(RC, r"exynos_elbi_write\(exynos_pcie, 0x04, 0x80\)", EL)
    add(17, "mmio_write", "ELBI", 0x80, FULL, 0x04, cite=anchor(RC, l, r"0x04, 0x80"), restore="soft_reset", note="DEVICE_TYPE of the sub controller = RC")
    ns = ev("SOFT_NON_STICKY_RESET")
    l = find_line(RC, r"NON-sticky RST", EL)
    add(18, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), ns, ns, cite=anchor(RC, l + 2, r"val \|= SOFT_NON_STICKY_RESET"), restore="soft_reset")
    add(18, "delay", us=12, cite=anchor(RC, l + 4, r"usleep_range\(10, 12\)"), note="upper bound of usleep_range(10, 12)")
    add(18, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), ns, 0, cite=anchor(RC, l + 5, r"val &= ~SOFT_NON_STICKY_RESET"), restore="soft_reset")
    add(18, "delay", us=1000, cite=anchor(RC, l + 7, r"mdelay\(1\)"))
    add(18, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), ns, ns, cite=anchor(RC, l + 8, r"val \|= SOFT_NON_STICKY_RESET"), restore="soft_reset")
    l = find_line(RC, r"exynos_pcie_rc_wr_own_conf\(pp, 0x890, 4, 0x12000\)", EL)
    add(19, "read_only", "DBI", 0x000, cite=f"rc.c:{l}", probe=True, tag=TAG_GUESS, note="BLOCK PROBE: the first access to the DBI (vendor/device id word); unreadable = stop")
    add(19, "mmio_write", "DBI", 0x890, FULL, 0x12000, cite=anchor(RC, l, r"0x890, 4, 0x12000"), note="EQ off", restore="soft_reset")
    l = find_line(RC, r"gpio_set_value\(exynos_pcie->perst_gpio, 1\)", EL)
    add(20, "gpio_dat", "GPH2", DAT, fm("DAT", PE), fm("DAT", PE), cite=anchor(RC, l, r"perst_gpio, 1"), restore="perst_low")
    lu = find_line(RC, r"usleep_range\(20000, 22000\)", EL)
    add(20, "delay", us=22000, cite=anchor(RC, lu, r"20000, 22000") + f" (EP_BCM_WIFI branch rc.c:{lu - 1}; ep-device-type = <EP_BCM_WIFI> {g_an(DT_COMMON, r'ep-device-type = <EP_BCM_WIFI>')})", note="upper bound of usleep_range(20000, 22000)")
    lq = find_line(RC, r"val = exynos_elbi_read\(exynos_pcie, PCIE_APP_REQ_EXIT_L1_MODE\)", EL)
    add(21, "mmio_rmw", "ELBI", ev("PCIE_APP_REQ_EXIT_L1_MODE"), ev("APP_REQ_EXIT_L1_MODE") | ev("L1_REQ_NAK_CONTROL_MASTER"), ev("APP_REQ_EXIT_L1_MODE") | ev("L1_REQ_NAK_CONTROL_MASTER"), cite=f"rc.c:{lq}-{lq + 3}", restore="soft_reset")
    add(21, "mmio_write", "ELBI", ev("PCIE_LINKDOWN_RST_CTRL_SEL"), FULL, ev("PCIE_LINKDOWN_RST_MANUAL"), cite=anchor(RC, lq + 4, r"PCIE_LINKDOWN_RST_MANUAL, PCIE_LINKDOWN_RST_CTRL_SEL"), restore="soft_reset")
    lc = find_line(RC, r"val = exynos_elbi_read\(exynos_pcie, PCIE_QCH_SEL\)", EL)
    anchor(RC, lc + 1, r"ip_ver >= 0x889500")
    add(21, "mmio_rmw", "ELBI", ev("PCIE_QCH_SEL"), ev("CLOCK_GATING_PMU_MASK") | ev("CLOCK_GATING_APB_MASK") | ev("CLOCK_GATING_AXI_MASK"), 0, cite=f"rc.c:{lc + 1}-{lc + 7} (ip_ver 0x984500 >= 0x889500, {dtc['ipver']})", restore="soft_reset")
    add(21, "mmio_write", "ELBI", ev("PCIE_MSTR_PEND_SEL_NAK"), FULL, ev("NACK_ENABLE"), cite=anchor(RC, find_line(RC, r"exynos_elbi_write\(exynos_pcie, NACK_ENABLE", EL), r"NACK_ENABLE"), restore="soft_reset")
    add(21, "mmio_write", "ELBI", ev("PCIE_DBI_L1_EXIT_DISABLE"), FULL, ev("DBI_L1_EXIT_DISABLE"), cite=anchor(RC, find_line(RC, r"exynos_elbi_write\(exynos_pcie, DBI_L1_EXIT_DISABLE", EL), r"DBI_L1_EXIT_DISABLE"), restore="soft_reset")
    add(22, "delay", us=0, cite=anchor(RC, find_line(RC, r"dw_pcie_setup_rc\(pp\);", EL), r"dw_pcie_setup_rc") + " (call site; exynos_pcie_setup_rc on the next line)", tag=TAG_GUESS,
        note="S22 deliberately skipped as on gs101: RC config-space setup not transcribed (runtime values); not required for LTSSM link training; the endpoint config reads of S26/S27 need no S22 (observed on bluejay, run w3a-n26/n27)")
    unknown.append({"step": 22, "what": "dw_pcie_setup_rc() (generic DWC host code) and the DBI writes of exynos_pcie_setup_rc() (rc.c:2720-2790)",
                    "why": "the same blocker as the gs101 table (rc.c is byte-identical): MSI address (a DMA allocation), the PCIe capability offset found by a runtime walk, and the PCS rx-elecidle bracket of every own-conf access; skipped with one 0 us delay row"})
    add(23, "mmio_write", "ELBI", ev("PCIE_APP_LTSSM_ENABLE"), FULL, ev("PCIE_ELBI_LTSSM_ENABLE"), cite=anchor(RC, find_line(RC, r"PCIE_ELBI_LTSSM_ENABLE, PCIE_APP_LTSSM_ENABLE", EL), r"LTSSM_ENABLE"), restore="ltssm_off")
    lw = find_line(RC, r"while \(count < MAX_TIMEOUT\)", EL)
    add(23, "wait_eq", "ELBI", ev("PCIE_ELBI_RDLH_LINKUP"), ev("PCIE_ELBI_LTSSM_STATE_MASK"), ev("S_L0"), us=12, polls=ev("MAX_TIMEOUT"), cite=f"rc.c:{lw}-{lw + 9} (MAX_TIMEOUT common.h:20 polls of usleep_range(10, 12)); bits = PCIE_ELBI_LTSSM_STATE_MASK", note="LTSSM == L0")

    # ---- S24 READ-ONLY link report (RC DBI/ELBI reads, logged) ----
    cg = lambda path, rx, start=1: f"{SRC_NAMES[path]}:{find_line(path, rx, start)}"
    pcr = lambda nm: cg(PCIR, r"define\s+" + nm + r"\s")
    for off, c, tg, nt in ((0x000, f"{cg(RC, r'rd_own_conf\(pp, PCI_VENDOR_ID, 4, &val\)')} ({pcr('PCI_VENDOR_ID')})", TAG_SRC, "vendor/device id word"),
                           (0x004, f"{cg(DWHOST, r'dw_pcie_readl_dbi\(pci, PCI_COMMAND\)')} ({pcr('PCI_COMMAND')})", TAG_SRC, "command/status"),
                           (0x008, pcr("PCI_CLASS_REVISION"), TAG_SRC, "class (high 24 bits; 0x0604xx = PCI bridge expected) / revision"),
                           (0x034, f"{cg(RC, r'rc_dbi_base \+ PCI_CAPABILITY_LIST')} ({pcr('PCI_CAPABILITY_LIST')})", TAG_SRC, "capability pointer (low byte)"),
                           (0x040, f"{cg(RCH, r'define PM_CAP_OFFSET\s+0x40')}", TAG_GUESS, "expected PM capability header (driver constant)"),
                           (0x070, f"{cg(RCH, r'define PCIE_CAP_OFFSET\s+0x70')}", TAG_GUESS, "expected PCIe capability header (driver constant)"),
                           (0x07C, f"{cg(RCH, r'define PCIE_CAP_OFFSET\s+0x70')} + {pcr('PCI_EXP_LNKCAP')}", TAG_GUESS, "expected LNKCAP (valid only if the PCIe capability is at 0x70)"),
                           (0x080, f"{cg(RCH, r'define PCIE_CAP_OFFSET\s+0x70')} + {pcr('PCI_EXP_LNKCTL')}", TAG_GUESS, "expected LNKCTL / LNKSTA (valid only if the PCIe capability is at 0x70)"),
                           (0x0A0, f"{cg(RCH, r'define PCIE_CAP_OFFSET\s+0x70')} + {pcr('PCI_EXP_LNKCTL2')}", TAG_GUESS, "expected LNKCTL2 / LNKSTA2 (valid only if the PCIe capability is at 0x70)"),
                           (0x710, cg(DWH, r"define PCIE_PORT_LINK_CONTROL\s+0x710"), TAG_SRC, "DWC PORT_LINK_CONTROL"),
                           (0x80C, cg(DWH, r"define PCIE_LINK_WIDTH_SPEED_CONTROL\s+0x80C"), TAG_SRC, "DWC LINK_WIDTH_SPEED_CONTROL"),
                           (0x890, f"rc.c:{find_line(RC, r'exynos_pcie_rc_wr_own_conf.pp, 0x890, 4, 0x12000.', EL)} (the S19 write target)", TAG_SRC, "read back what S19 wrote (0x12000 expected)")):
        add(24, "read_only", "DBI", off, cite=c, tag=tg, note=nt, **logrow)
    add(24, "read_only", "ELBI", ev("PCIE_ELBI_RDLH_LINKUP"), cite=cg(RCH, r"define PCIE_ELBI_RDLH_LINKUP\s+0x2C8"), note="LTSSM state again (0x11 = L0)", **logrow)

    # ---- S25 READ-ONLY iATU layout ----
    for off, c, nt in ((0x018, f"{cg(DWHOST, r'dw_pcie_readl_dbi\(pci, PCI_PRIMARY_BUS\)')} ({pcr('PCI_PRIMARY_BUS')})", "bus numbers"),
                       (0x03C, f"{cg(DWHOST, r'dw_pcie_readl_dbi\(pci, PCI_INTERRUPT_LINE\)')} ({pcr('PCI_INTERRUPT_LINE')})", "interrupt line/pin, bridge control"),
                       (ev("PCIE_MISC_CONTROL"), cg(RCH, r"define PCIE_MISC_CONTROL\s+0x8BC"), "PCIE_MISC_CONTROL_1 (DBI_RO_WR_EN = bit 0)"),
                       (0x8F8, f"{cg(DWH, r'define PCIE_VERSION_NUMBER\s+0x8F8')}, read {cg(DWC, r'readl_dbi\(pci, PCIE_VERSION_NUMBER\)')}", "DWC IP version number"),
                       (0x8FC, f"{cg(DWH, r'define PCIE_VERSION_TYPE\s+0x8FC')}, read {cg(DWC, r'readl_dbi\(pci, PCIE_VERSION_TYPE\)')}", "DWC IP version type"),
                       (0x900, f"{cg(DWH, r'define PCIE_ATU_VIEWPORT\s+0x900')}, test {cg(DWC, r'val = dw_pcie_readl_dbi\(pci, PCIE_ATU_VIEWPORT\)')}", "legacy iATU viewport: 0xFFFFFFFF = unrolled ATU")):
        add(25, "read_only", "DBI", off, cite=c, note=nt, **logrow)
    atu_c = f"ATU = DBI + 0x300000 ({cg(DWH, r'define DEFAULT_DBI_ATU_OFFSET \(0x3 << 20\)')}), inside the 0x301000 DBI reg ({dtc['node']})"
    add(25, "read_only", "ATU", ev("PCIE_ATU_CR1_OUTBOUND0") - 0x300000, cite=f"{cg(RCH, r'define PCIE_ATU_CR1_OUTBOUND0\s+0x300000')}; {atu_c}", probe=True, tag=TAG_GUESS,
        note="BLOCK PROBE: the first access to the iATU window (DBI + 0x300000 = 0x14B00000); unreadable = stop")
    regs0 = (("CR1", "CR1 (type)"), ("CR2", "CR2 (bit 31 = enable)"), ("LOWER_BASE", "LOWER_BASE"), ("UPPER_BASE", "UPPER_BASE"), ("LIMIT", "LIMIT"), ("LOWER_TARGET", "LOWER_TARGET"), ("UPPER_TARGET", "UPPER_TARGET"))
    for n, what in regs0:
        mac = f"PCIE_ATU_{n}_OUTBOUND0"
        add(25, "read_only", "ATU", ev(mac) - 0x300000, cite=f"{cg(RCH, 'define ' + mac + r'\s+0x3000')}; {atu_c}", note=f"outbound region 0 {what}", **logrow)
    add(25, "read_only", "ELBI", ev("PCIE_ELBI_RDLH_LINKUP"), cite=cg(RCH, r"define PCIE_ELBI_RDLH_LINKUP\s+0x2C8"), note="LTSSM state again", **logrow)
    # the gates S26's teardown relies on, LAST in this read-only step (after the logged reads): a region 0 not at these values stops here, so S26 never starts and its teardown never writes them
    reset0 = {"CR1": 0, "CR2": 0, "LOWER_BASE": 0, "UPPER_BASE": 0, "LIMIT": 0xFFF, "LOWER_TARGET": 0, "UPPER_TARGET": 0}	# observed on bluejay (run w3a-n25); a gate on gs201
    for n, _ in regs0:
        mac = f"PCIE_ATU_{n}_OUTBOUND0"
        add(25, "wait_eq", "ATU", ev(mac) - 0x300000, FULL, reset0[n], polls=1, cite=f"{cg(RCH, 'define ' + mac + r'\s+0x3000')}; the value observed at reset on bluejay (run w3a-n25, same DWC IP: rc.c/rc.h byte-identical, ip-ver 0x984500)", tag=TAG_GUESS,
            note=f"ONE-SHOT gate: region 0 {n} must read {reset0[n]:#x}, the value the S26 teardown writes back (CR-17); otherwise refused here, before S26 (unobserved on gs201)")

    # ---- S26 iATU region 0 = CFG0 (rc.c exynos_pcie_rc_prog_viewport_cfg0 order), gated on the reset values the teardown writes back ----
    cfg_base, cfg_size = int(soc["cfg"], 0), 0x2000
    vp = find_line(RC, r"static void exynos_pcie_rc_prog_viewport_cfg0")
    wr_atu = (("LOWER_BASE", cfg_base, "atu_lbase", r"LOWER_BASE_OUTBOUND0, 4, pp->cfg0_base"), ("UPPER_BASE", 0, "atu_ubase", r"UPPER_BASE_OUTBOUND0, 4, \(pp->cfg0_base >> 32\)"),
              ("LIMIT", cfg_base + cfg_size - 1, "atu_limit", r"pp->cfg0_base \+ pp->cfg0_size - 1"), ("LOWER_TARGET", 1 << 24, "atu_ltarget", r"LOWER_TARGET_OUTBOUND0, 4, busdev"),
              ("UPPER_TARGET", 0, "atu_utarget", r"UPPER_TARGET_OUTBOUND0, 4, 0\)"), ("CR1", 4, "atu_cr1", r"CR1_OUTBOUND0, 4, PCIE_ATU_TYPE_CFG0"), ("CR2", 1 << 31, "atu_cr2", r"CR2_OUTBOUND0, 4, EXYNOS_PCIE_ATU_ENABLE"))
    for n, val, key, rx in wr_atu:
        o = ev(f"PCIE_ATU_{n}_OUTBOUND0") - 0x300000
        add(26, "mmio_write", "ATU", o, FULL, val, cite=f"{anchor(RC, find_line(RC, rx, vp), rx)}; {cg(RCH, 'define PCIE_ATU_' + n + r'_OUTBOUND0\s+0x3000')}; cfg0 = {dtc['cfg']}; busdev = BUS(1) {cg(RCH, r'define EXYNOS_PCIE_ATU_BUS')}",
            note=f"{n} := {val:#x}", restore=key + ("_off" if key == "atu_cr2" else "_rst"))
        add(26, "read_only", "ATU", o, cite="read-back of the row above (our own check; Linux has none for region 0)", tag=TAG_GUESS, note=f"read back {n} (expect {val:#010x})", **logrow)
    add(26, "wait_eq", "ATU", 0x004, FULL, 1 << 31, polls=1, tag=TAG_GUESS, cite=f"{cg(RCH, r'define EXYNOS_PCIE_ATU_ENABLE\s+\(0x1 << 31\)')} (our own gate, gs101 review 7 finding 2)",
        note="ONE-SHOT precondition before the CFG probe: ATU CR2 must read back 0x80000000")
    add(26, "read_only", "CFG", 0x000, cite=f"{dtc['cfg']}; the Linux read {anchor(RC, find_line(RC, r'dw_pcie_read.va_cfg_base . where, size, val.', vp), r'va_cfg_base')}", probe=True, tag=TAG_GUESS,
        note="BLOCK PROBE: the first access to the CFG window 0x60FFE000 (outbound CFG0 TLP to bus 1 dev 0 fn 0); unreadable = stop")
    for o, what in ((0x00, "vendor / device (0x14E4 / 0x4441 on bluejay, observed run w3a-n26)"), (0x04, "command / status"), (0x08, "revision / class code"), (0x0C, "cache line / latency / header type / BIST")):
        add(26, "read_only", "CFG", o, cite=f"{dtc['cfg']}; {pcr({0: 'PCI_VENDOR_ID', 4: 'PCI_COMMAND', 8: 'PCI_CLASS_REVISION', 12: 'PCI_CACHE_LINE_SIZE'}[o])}", tag=TAG_SRC, note=f"CFG window +{o:#x}: {what}", **logrow)

    # ---- S27 READ-ONLY endpoint config dump + iATU region 1 reset values (same offset set as the gs101 table; 0x8C-0xA8 deliberately not read: 0xA4 PCI_BACKPLANE_DATA is a backplane access) ----
    pcg = lambda nm: cg(PCICFG, r"define\s+" + nm + r"\s")
    rcw = lambda nm: cg(RCH, r"define " + nm + r"\s+0x")
    capw = f"capability walk, id at +0 ({pcr('PCI_CAP_LIST_ID')}), next at +1 ({pcr('PCI_CAP_LIST_NEXT')}); whether this dword is a capability header is read off the dump"
    cfg27 = [*[(0x10 + 4 * n, pcr(f"PCI_BASE_ADDRESS_{n}"), TAG_SRC, f"BAR{n}") for n in range(6)],
             (0x28, pcr("PCI_CARDBUS_CIS"), TAG_SRC, "CardBus CIS pointer"), (0x2C, pcr("PCI_SUBSYSTEM_VENDOR_ID"), TAG_SRC, "subsystem vendor / id"),
             (0x34, f"{pcr('PCI_CAPABILITY_LIST')}; {pcg('PCI_CFG_CAPPTR')}", TAG_SRC, "capability pointer"), (0x3C, pcr("PCI_INTERRUPT_LINE"), TAG_SRC, "interrupt line / pin"),
             *[(o, capw, TAG_GUESS, f"config dword {o:#x}") for o in range(0x40, 0x80, 4)],
             (0x80, pcg("PCI_BAR0_WIN"), TAG_SRC, "PCI_BAR0_WIN"), (0x84, pcg("PCI_BAR1_WIN"), TAG_SRC, "PCI_BAR1_WIN"),
             (0x88, f"{pcg('PCI_SPROM_CONTROL')}, {pcg('PCIE_CFG_SUBSYSTEM_CONTROL')}", TAG_SRC, "PCI_SPROM_CONTROL / PCIE_CFG_SUBSYSTEM_CONTROL"),
             (0xAC, f"{pcg('PCI_BAR0_WIN2')}; {pcg('PCIE_CFG_DEVICE_CAPABILITY')} at 0xB0 puts the PCIe capability header at 0xAC (guess)", TAG_GUESS, "PCIe capability header (id 0x10 expected: guess)"),
             (0xB0, pcg("PCIE_CFG_DEVICE_CAPABILITY"), TAG_SRC, "device capability"), (0xB4, pcg("PCIE_CFG_DEVICE_CONTROL"), TAG_SRC, "device control"),
             (0xB8, f"{pcg('PCIE_CFG_DEVICE_CONTROL')} + 4; {pcr('PCI_EXP_LNKCAP')}", TAG_GUESS, "LNKCAP if the PCIe capability is at 0xAC (guess)"),
             (0xBC, f"{rcw('WIFI_L1SS_LINKCTRL')}; {rcw('WIFI_LINK_STATUS')}", TAG_SRC, "EP link control / link status"),
             *[(o, capw, TAG_GUESS, f"config dword {o:#x}") for o in (0xC0, 0xC4, 0xC8, 0xCC, 0xD0)],
             (0xD4, rcw("WIFI_PCI_EXP_DEVCTL2"), TAG_SRC, "EP device control 2"),
             *[(o, capw, TAG_GUESS, f"config dword {o:#x}") for o in range(0xD8, 0x100, 4)],
             (0x100, f"{pcg('PCIE_EXTCFG_OFFSET')}, {pcg('PCI_ADV_ERR_CAP')}", TAG_SRC, "first extended capability header (AER expected)"),
             (0x1B4, rcw("WIFI_L1SS_LTR_LATENCY"), TAG_SRC, "L1SS LTR latency"),
             *[(0x240 + 4 * n, rcw(nm), TAG_SRC, f"L1SS {what}") for n, (nm, what) in enumerate((("WIFI_L1SS_CAPID", "capability header"), ("WIFI_L1SS_CAP", "capabilities"), ("WIFI_L1SS_CONTROL", "control 1"), ("WIFI_L1SS_CONTROL2", "control 2")))]]
    extra = {0x4C: (f"{rcw('WIFI_PM_MNG_STATUS_CON')}; {pcg('PCIE_CFG_PMCSR')}", TAG_SRC, "PM control/status"), 0x70: (pcg("PCIE2_BAR0_WIN2"), TAG_SRC, "PCIE2_BAR0_WIN2"),
             0x74: (pcg("PCIE2_BAR0_CORE2_WIN"), TAG_SRC, "PCIE2_BAR0_CORE2_WIN"), 0x78: (pcg("PCIE2_BAR0_CORE2_WIN2"), TAG_SRC, "PCIE2_BAR0_CORE2_WIN2")}
    for o, c, tg, nt in cfg27:
        c, tg, nt = extra.get(o, (c, tg, nt))
        g_need(not 0x8C <= o <= 0xA8, f"S27 must not read CFG {o:#x} ({pcg('PCI_BACKPLANE_DATA')} is a backplane access)")
        add(27, "read_only", "CFG", o, cite=c, tag=tg, note=f"CFG window +{o:#x}: {nt}", **logrow)
    for n, what in regs0:
        mac = f"PCIE_ATU_{n}_OUTBOUND1"
        add(27, "read_only", "ATU", ev(mac) - 0x300000, cite=f"{cg(RCH, 'define ' + mac + r'\s+0x3002')} (unroll stride 0x200: region 1)", note=f"outbound region 1 {what}: reset value", **logrow)

    # ---- S28 to S36: the chip side, carried over from the gs101 table (g_chip_rows) ----
    g101, obs = g_chip_rows()

    # ---- teardown: the S32 / S29 / S28 rows of the gs101 table FIRST (window back, region 1 off, Command 0, window original, BAR originals, region 1 resets: they need the CFG window, which the region 0
    # disable below closes), then ATU region 0, then Linux's rc_poweroff order (PERST low, LTSSM off), WLAN_EN low, soft reset pulse, PHY power-down, the isolation, then the pins back to the observed start state ----
    g_chip_teardown(g101, obs)
    cr2 = anchor(RC, find_line(RC, r"CR2_OUTBOUND0, 4, EXYNOS_PCIE_ATU_ENABLE", vp), r"EXYNOS_PCIE_ATU_ENABLE")
    add_t(26, "mmio_write", "ATU", 0x004, FULL, 0, cite=f"{cr2} (the enable write, undone); 0 = the value the S25 gate read", tag=TAG_GUESS, note="ATU region 0 DISABLE: the first teardown row of the S26 group", key="atu_cr2_off")
    for n, key in (("CR1", "atu_cr1_rst"), ("LOWER_BASE", "atu_lbase_rst"), ("UPPER_BASE", "atu_ubase_rst"), ("LIMIT", "atu_limit_rst"), ("LOWER_TARGET", "atu_ltarget_rst"), ("UPPER_TARGET", "atu_utarget_rst")):
        o = ev(f"PCIE_ATU_{n}_OUTBOUND0") - 0x300000
        add_t(26, "mmio_write", "ATU", o, FULL, reset0[n], cite=f"the value the S25 gate row read before S26 started (bluejay reset value, run w3a-n25)", tag=TAG_GUESS, note=f"ATU {n} back to its reset value", key=key)
    lp = find_line(RC, r"gpio_set_value\(exynos_pcie->perst_gpio, 0\)", 3560)
    add_t(20, "gpio_dat", "GPH2", DAT, fm("DAT", PE), 0, cite=anchor(RC, lp, r"perst_gpio, 0"), note="PERST low", key="perst_low")
    add_t(23, "mmio_write", "ELBI", ev("PCIE_APP_LTSSM_ENABLE"), FULL, ev("PCIE_ELBI_LTSSM_DISABLE"), cite=anchor(RC, lp + 7, r"PCIE_ELBI_LTSSM_DISABLE, PCIE_APP_LTSSM_ENABLE"), note="LTSSM disable", key="ltssm_off")
    ld = find_line(DHD, r"gpio_direction_output\(wlan_reg_on, 0\)", 595)
    add_t(3, "gpio_dat", "GPH2", DAT, fm("DAT", EN), 0, cite=anchor(DHD, ld, r"wlan_reg_on, 0"), note="WLAN_EN gph2-4 low (dhd_wlan_power(0))", key="wlan_low")
    lf = find_line(RC, r"force SOFT_PWR_RESET", 3560)
    add_t(11, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), spr, 0, cite=anchor(RC, lf + 2, r"val &= ~SOFT_PWR_RESET"), note="soft power reset pulse", key="soft_reset")
    add_t(11, "delay", us=20, cite=anchor(RC, lf + 4, r"udelay\(20\)"))
    add_t(11, "mmio_rmw", "ELBI", ev("PCIE_SOFT_RESET"), spr, spr, cite=anchor(RC, lf + 5, r"val \|= SOFT_PWR_RESET"))
    for op in cal_ops2("exynos_pcie_rc_phy_all_pwrdn"):
        if op[0] == "write":
            add_t(8, "mmio_write", op[1], op[2], FULL, op[3], cite=f"gs201-cal.c:{op[-1]}", note="phy_all_pwrdn", key="phy_pwrdn")
        elif op[0] == "rmw":
            add_t(8, "mmio_rmw", op[1], op[2], op[3], op[4], cite=f"gs201-cal.c:{op[5]}-{op[6]}", note="phy_all_pwrdn: " + ("disable PHY PMA" if op[1] == "PMA" else "disable rate switching (PCS)"))
        else:
            raise SystemExit(f"phy_all_pwrdn: unexpected op {op}")
    add_t(5, "smc_iso", "PMU", 0x3EC4, 1, 0, cite=f"{g_an(RC, r'exynos_pcie_phy_isolation\(exynos_pcie, PCIE_PHY_ISOLATION\);', find_line(RC, r'pm_suspend_no_irq called'))} (gs201 Linux isolates only in suspend_noirq with the link down); the S00 start value 0",
          note="isolation back to the observed start state (bit 0 = 0), LAST of the power steps", key="iso_clear")
    add_t(2, "gpio_con", "GPH2", CON, fm("CON", EN), 0, cite="S00 precondition (WLAN_EN was an input; observed " + GS201_OBS + ")", tag="observed", note="WLAN_EN back to an input (Linux itself leaves it an output)", key="wlan_in")
    add_t(1, "gpio_con", "GPH2", CON, fm("CON", PE), 0, cite="S00 precondition (PERST was an input; observed " + GS201_OBS + ")", tag="observed", note="PERST back to an input", key="perst_in")
    add_t(7, "gpio_con", "GPH2", CON, fm("CON", 1), 0, cite="S00 precondition (CLKREQ was an input; observed " + GS201_OBS + ")", tag="observed", note="CLKREQ function back to an input", key="clkreq_in")
    for reg, word in pads.items():
        m01 = fm(reg, PE) | fm(reg, 1)
        add_t(7, "mmio_rmw", "GPH2", pr[reg][0], m01, word & m01, cite=f"the S00 gate value ({GS201_OBS})", tag="observed", note=f"gph2 {reg} pins 0/1 back to the start value the S00 gate read", key=f"pad_{reg}")
    for r in rows:
        if r["restore"]:
            r["restore"] = keymap[r["restore"]]
    GS201_OPEN.extend([
        (5, "the EL3 monitor's answer to SMC_CMD_PRIV_REG READ/RMW of 0x18063EC4 on gs201 (Linux uses the RMW and falls back to a plain regmap write on a nonzero return, rc.c:401-406): unobserved; wlansmc refuses unless the SMC READ equals the MMIO word"),
        (5, "resumed_phydown() at probe also checks PMU+0x3C10 (TCXO bits 2,3,10, writes 0x40C only if missing) and clears CMU_HSI2 0x14400800 bit 28 (rc.c:2688-2711); not rows here (as on gs101): 0x14400800 read 0xF1000000 on cheetah (bit 28 SET, observed run cycle-20261119T193303Z), PMU+0x3C10 unread on gs201"),
        (30, "chip-side identities read only on bluejay and unobserved on gs201 (the full chip id word 0x10034389, eromptr 0x18105000, the EROM layout and its core pages 0x18012000 / 0x18120000 / 0x18126000 / 0x18001000 / 0x18026000, pmurev 0x28, ARM CA7 held in reset, the SYS_MEM / powerctl words): every one is a one-shot gate or an exact allowlist tuple (wlanlink.c cfg_ok / mem_ok / memw_ok), so a different gs201 chip stops the run before the next write; their tags are `guess` here"),
        (28, "BAR sizes on gs201: the S28 exact sizing gates (BAR0 0xFFFF0004, BAR2 0xFFC00004 = bluejay run w3a-n28c) are unobserved on gs201 until --wlan-link=28 runs; S29's region 1 LIMIT (64 KiB) and the /sweet-wlan tcm (BAR2 4 MiB) rely on them"),
    ])
    return {"steps": {str(k): v for k, v in STEP_NAMES_GS201.items()}, "unknown": unknown}


def finish_gs201():
    meta = build_gs201()
    srcs = {SRC_NAMES[p]: hashlib.sha256(p.read_bytes()).hexdigest()[:16] for p in SRC_NAMES}
    core = {"rows": rows, "teardown": tear}
    sha = hashlib.sha256(json.dumps(core, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
    return {"_doc": "GENERATED by tools/gen_wlan_seq.py --soc gs201 from ~/pixelios-artifacts/refs/wlan-gs201 (SOURCE.txt there lists the commits); do not edit. sha256 covers rows + teardown. "
                    "Steps S00 to S27 from the gs201 sources, S28 to S36 carried over from soc/google/gs101/wlan_seq.json (the chip side); deviations and open points in device/google/cheetah/docs/WIFI-BT-RESEARCH-2026-11-19.md.",
            "table_sha256": sha, "sources_sha256_16": srcs, "default_last_step": 19, "last_step": GS201_LAST, "steps": meta["steps"], "unknown": meta["unknown"],
            "deviations": [{"step": s, "what": w, "cite": c} for s, w, c in GS201_DEVIATIONS], "open": [{"step": s, "what": w} for s, w in GS201_OPEN],
            "kinds": list(KINDS), "blocks": list(BLOCKS), "rows": rows, "teardown": tear}


if __name__ == "__main__":
    text = dump(finish_gs201() if GS201 else finish())
    if "--check" in sys.argv:
        if OUT.read_text() != text:
            raise SystemExit(f"{OUT} differs from the regenerated table")
        print("wlan_seq.json is up to date")
    else:
        OUT.write_text(text)
        d = json.loads(text)
        print(f"wrote {OUT}: {len(d['rows'])} rows, {len(d['teardown'])} teardown rows, sha256 {d['table_sha256']}")
