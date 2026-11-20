# gen_wlan_seq_gs201_lib: the `--soc gs201` (cheetah) table builder of tools/gen_wlan_seq.py, moved out unchanged (tools/lint-size). Not a module of its own:
# tools/gen_wlan_seq_gs201.py finish_gs201() runs it in gen_wlan_seq's namespace, so every name below that is not defined here (add, an, anchor, rows, tear,
# STEP_NAMES, FULL, ...) is gen_wlan_seq's. Run `tools/gen_wlan_seq.py --soc gs201 [--check]`, never this file.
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


def _cal_block(seq, k, fname):
    depth, j = 0, k
    while j < len(seq):
        t = seq[j][1]
        depth += t.endswith("{") - (t == "}")
        if depth == 0:
            return seq[k + 1:j], j + 1
        j += 1
    raise SystemExit(f"{fname}: unbalanced block at {seq[k][0]}")


def _cal_addr(base, off, bases, st):
    blk = bases[base]
    return blk, int(off, 16) + (st["pma"] if base == "phy_base_regs" else 0)


def _cal_run(seq, i_val, fname, ops, st, bases):
    """One pass of cal_ops2 over the token list seq (lane i_val): appends to ops, keeps the PMA lane offset and a pending readl in st."""
    k = 0
    while k < len(seq):
        ln, t = seq[k]
        k += 1
        if t.startswith("#marker "):
            ops.append(("marker", t[8:], ln))
            continue
        m = re.fullmatch(r"for \(i = 0; i < (num_lanes|\d+); i\+\+\) \{", t)
        if m:
            inner, k = _cal_block(seq, k - 1, fname)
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
                _cal_run(inner, iv, fname, ops, st, bases)
            continue
        if re.fullmatch(r"if \(num_lanes == 2\) \{", t):
            _, k = _cal_block(seq, k - 1, fname)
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
                blk, off = _cal_addr(b, o, bases, st)
                ops.append(("dbg_read", blk, off, ln))
            continue
        m = re.fullmatch(r"val = readl\(([\w>-]+) \+ (0x[0-9A-Fa-f]+)\);", t)
        if m:
            blk, off = _cal_addr(m.group(1), m.group(2), bases, st)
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
            blk, off = _cal_addr(m.group(2), m.group(3), bases, st)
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
    _cal_run(toks[1:-1], 0, fname, ops, st, bases)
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
    """The gs201 rows, built in five parts (tools/lint-size: <= 100 lines each); _ctx carries the locals one part hands to the next."""
    _ctx = {}
    _build_gs201_1(_ctx)
    _build_gs201_2(_ctx)
    _build_gs201_3(_ctx)
    _build_gs201_4(_ctx)
    return _build_gs201_5(_ctx)


def _build_gs201_1(_ctx):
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
    _ctx.update(CON=CON, DAT=DAT, EL=EL, EN=EN, PE=PE, dtc=dtc, fm=fm, key=key, l=l, logrow=logrow, m01=m01, pads=pads, path=path, pr=pr, reg=reg, soc=soc, v=v, word=word)


def _build_gs201_2(_ctx):
    logrow = _ctx["logrow"]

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
    _ctx.update(op=op)


def _build_gs201_3(_ctx):
    DAT, EL, PE, dtc, fm, l, op = _ctx["DAT"], _ctx["EL"], _ctx["PE"], _ctx["dtc"], _ctx["fm"], _ctx["l"], _ctx["op"]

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
    _ctx.update(off=off, op=op, rx=rx, spr=spr, val=val)


def _build_gs201_4(_ctx):
    EL, dtc, key, logrow, off, path, rx, soc = _ctx["EL"], _ctx["dtc"], _ctx["key"], _ctx["logrow"], _ctx["off"], _ctx["path"], _ctx["rx"], _ctx["soc"]
    val = _ctx["val"]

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
    _ctx.update(c=c, cg=cg, key=key, mac=mac, n=n, nt=nt, o=o, pcr=pcr, regs0=regs0, reset0=reset0, tg=tg, vp=vp, what=what)


def _build_gs201_5(_ctx):
    CON, DAT, EN, PE, c, cg, fm, key = _ctx["CON"], _ctx["DAT"], _ctx["EN"], _ctx["PE"], _ctx["c"], _ctx["cg"], _ctx["fm"], _ctx["key"]
    logrow, m01, mac, n, nt, o, op, pads = _ctx["logrow"], _ctx["m01"], _ctx["mac"], _ctx["n"], _ctx["nt"], _ctx["o"], _ctx["op"], _ctx["pads"]
    pcr, pr, reg, regs0, reset0, spr, tg, v = _ctx["pcr"], _ctx["pr"], _ctx["reg"], _ctx["regs0"], _ctx["reset0"], _ctx["spr"], _ctx["tg"], _ctx["v"]
    vp, what, word = _ctx["vp"], _ctx["what"], _ctx["word"]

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


def finish_gs201_doc():
    meta = build_gs201()
    srcs = {SRC_NAMES[p]: hashlib.sha256(p.read_bytes()).hexdigest()[:16] for p in SRC_NAMES}
    core = {"rows": rows, "teardown": tear}
    sha = hashlib.sha256(json.dumps(core, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
    return {"_doc": "GENERATED by tools/gen_wlan_seq.py --soc gs201 from ~/pixelios-artifacts/refs/wlan-gs201 (SOURCE.txt there lists the commits); do not edit. sha256 covers rows + teardown. "
                    "Steps S00 to S27 from the gs201 sources, S28 to S36 carried over from soc/google/gs101/wlan_seq.json (the chip side); deviations and open points in device/google/cheetah/docs/WIFI-BT-RESEARCH-2026-11-19.md.",
            "table_sha256": sha, "sources_sha256_16": srcs, "default_last_step": 19, "last_step": GS201_LAST, "steps": meta["steps"], "unknown": meta["unknown"],
            "deviations": [{"step": s, "what": w, "cite": c} for s, w, c in GS201_DEVIATIONS], "open": [{"step": s, "what": w} for s, w in GS201_OPEN],
            "kinds": list(KINDS), "blocks": list(BLOCKS), "rows": rows, "teardown": tear}
