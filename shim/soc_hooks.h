#pragma once
#include <stdint.h>

/*
 * soc_hooks.h - board hooks: the points where the shared shim flow hands control to SoC code.
 *
 * Opt-in per SoC: `"shim_hooks": true` in soc/<vendor>/<soc>/soc.json. tools/boards.py then emits
 * `#define SOC_SHIM_HOOKS 1` into board_config.h and shim/build.sh compiles and links
 * soc/<vendor>/<soc>/shim/soc_hooks.c, which must define every hook below. Without the key
 * nothing changes: SOC_SHIM_HOOKS is 0, every call site in shim/ is compiled out
 * (`#if SOC_SHIM_HOOKS`), no SoC file is linked, and the loader macros at the end expand to
 * exactly the code they replace. No SoC on trunk sets the key today.
 *
 * SOC_SHIM_HOOKS is a capability, not a SoC name: shared code keys on it, never on the SoC.
 * A hook SoC also runs the probe flow (shim.c bluejay_probe, SHIM_PROBE) like gs101: watchdog,
 * FDT video and pstore, the opt-in probe sections, --boot-xnu. Its gs101-only steps (DECON re-arm,
 * PMU CPU prep, REBOOT_BL) stay compiled out there.
 *
 * Rules for every hook (shim/AGENTS.md, docs/SAFETY.md, docs/STYLE-C.md):
 *  - Read-only unless the write is audited: a register write goes through an allowlisted helper,
 *    cites its source, and extends the SoC's own audit module (never an exception in an existing
 *    audit, CONTRIBUTING.md). UFS stays read-only; nothing here may reach the UFS doorbell.
 *  - Every wait is bounded (a counter or a CNTPCT deadline) and logs what it waited for; the
 *    watchdogs may be disabled, so a hang stays a hang.
 *  - Log through console.h (con_*); the log reaches the screen, the RAM log, pstore and USB.
 *  - A hook may not assume an order other than the one documented here, and may not keep the
 *    MMU, caches or interrupts in a state other than the one it was called in.
 *  - The stop path (reset(), shim_stop(), shim_halt()) calls no hook: on a hook SoC it ends in
 *    PSCI SYSTEM_RESET only, never in another SoC's restart words.
 */

#ifndef SOC_SHIM_HOOKS
#define SOC_SHIM_HOOKS 0
#endif

#if SOC_SHIM_HOOKS
struct fdt_video;

/* soc_hook_entry() result bits */
#define SOC_ENTRY_USB_EARLY	(1u << 0)	/* --usb-gadget: start the live log now, not after the probes */

/* First call of the probe flow, before the watchdog step and before any FDT parse or console use
 * beyond the RAM log. For what must be recorded before anything else can hang: an early pstore
 * checkpoint at a zone the SoC knows, a read-only look at the watchdogs as the bootloader left
 * them. Returns SOC_ENTRY_* bits. */
uint32_t soc_hook_entry(uintptr_t dtb);

/* After the framebuffer was chosen (live FDT node or board.json fallback), before
 * con_set_video(). The SoC may arm its display pipe here, or set video->base = 0 to keep the
 * console off a panel nobody scans out (the log still goes to RAM, pstore and USB). */
void soc_hook_video(struct fdt_video *video);

/* Right after the console is up ("FB" line): report what the console uses. Read-only. */
void soc_hook_console(const struct fdt_video *video);

/* pstore_init(dtb) found no usable ramoops zone in the FDT: the SoC may arm a zone it knows
 * (board.json values with a cited source) so the checkpoints still land. Logs what it did. */
void soc_hook_pstore_fallback(void);

/* After checkpoint 1 (pstore armed, console up), before the watchdog report and the generic
 * probe sections: the SoC's own opt-in probe sections (each behind its own build flag) and
 * read-only reports. Saves pstore itself after a step that may hang. */
void soc_hook_probes(void);

/* --boot-xnu: first step of the handover section, before the UFS cold init and the rail/link
 * steps: a read-only survey of what the bootloader left behind. */
void soc_hook_pre_xnu(void);

/* loader_boot(): the payload address the SoC found itself (e.g. carried inside the kernel Image),
 * or 0 to scan the initrd [rd_lo, rd_hi) as usual. Consulted where the scan would run. */
uintptr_t soc_hook_payload(uintptr_t rd_lo, uintptr_t rd_hi);

/* loader_boot(): the boot-args flags XNU gets; returns flags plus the SoC's own bits. */
uint64_t soc_hook_bootflags(uint64_t flags);

/* loader_boot(): after every check and copy, immediately before the jump to XNU. Bounded; after
 * it nothing in the shim runs again (no console service, no USB poll). */
void soc_hook_before_jump(void);

#define SOC_HOOK_FIND_PAYLOAD(lo, hi, magic, n) \
	(soc_hook_payload((lo), (hi)) ?: shim_find_magic((lo), (hi), (magic), (n)))
#define SOC_HOOK_BOOTFLAGS(f)	soc_hook_bootflags(f)
#define SOC_HOOK_BEFORE_JUMP()	soc_hook_before_jump()
#else
/* Without hooks the loader macros are the code they stand in for (loader.c keeps its lines). */
#define SOC_HOOK_FIND_PAYLOAD(lo, hi, magic, n)	shim_find_magic((lo), (hi), (magic), (n))
#define SOC_HOOK_BOOTFLAGS(f)	(f)
#define SOC_HOOK_BEFORE_JUMP()	((void)0)
#endif
