<!-- Publication review, package 6 (wifi), 2026-11-29. Reviewer: DeepSeek V4.1 Flash (opencode-go/deepseek-v4.1-flash, plan agent, read-only, different family; AGENTS.md rule 8). Reviewed tree: kernel wip/cheetah-on-main at ac64cac. Prompt: device/google/cheetah/docs/REVIEW-REQUEST-2026-11-29.md. Reviewer output below, unedited except for dropping its 'I'll start by reading' preamble line(s). The author's disposition of every finding: device/google/cheetah/docs/PORT-STATUS.md, section 'Publication review 2026-11-29'. -->

## Review — package 6 (wifi), `wip/cheetah-on-main` vs `origin/main`

Scope read: `shim/wlan*.c/.h`, `shim/sweet_wlan_g2.h`, `sweet_wlan_g2d.h`, `sweet_wlan_l25_hs.h`, `soc/google/gs201/wlan_seq.json`, `tools/gen_wlan_seq*`, xnu `0174 0206 0347 0417 0421 0422 0424 0429 0433 0434 0439 0441 0442`.

What I verified and found clean: no partition/GPT/bootloader/modem/persist/efs/vbmeta/boot*/dtbo path anywhere in the package; no UFS write path added; no PMIC voltage, charger, thermal, fuse/OTP or display write (the only PMU write is the PCIe1 PHY-isolation word 0x18063EC4 through the existing audited SMC helper, cited `rc.c:2686/5445`, and it is re-isolated in teardown T45); every gs201 table row carries a `cite` and a `tag` (1458 rows: 990 read-only `guess`, all writes `read from source` or carried-over config-space rows whose `cfg_ok`/`atu_ok`/`memw_ok` gates refuse before any store); addresses match the in-git cheetah DT (`ranges … 0x60000000` l.12601, `reg` l.12611) and `soc.json wlan`; the passphrase/PMK path (0434) takes the key from the iOS ioctl only, never prints it and wipes `sw_jreq.key`/`pmk`/`join`. The `tools/test-bluejay-boot.py` diff is a mechanical `unsigned`→`uint32_t/int32_t` resync plus a *new* `audit_gs201.strip_link_site()` (it asserts the exact single gs201 chain site before removing it, with its own mutants) — no safety property is loosened, and gs101 objects are unchanged (`WLAN_GPH2_EN_PINS` is `0u` off gs201).

### Findings

**W1. SHOULD-FIX — the CLM-14 raise was not carried into the harness literals; the gate is red.**
`tools/wlan_g2l_harness_a.py:44` `#define SW_G2_CLMMAX    12u` (and `:45` `SW_G2_MAX 1816u`, `:86` `struct sw_g2w g2l[SW_G2_MAX];`; same in `tools/wlan_glue_harness_a.py:48,51,91`) vs `shim/sweet_wlan_g2.h:106` `#define SWG_E_CLMMAX 14u` and the glue's `SW_G2_MAX 1872u`. I ran it: `test_glue_clm_constants_restated` → `AssertionError: '12' != '14' : SW_G2_CLMMAX`. Failure scenario: `tools/check-all.sh` cannot print `GATE PASS`, and worse, the G2L harness compiles the real glue against a 1816-entry `g2l[]` while the 14-chunk path needs 1872 → the L24-at-14-chunks case writes past the harness array, so that case is not actually being tested (silent corruption instead of a kill). Not a safety regression — the audit caught it.

**W2. SHOULD-FIX — `sweetwlanflow` is unbounded, so the flow-ring-full check can be disabled almost entirely.**
`xnu/patches/0424-cheetah-wlan-tx-age.patch:108` `e->flow.ring.rd = (e->flow.ring.wr + sw_flow_behind) % e->flow.ring.depth;`, guarded only by `depth > sw_flow_behind + 1u` (`:107`) and the `sweetwlantxage` requirement. Failure scenario: `sweetwlanflow=62 sweetwlantxage=1` on the 64-item ring makes the host believe 62 slots are free and overwrite descriptors the dongle has not read; the dongle then reads a torn item (address/length from a different frame) and DMAs to a stale buffer — firmware fault/hang, needing a reboot. The commit message argues the 16-slot tx window is the real bound, but that bound is only enforced for the *host* book, not for `sw_flow_behind`. Suggest refusing `sw_flow_behind > depth / 2` and documenting it. Boot-arg-only, off by default, author's own device → not a blocker.

**W3. SHOULD-FIX — partial BSSID left in the shim/patched header after the "redaction" commit.**
`shim/sweet_wlan_l25_hs.h:846` (= `xnu/patches/0206-…:2284`): `* <AP BSSID>, the AP's EAPOL source <AP BSSID + 1>`. Four of six octets (OUI + last octet) are still published, while `device/google/cheetah/docs/SESSION-2026-11-20.md:109-125` was fully reduced to `xx:xx:xx:xx:xx:xx`. Failure scenario: anyone holding or later receiving one of the `w25-…` logs can join the fragments to a full BSSID. Not a blocker — it is not a complete BSSID — but commit 86d0e19 was meant to finish this; make all three sites `xx:xx:xx:xx:xx:xx`.

**W4. NIT — 0441 accepts *any* DISASSOC with reason 8 while joining.**
`xnu/patches/0441-…:33` `(x->kl_switch != 0u || ev->reason == 8u)` clears the switch mark unconditionally. A genuine AP-initiated disassoc that happens to carry reason 8 during attempt 1 is then treated as our own leave and the attempt is not failed, delaying the re-join by one attempt. Reason 8 is normally STA-sent, so the risk is small; scoping it to `x->kl_switch && attempt == 1` would be tighter.

**W5. NIT — stale SoC doc.** `soc/google/gs201/docs/gs201-facts.md:81` still says “**WLAN.** … No `wlan` block”, but `soc/google/gs201/soc.json` now carries 17 `wlan` keys and `wlan_seq.json` builds on them (`soc/AGENTS.md`: cite a new constant in `docs/`). The cites exist, but in `device/google/cheetah/docs/WIFI-BT-RESEARCH-2026-11-19.md:22-25,151,181`, not next to the SoC.

**W6. NIT — the station MAC is printed on every keep-mode boot.** `shim/sweet_wlan_l25_hs.h:404` `swl25_witness_ctx` prints `spa=…` (the phone's own MAC, a device identifier) and `aa=…` into the USB log unconditionally. Given that exactly this log line leaked a BSSID once, gate it behind the existing witness/probe flag or mask the OUI.

**W7. NIT — `swg_dp_flow_assume` is a `static` in a header** (`shim/sweet_wlan_g2d.h`, new `static uint32_t` + `SWG_DP_FLOW_ASSUME`). One copy per translation unit that includes it; today only `sweet_wlan.c` both sets and tests it, so it works, but a second includer would silently read a flag that is always 0.

Nothing here writes a forbidden partition, invents an uncited hardware value, or hides a secret in git.

**PUBLISH OK AFTER FIXES: W1, W2, W3**
