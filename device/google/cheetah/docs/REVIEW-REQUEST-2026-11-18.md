# Review request: cheetah hardware-writing changes of 2026-11-18

AGENTS.md rule 6/8: code that writes hardware is reviewed by a model of a *different family* than its
author before it leaves the local `wip/*` branch. Author of everything below: Claude (Anthropic).
Reviewer: any non-Anthropic model (e.g. DeepSeek via opencode). Paste the prompt below as-is.

---

Work alone. Do not spawn subagents. Do not run adb/fastboot, do not edit or commit; read only.

Repo `pixelios-kernel`, branch `wip/cheetah-usb-wdt`. Read `AGENTS.md`, `xnu/AGENTS.md`,
`shim/AGENTS.md` and `device/google/cheetah/docs/SESSION-2026-11-18.md` first (the facts and
device results the changes rely on). Review `git diff wip/cheetah-parity..wip/cheetah-usb-wdt`,
in particular:

1. `xnu/patches/0174-cheetah-gadget-pool-mapping.patch`: DWC3 gadget console. CPU accesses the DMA
   pool only through `ml_io_map`; per-TRB-slot buffers; `dsb` before START TRANSFER. Check: can the
   controller still read a buffer that is being rewritten; HWO/retire logic; behaviour on bluejay.
2. `xnu/patches/0175-cheetah-watchdog-keepalive.patch` + `0177`: `bsd/dev/sweet_wdt.c`. Writes only
   `WTCNT := WTDAT` (read back) on CL0, or clears EN/RSTEN with `sweetwdt=0`. Check: any path that
   writes another register or value; thread start/sleep correctness (`assert_wait_timeout` +
   `thread_block`); that a kernel hang really stops the pets; the `sweetwdt_hang`/`sweetwdt_stop` hooks.
3. `shim/loader.c` (WDT_ARMED reload before the jump), `shim/shim.c` (`measure_watchdog`, the
   gs201 PMU read probe, `KEY_PROBE` with its watchdog keepalive): read-only except the WTCNT reload.
4. `xnu/patches/0176-cheetah-fb-clear-border.patch`: zeroes framebuffer RAM once.
5. `tools/mkadt.py` (`/sweet-wdt` node only with `wdt_pet`), `tools/cheetah-cycle` (product check,
   re-flash userdata, fastboot boot, recovery, adb reboot bootloader).

For each finding: file + line, quoted, a concrete failure scenario, severity blocker / should-fix /
nit. Every register, offset and value must trace to a cited source or a measurement in
SESSION-2026-11-18.md; flag any that does not. Under 700 words.
