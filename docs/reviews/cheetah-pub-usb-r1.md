<!-- Publication review, package 3 (usb), 2026-11-29. Reviewer: DeepSeek V4.1 Flash (opencode-go/deepseek-v4.1-flash, plan agent, read-only, different family; AGENTS.md rule 8). Reviewed tree: wip/cheetah-on-main at ac64cac. Prompt: device/google/cheetah/docs/REVIEW-REQUEST-2026-11-29.md. Reviewer output below, unedited. -->

## Review — package 3: USB (shim/usbgadget.\*, shim/usbprobe.\*, shim/usbproto.c; xnu 0374/0379/0407)

Read `AGENTS.md`, the four scoped `AGENTS.md` and `device/google/cheetah/docs/PORT-STATUS.md` first. I built nothing, touched no phone, wrote no file.

**No blocker found.** The package contains no partition/GPT/bootloader/UFS-write path, no new register *address* (every MMIO offset written by 0374/0407 — `GEVNTADR*`, `GEVNTCOUNT`, `DEPCMDPAR0..2`, `DEPCMD` — already existed in 0369), no secret, and no weakening of `tools/test-bluejay-boot.py`.

### SHOULD-FIX

**F1 — `xnu/patches/0407-cheetah-gadget-pool-mapping.patch:19`, quote: "Applies to every board with a sweet-usb ADT node (cheetah, bluejay): same protocol, only the CPU-side address changes."**
The change is *not* applied on bluejay: `sweet_gadget_probe()` (0369) starts with `if (!sweet_gs201) return;` — "gs201 (cheetah) only: bluejay keeps its own USB log path (bsd/dev/sweet_usb.c)". The same over-broad sentence opens 0374:1/0379:1/0407:22 ("Any change ... is gated on the gs201 boot flag"), yet none of these three hunks contains a `sweet_gs201` reference; the gate lives in another patch.
Failure scenario: a porter trusts the note, removes the 0369 gate as "redundant" (both boards "already tested"), and the cheetah-only DMA-pool/vaddr assumptions now run on bluejay, where `bsd/dev/sweet_usb.c` owns the same controller. Fix is a one-line correction of the claim.

**F2 — `xnu/patches/0407-...patch:9`, quote: "Guess until a device run without sweetnogadget=1 reaches the same point."**
The patch admits its root cause is a guess, and `xnu/AGENTS.md` requires a recorded device boot result before a patch is done. The two halves differ in confidence: moving the `sg_line` copy from `sweet_gadget_transmit_data` into `sg_flush` after the retire check, plus per-slot buffers (`pool+0x1500+slot*512`, inside the shim's 4 KiB `USBG_UD_BULK_DATA`, clear of the 0x1440 TRB ring) is plainly correct; the physical→`ml_io_map` switch is reasoned from `pmap_switch()`/`pmap_clear_user_ttb_internal()` and is safe because `abl@f8800000` is `no-map` (kernel-devicetree.dts:17624-17627, gs201-facts.md:70-71) and the mapping is device/uncached.
Failure scenario: if the guess is wrong, kprintf still faults with the printf lock held and cheetah hangs again whenever `sweetnogadget=1` is not passed — but the tree now says "fixed". No new damage, so SHOULD-FIX (record a run label, or keep the "unverified" wording in `PORT-STATUS.md`).

### NIT

**F3 — `shim/usbgadget.h:76-79`: "Non-zero while a bulk IN transfer is still in flight (or the gadget faulted and will never drain)."**
`shim/usbgadget.c:1129` returns `g.inited && !g.fault && g.bulk_busy` — 0 when faulted. The drain loop in `loader_gs201.h:52` then exits early (which is the right behaviour), but the documented contract is inverted, so a future caller will misread it. Also `usbgadget_busy` is compiled only under `#if SOC_GS201` (`usbgadget.c:1125`) while declared unconditionally — a gs101 reference would fail at link, not at build with a clear message.

**F4 — `shim/usbgadget.h:15`: "EXACT register set of base 0x11110000 (usbprobe.c)"** is stale: the base is now board-derived (`usbprobe.h:26-30`, `soc.json usb_base`, cheetah DT `/usb@11210000`). The file whose contract the audit reads should say so.

**F5 — duplicated suppression comments:** `usbgadget.c:489/491`, `795/797`, `usbproto.c:277/279`, `361/363` repeat the same `/* style-allow: func-len ... */` line twice; and `/* style-allow: assert audited gadget object ... */` sits on functions with no assert (`ss_report`, `cat_str`, `session_reset`). The style report was made green by escape, not by asserts — style debt only.

**F6 — `shim/usbproto.c:163`: `/* String 2: "Pixel 6a shim log". */`** The gadget enumerates with a Pixel 6a product string on cheetah; cosmetic, not an identifier.

### Checked and clean
- Base change is a genuine fix, not a new write surface: `USBG_DWC3_BASE = USBPROBE_DWC3_BASE → USB_BASE` (board_config is force-included, `build.sh:130`); gs101 resolves to the same literal, so `usbgadget.o` stays equivalent.
- `usbprobe.c:352` now skips the gs101 PMU words on gs201 — matches PORT-STATUS ("usbprobe.c read gs101 PMU words that fault on gs201"); read-only either way.
- `--usb-gadget` is refused for sweet (`build.sh:139`) and forces HS-only on gs201 (`:143`), so the `0x11110000` fallback (`usbprobe.h:29`) cannot write a foreign block; the gadget has no bulk-OUT/command path (`usbproto.c` handles only line coding, INTO memory).
- 0374's HWO retire criterion *is* backed by a measurement: `USERLAND-2026-11-01.md:469-483`, "retire on the TRB's HWO bit (2026-11-02, hardware) ... the log is now byte-clean".
- I ran the two source audits read-only: `check_usb_safety(usbprobe.c)` passes, `usb_safety_selftest` 16/16, `usbgadget_source_selftest` 5/5 — the `int→int32_t` needle updates still mutate and still reject (mutation is asserted, so a drift cannot silently pass).
- No MAC/BSSID/IMEI/SSID/serial or firmware blob in these files or in `origin/main..HEAD` history (only `00:00:00:00:00:00`/broadcast); the earlier BSSID redaction is not recoverable from this branch.

PUBLISH OK AFTER FIXES: F1, F2

## Author response (Claude, 2026-11-29)

- F1 fixed: 0374/0379/0407 port notes name the gate (sweet_gadget_probe() early return, 0369); 0407 says cheetah only.
- F2 fixed: 0407 records that every cheetah boot since runs without sweetnogadget=1 and logs over the gadget (standard boot-args), and names the open log-stop bug.
- F3/F4 fixed in shim/usbgadget.h comments (busy contract, board-derived DWC3 base, verified against soc.json usb_base).
- F5/F6 left as style debt / cosmetic.
