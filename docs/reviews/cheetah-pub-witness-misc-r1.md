<!-- Publication review, package 8 (witness-misc), 2026-11-29. Reviewer: DeepSeek V4.1 Flash (opencode-go/deepseek-v4.1-flash, plan agent, read-only, different family; AGENTS.md rule 8). Reviewed tree: kernel wip/cheetah-on-main at ac64cac. Prompt: device/google/cheetah/docs/REVIEW-REQUEST-2026-11-29.md. Reviewer output below, unedited except for dropping its 'I'll start by reading' preamble line(s). The author's disposition of every finding: device/google/cheetah/docs/PORT-STATUS.md, section 'Publication review 2026-11-29'. -->

# Package 8 review — `witness-misc` (kernel repo, `wip/cheetah-on-main` vs `origin/main`)

Scope reviewed: patches `0430 0431 0436 0438 0440` (the only patch numbers no other package names), `tools/*.py` + the new/edited tools, all added `docs/`, and the whole range history (`git log -p`, 4.5 MB / 333 commits / 740 file diffs).

**What I confirmed clean**
- No hardware access in any of the five patches: `grep -E '^\+.*(w32|write32|out32|mmio|__asm|volatile|iou?write)'` over all five = 0 hits. They read kernel structs (`processor_list`, `active_thread`, `kproc`, kmsg bodies, IOSurface bytes) and log.
- Whole range: no `fastboot flash`/`erase`/`vbmeta`/`set_active` path except `userdata` (`fastboot flash userdata` twice, both in docs); `tools/cheetah-cycle` only `fastboot boot` + `tools/fflash-userdata.sh --board cheetah`, which still checks `product`.
- No secret/blob/asset: no embedded firmware array (`shim/gpufw.c`, `gpufw.h`, patchram all hash-pinned with the blob outside git); no `.hcd/.img/.ipg/.png` tracked; no Apple binary — `tools/mklogo.py` derives a coverage mask from an IPSW PNG at build time into `shim/out`; no SSID/PSK value anywhere (`.env` gitignored, `env.example` empty); `hardware/kernel-devicetree.dts` is redacted (`psn/dsn/imei1/imei2 = "<redacted>"`, `wlan_mac1/bt_addr = 00:00…`).
- `tools/test-bluejay-boot.py` was not loosened: only `int`→`int32_t` re-anchoring, regexes made whitespace-tolerant, and `audit_gs201.strip_link_site()` removes the gs201 site *after* asserting its exact `SOC_GS201`-gated form and position; bluejay's WLAN checks still see one call.

---

### W1 — SHOULD-FIX — live LAN addresses left in docs (fails the repo's own push guard)
`device/google/cheetah/docs/WIFI-BT-PLAN-2026-11-27.md:82,84,129,169`: “`configd en0 add address 192.168.0.x`”, “(tx 0 -> 1353 frames, lease `192.168.0.x`)”, … `10.x.x.x`. History adds 15 more (`SESSION-2026-11-20.md`, `SESSION-2026-11-21.md`, `xnu/patches/0424:26`), already masked to `192.168.0.x`.
Scenario: on publication the reader gets the author's home `/24` plus the phone/host leases with dates. Not an identifier in the blocker sense, but `tools/public-push-guard report HEAD` returns **`RESULT: FAIL … rule a-private-ip: 4 finding(s)`** and the tool “has no bypass flag”, so the pre-push hook refuses this branch as it stands. Fix by masking to the `192.168.0.x` style already used elsewhere.

### W2 — SHOULD-FIX — personal e-mail in every commit
`git log`: 332 of 333 commits are authored/committed as `a personal address`; the guard reports `rule g-identity: 332 finding(s)`. Scenario: pushing as-is puts the personal address permanently into public history, which is exactly what the hook (`T-536a`) exists to prevent — the push is refused until the history is amended anyway.

### W3 — SHOULD-FIX — samplers dereference a possibly-dead thread
`xnu/patches/0431-cheetah-cpu-placement-witness.patch:36-39`: `thread_t th = os_atomic_load(&p->active_thread, relaxed); … task_t t = get_threadtask(th);`. The comment claims “a sample can be one context switch stale. Task pointers are only compared, never dereferenced” — but `get_threadtask()` *does* dereference `th` (`thread_ro`). Scenario: CPU0 samples CPU3 while CPU3 switches away, the thread exits and its `thread_t` is freed before CPU0 reads `thread_ro(th)` → panic or freed-memory read. It is opt-in (`sweetcpuplace=1`) but only ever run on the phone under test, where a panic mid-run loses the run. Guard with `thread_reference`/`TH_TERMINATE` check, or restrict to `p->idle_thread`/`kernel_task`.

### W4 — SHOULD-FIX — witness silently stops counting after a mediaserverd restart
`xnu/patches/0436-cheetah-kevent-witness.patch:42-46`: `if (skw_mpid >= 0 || strncmp(p->p_name, "mediaserverd", …)) return;` with `skw_mpid` never reset. Scenario: mediaserverd respawns (it does in these docs) and every later kevent of the new pid is dropped; the row prints `mediaserverd(pid <old>) 0`, which reads as “mediaserverd idle” when nothing was sampled — and these numbers feed the conclusions in the topic docs.

### W5 — NIT — the IPC dump prints raw payload strings
`xnu/patches/0438-cheetah-launchd-ipc-witness.patch:47,67`: `b = ikm_udata(kmsg, desc, complex);` … `printf("SWEET IPCL: dump strings [%s]\n", out);` — up to 768 bytes of unredacted xpc content. These cycle logs get quoted into committed `docs/`; a `sweetipcldump` capture could carry an SSID, account name or user path into a public doc. Boot-arg only; note it in the runbook or filter printable runs to service names.

### W6 — NIT — residual partial BSSID after the “history rewrite”
`shim/sweet_wlan_l25_hs.h:846` (and the same line in `xnu/patches/0206:2284`, plus commit `86d0e19`'s message): `<AP BSSID>, the AP's EAPOL source <AP BSSID + 1>`. The OUI and last octet survived the masking applied elsewhere. Not resolvable to an address (2¹⁶ space), inconsistent; mask to `xx:xx:xx`.

Minor, no action: `0430`'s `sweet_fb_logged_hi` covers only selectors 64–127, so `selector ≥ 128` still logs every call while the commit text says “selectors >= 64 once each”; `0431` passes a literal `2` in `assert_wait_timeout`'s interruptible slot and spells `NSEC_PER_MSEC` as `1000 * NSEC_PER_USEC`.

---

**Checked but not verifiable here:** `ip_get_receiver_ptr_noauth` and `reply_port_telemetry_lock_grp` (0438) appear nowhere in the tree and no patched xnu tree exists on this machine; the patch cites no source, but the commit claims a hardware run, so I treat it as compiling rather than as a blocker.

**PUBLISH OK AFTER FIXES: W1 W2 W3 W4**
