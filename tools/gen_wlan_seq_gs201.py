#!/usr/bin/env python3
"""gen_wlan_seq_gs201: the `--soc gs201` (cheetah) half of tools/gen_wlan_seq.py, moved here unchanged because that file may not grow (tools/lint-size).

For --soc gs201 gen_wlan_seq.py rebinds gen_wlan_seq's reference paths and SRC_NAMES with
gs201_paths() at its top, through gs201_globals() (every gs101 helper - anchor(), an(), add() - then reads the gs201 sources, as before); its main block then calls finish_gs201(globals(), sys.argv), which runs tools/gen_wlan_seq_gs201_lib.py IN gen_wlan_seq's
namespace (the builder code moved there unchanged: it uses add, an, rows, tear, STEP_NAMES, ... directly) and returns the table document. For gs101 (no --soc,
or --soc gs101) it returns None and changes nothing.
"""
import os
from pathlib import Path


def soc_is_gs201(argv):
    soc = next((argv[i + 1] for i, a in enumerate(argv[:-1]) if a == "--soc"), "gs101")
    if soc not in ("gs101", "gs201"):
        raise SystemExit(f"--soc {soc}: only gs101 or gs201")
    return soc == "gs201"


def gs201_paths(ROOT):
    """The gs201 reference paths and SRC_NAMES that replace gen_wlan_seq's gs101 ones (same names)."""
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
    return {k: v for k, v in locals().items() if k != "ROOT"}


def gs201_globals(argv, ROOT):
    """What gen_wlan_seq rebinds at its top: {} for gs101, the gs201 paths for --soc gs201 (an unknown --soc exits)."""
    return gs201_paths(ROOT) if soc_is_gs201(argv) else {}


def finish_gs201(g, argv):
    """None for gs101; for gs201 the gs201 table document, built in gen_wlan_seq's namespace g."""
    if not soc_is_gs201(argv):
        return None
    lib = os.path.join(os.path.dirname(os.path.abspath(__file__)), "gen_wlan_seq_gs201_lib.py")
    with open(lib) as f:
        exec(compile(f.read(), lib, "exec"), g)  # noqa: S102  the builder was part of gen_wlan_seq.py: same namespace, same code
    return g["finish_gs201_doc"]()
