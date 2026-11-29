<!-- Publication review, package 4 (display), 2026-11-29. Reviewer: DeepSeek V4.1 Flash (opencode-go/deepseek-v4.1-flash, plan agent, read-only, different family; AGENTS.md rule 8). Reviewed tree: kernel wip/cheetah-on-main at ac64cac. Prompt: device/google/cheetah/docs/REVIEW-REQUEST-2026-11-29.md. Reviewer output below, unedited except for dropping its 'I'll start by reading' preamble line(s). The author's disposition of every finding: device/google/cheetah/docs/PORT-STATUS.md, section 'Publication review 2026-11-29'. -->

## Review — package 4 (display), `wip/cheetah-on-main` vs `origin/main`

Read `AGENTS.md`, `xnu/AGENTS.md`, `shim/AGENTS.md`, `soc/AGENTS.md`, `device/AGENTS.md`, `PORT-STATUS.md`, `09-gs201-display.md`, `disp.c`, patches 0378/0380–0406/0409/0414/0427/0428/0443–0450.

Checked and clear: no partition/UFS/GPT path in this package (`disp.c` writes only DECON/DPP registers and RAM at `0xFAC00000`, XNU writes framebuffer RAM only); no serial/IMEI/MAC/BSSID/SSID, no firmware blob or Apple asset; `tools/test-bluejay-boot.py` is untouched here (its diff is package 1 and only retypes `int`→`int32_t` in selftest strings); bluejay/sweet paths in 0378–0414 are gated on `sweet_gs201`; the panel-pipe writes are measured (09-gs201-display.md, observed 2026-11-01); 0445 is opt-in, documented never-run, brightness only — nothing that can brick or damage.

**D1 SHOULD-FIX — `xnu/patches/0445-…patch:82`** `sweet_dsim[SWEET_DSIM_INTSRC] = SWEET_DSIM_INT_PL_EMPTY | SWEET_DSIM_INT_PH_EMPTY; /* clear the two done bits (write-1-to-clear [guess]) */`. The address and bit numbers are cited; the *semantics* is explicitly a guess and load-bearing. If INTSRC is not W1C on cal_9845, `0xC0000000` lands in whatever those bits enable/mask: best case the done-poll never sees an edge, worst case a sticky error indication is masked so a wedged link looks healthy. Fix: cite the vendor clear (exynos_drm_dsim.c) or drop the write.

**D2 SHOULD-FIX — `0445:30`, `:56`, `:63-68`** `#define SWEET_DSIM0_PA 0x1C2C0000ull` … `uint32_t idw = sweet_dsim[SWEET_DSIM_ID_WORD];`. Two problems in one place. (a) No `sweet_gs201`/ADT gate, unlike every other patch in this package — the file is built for all `SWEET` machine configs, so `sweetbacklight=2` on a gs101 image maps `0x1C2C0000` and writes whatever answers to the `0x0C30` test. (b) The liveness check runs once, at map time. After backboardd's post-boot display-off (0448 ignores only the first 30 s), the DSIM may be clock-gated; the next slider write then hits a gated block — a bus hang with the watchdog off is a dead phone until reset. Gate on the ADT and re-read a liveness register per write.

**D3 SHOULD-FIX — `0445:128-139`** `if (val != last) { int r = sweet_bl_send_dbv(val); …}`. `setProperties` is called from any process/thread and there is no lock over the FIFO-check→PAYLOAD→PKTHDR sequence. Two callers (Settings slider + SpringBoard) can both pass the empty-FIFO check and interleave, sending a header with the other packet's payload (0x51 with the wrong word count). Use an `IOSimpleLock`/`IOLock` around `sweet_bl_send_dbv`.

**D4 SHOULD-FIX — `soc/google/gs201/shim/disp.c:262`** `(0x3070u & ~TRIG_CON_HW_TRIG_MASK_DECON) | TRIG_CON_HW_TRIG_EN`, and `:260` `(void)try_write32(DECON0_MAIN + SHD_REG_UP_REQ, …)`. The trigger is overwritten with a boot-time constant although `survey_state()` already reads the live value; a bootloader with another TE source/duty gets bits 12/13 rewritten, and the window is enabled but never triggered — silent dead panel. The shadow-latch write is never read back, so "enabled" is reported without proof. Use a RMW of the value read from +0x30 and verify the latch.

**D5 SHOULD-FIX — `disp.c:32-43`** `#define DECON0_MAIN 0x1C240000UL … DSIM0 0x1C2C0000UL`. `soc/AGENTS.md`: "`soc.json` is the single source of constants"; `decon_base` is already in `soc.json`, and `tools/boards.py` generates the headers. Also, `shim/AGENTS.md` requires a new MMIO write to extend the audit; `tools/audit_gs201.py` only checks the WLAN link site, so disp.c's eight writes (and the probe) are invisible to `test-bluejay-boot.py`. A `soc.json` correction would silently leave disp.c on the old block.

**D6 SHOULD-FIX — `device/google/cheetah/docs/PORT-STATUS.md`** (whole file). The package's two known limitations are not recorded there: 0444 makes backboardd stall ~5 s per frame (`WIFI-BT-PLAN-2026-11-27.md:255` "keep sweetbacklight off") and 0445 has never run. The review request requires SHOULD-FIX items to be fixed or written down there before the push; otherwise a reader enables `sweetbacklight=2` believing it is a normal feature.

**N1 NIT — `disp.c:152`** `try_write32(addr, 0x0AAA0555u)` on `BLD_BG_IMG_SIZE_PRI` of a live DECON. Restored and `DISP_PROBE`-only, but a DECON that latches shadows at vsync shows a nonsense background size for a frame.

**N2 NIT — `disp.c:98,253`** `#define FB_ADDR 0xFAC00000UL`. The comment asserts the shim image does not cover it; the code only compares the DPP0 register. Compare against `rd_start..rd_end` before painting.

**N3 NIT — `0445:56`** maps `0x4000` for a 0x300 DT window; 0x1000 suffices and stays inside the node.

**N4 NIT — `0445:70-75,129`** DBV 0..3 is clamped to 4 (2 nits), so iOS "brightness 0" dims instead of blanking; `last` stores the raw value, so 0→1 resends an identical packet.

**N5 NIT — `0445`** new code exceeds 100 columns (patch lines 66, 77, 79, 83 …), STYLE-C's limit.

No BLOCKER: nothing here writes a partition or the GPT, nothing can physically damage the phone, and no identifier, credential or blob is present. 0445 must stay opt-in and uncleared for hardware until D1–D3 are done.

**PUBLISH OK AFTER FIXES: D1, D2, D3, D4, D5, D6**
