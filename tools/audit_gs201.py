#!/usr/bin/env python3
"""audit_gs201: the gs201 (cheetah) additions to the shim audits of tools/test-bluejay-boot.py, kept here because that file may not grow (tools/lint-size).

strip_link_site(code, name): shim.c runs the gs201 --wlan-link chain once in the gs201 probe block (a gs201 board's boot-XNU path never reaches the bluejay WLAN
section). That call must have exactly the form `#if defined(WLAN_LINK_RUN) && SOC_GS201 && !defined(WLAN_HOLD) (void)wlan_link_run(); #endif`, occur once, and sit
before the boot-XNU section marker. It is then removed, so check_shim_wlan_sequence audits the bluejay form exactly as before (one call, its own flag, its section).
Raises AssertionError otherwise. A gs101 image is unaffected: the block is compiled out (SOC_GS201 == 0).
"""
import re

GS201_LINK = re.compile(r"#if defined\(WLAN_LINK_RUN\) && SOC_GS201 && !defined\(WLAN_HOLD\)\s*\(void\)wlan_link_run\(\);\s*#endif")
_ANY_LINK = re.compile(r"\bwlan_link_run\s*\(")


def strip_link_site(code: str, name: str = "shim.c") -> str:
    """code: shim.c with comments stripped. Returns it without the one gs201 chain site."""
    sites = list(GS201_LINK.finditer(code))
    marker = re.sub(r"\s+", "", code).find('con_str("SECTION","bootXNU");')
    if len(sites) != 1 or marker < 0 or not len(re.sub(r"\s+", "", code[:sites[0].start()])) < marker:
        raise AssertionError(f"{name}: the gs201 chain site must occur exactly once, as `#if defined(WLAN_LINK_RUN) && SOC_GS201 && !defined(WLAN_HOLD)`"
                             " `(void)wlan_link_run();` `#endif`, before the boot-XNU section")
    out = code[:sites[0].start()] + code[sites[0].end():]
    if len(_ANY_LINK.findall(out)) != len(_ANY_LINK.findall(code)) - 1:
        raise AssertionError(f"{name}: the gs201 chain site must hold exactly one wlan_link_run() call")
    return out


def mutants(src: str):
    """(label, mutated shim.c) pairs that strip_link_site + check_shim_wlan_sequence must reject (tools/test_audit_gs201.py)."""
    site = "#if defined(WLAN_LINK_RUN) && SOC_GS201 && !defined(WLAN_HOLD)\n"
    call = "\t(void)wlan_link_run();\n#endif\n#if defined(BATT_READ)"
    return [
        ("gs201 chain site without its SoC gate", src.replace(site, "#if defined(WLAN_LINK_RUN) && !defined(WLAN_HOLD)\n", 1)),
        ("gs201 chain site also in a hold image", src.replace(site, "#if defined(WLAN_LINK_RUN) && SOC_GS201\n", 1)),
        ("gs201 chain site runs twice", src.replace(call, "\t(void)wlan_link_run();\n\t(void)wlan_link_run();\n#endif\n#if defined(BATT_READ)", 1)),
        ("gs201 chain site removed", src.replace(site + "\t/*", "#if 0\n\t/*", 1)),
        ("gs201 chain site moved after the boot-XNU marker", _moved(src, site)),
    ]


def _moved(src, site):
    a = src.index(site)
    b = src.index("#endif\n", a) + len("#endif\n")
    blk, out = src[a:b], src[:a] + src[b:]
    k = out.index('\tcon_str("SECTION", "boot XNU");\n') + len('\tcon_str("SECTION", "boot XNU");\n')
    return out[:k] + blk + out[k:]
