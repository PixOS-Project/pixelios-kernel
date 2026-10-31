# cheetah XNU bring-up: working notes 2026-10-31

Continuation of `SESSION-2026-10-30.md`. Everything tagged **observed** (hardware), **source** (cited
file) or **guess**.

## 1. The early console now works past the MMU (observed)

The blocker of the previous session is solved: XNU's own output reaches the host through the USB gadget
the shim leaves running, from the kernel's first instructions on. Two page-table facts made it work, both
installed in `osfmk/arm64/start.s` in the same first L2 page (16 KiB granule, so one L1 entry covers
64 GB and `0x880000000`, `0x11200000`, `0xF8800000` all share L1 index 0):

- the **DWC3 register block** at `0x11200000` as one 32 MB Device-nGnRnE block;
- the **gadget DMA pool** at `0xF8800000` (the ABL event buffer the shim took) as one 32 MB
  Normal-Non-Cacheable block. This was the missing piece: the pool sits far below the kernel's RAM
  window (`0x880000000` + 5.09 GiB), so every post-MMU TRB/payload write faulted.

XNU's early writer uses its **own** TRB slot (`pool+0x2580`) and payload buffer (`pool+0x2600`), so it
does not collide with the shim's 4-slot ring (`pool+0x1400`) or its 4 KiB buffer (`pool+0x1500`).

Observed log of a run:

```
JUMP 00000008814BD488
SWEETXNU ENTER                     <- entry, MMU off
0000000881180000 0000000881188000 0000000881188003   <- L1 PA, L2 PA, L1[0] (valid table)
00600000112006.. 00600000880060.. 0000000880000601   <- L2[8] DWC3, L2[124] pool, L2[PC]
POTMM                              <- post-MMU marker
SWEET EARLY 1: arm_init entered (MMU on)
SWEET EARLY 11: pre_sign done
SWEET EARLY 12: slide rebase done
SWEET EARLY PANIC: Synchronous exception taken while SP1 selected ...
```

## 2. Where XNU stops (observed)

A synchronous exception between mark 12 (`arm_slide_rebase_and_sign_image` done) and the next step,
before `cpu_data_init(&BootCpuData)`:

```
pc = lr = 0xfffffe00074b4bfc   (resolves to _current_percpu_base + 0xc)
esr = 0x96000006 (data abort, translation fault)
far = 0x0000000000000220       (offsetof(thread_t, machine.pcpu_data_base))
```

`current_percpu_base()` is `current_thread()->machine.pcpu_data_base` (source: `osfmk/arm/cpu_common.c`),
and on arm64 `current_thread()` reads `TPIDR_EL0` (source: `osfmk/arm/locks.h`), which `start.s` clears on
the cold path ("updated in ml_parse_cpu_topology(), which happens later"). A null thread pointer therefore
dereferences `0x220`. Which statement in that window touches per-CPU state is **not yet identified**;
marks 13 (`cpu_data_init` done) and 14 (before it) never print, so the fault is at or before the
`const_boot_args = *args` / `cpu_data_init(&BootCpuData)` pair.

Note: an earlier run showed a *different* panic (`phystokv: illegal PA: 0x66`). That one was **my bug**:
the diagnostic block used `x21` as a scratch register for the text length, and `x21` is the CPU-data
physical address in `start.s` (`cbnz x21, Ltrampoline`). Fixed by using `x8`; it is a good reminder that
every register in that window is live.

## 3. Tooling built for unattended runs

- `/tmp/opencode/pixrun.sh` - `ensure_fastboot` / `wait_android` / `run_image`: puts the phone into
  fastboot whatever state it is in, boots an image, captures the gadget log, and always brings Android
  back (watchdog in the test builds, `fastboot reboot` if it lands in the bootloader). It refuses any
  device whose `getvar product` / `ro.product.device` is not `cheetah`.
- `/tmp/opencode/cycle.sh NAME` - one full iteration: payload from the current local kernel, boot image
  with the test shim (watchdogs armed, 20 s window before the jump), run, print the log from the jump on.
- `tools/xnu-local-build` remains the kernel build (~2 min incremental). Its last step (symbolsets)
  fails; the kernel binary is complete and works.
- Panic diagnostics added locally: the early panic prints a stack scan of kernel-text return addresses
  (`PANIC ST:`), and `phystokv`'s panic prints its caller. The unstripped kernel plus `nm -n` resolves
  every address to `symbol + offset` (the frame-pointer chain is unusable: calls go through the V=P->KVA
  trampoline).

## 3b. Update after the register fixes (observed, same day)

The panic above was **our own bug**: the diagnostic block used `x20` (boot args pointer) and `x19` as
scratch, and the `SWEET_HEX64` macro used `x20` as its write cursor. That nulled the boot args, which is
why `const_boot_args = *args` faulted at `far = 0x220` (inside the `boot_args` struct). With the block
rewritten to use only `x0`-`x18`, XNU now walks through the whole early init:

```
1 arm_init entered -> 11 pre_sign -> 12 slide rebase -> 15/16/17 boot_args copy
14/13 cpu_data_init -> 2 PE_init_platform -> 3 ml_parse_cpu_topology
4 cpu_bootstrap -> 5 kernel_startup_bootstrap -> 6 cpu_init
7 entering arm_vm_init -> 8 leaving bootstrap TTBR0 -> 9 kernel framebuffer VA live
19 relocate returned   <- then silence
```

So XNU reaches `arm_vm_init` and stops exactly at

```c
	set_mmu_ttb(invalid_ttep & TTBR_BADDR_MASK);   /* TTBR0 off */
	flush_mmu_tlb();
```

The early console's DWC3 (`0x11200000`) and DMA-pool (`0xF8800000`) mappings live in the **V=P
(TTBR0) table**, so the first console write after TTBR0 is dropped faults, and the fault path cannot
print either (same unmapped registers). Nothing is wrong with XNU here: the sink simply loses its
addresses.

**Attempted, not yet working:** map the DWC3 and the pool at fixed VAs above the low globals
(`SWEET_EARLY_FB_VA` and `+32 MB`, i.e. the two slots patch 0012 uses for the framebuffer) and repoint the
sink in `sweet_early_relocate()`. Two placements were tried:

- mapping before `arm_vm_physmap_init()` (where patch 0012 maps the framebuffer): the physmap init runs
  afterwards and the sink dies at the same place as before;
- mapping after `arm_vm_physmap_init()`: a read probe of `SWEET_EARLY_FB_VA + 0xc120` (the DWC3 GSNPSID)
  faults with `far = 0xfffffe000200c120`, i.e. the slot was written (no assert) but the live TTBR1 does
  not see it - `phystokv()` of the table PA apparently no longer refers to the table the MMU walks.

So the remaining work is in the pmap: find the L2 page the final TTBR1 actually uses (or ask
`pmap_map_bd`/`ml_io_map` to map the two windows once the pmap is up) and repoint the sink there. The
framebuffer path in `sweet_early` is disabled when `early_fb == NULL` (cheetah has none), so only the USB
sink draws.

## 3c. Further progress (observed, same day, later)

Two more things were tried for the console-across-TTBR0 problem:

1. Mapping the two windows into the *live* TTBR1 (read from the register, written through the V=P alias)
   - **failed**: for those VAs the final table has no L2 page at all, so the slots were never installed and
   the read probe faulted.
2. `ml_io_map()` after `pmap_bootstrap` (`sweet_early_rewire`) - the sink is parked across the blind
   window; it did not produce output, so either the boot does not reach that point or `ml_io_map` is not
   usable yet.

**What worked instead: keep the bootstrap TTBR0 alive** in `arm_vm_init` for SWEET builds (skip
`set_mmu_ttb(invalid_ttep)`). That trades one of XNU's safety checks for visibility and keeps the sink's
V=P windows valid. With that, the boot now reports:

```
8 leaving bootstrap TTBR0 -> 19 relocate returned -> 11 physmap table pointers rebound
12 calling pmap_bootstrap -> "pmap_bootstrap entered"
```

and then stops **inside `pmap_bootstrap`, in `lck_grp_init(&pmap_lck_grp, "pmap", ...)`**: the marks in
`lock_group.c` show several groups initialised successfully ("bzero done" -> "id assigned") and the next
one dying in `compact_id_get_locked()` (which grows the compact-ID table when the slab pointer is NULL).
Not yet diagnosed further; it may be a table-growth path that assumes earlier initialisation, or an
allocation made before the zone allocator is ready for it.

Note the register lessons from this session: in `start.s` only `x0`-`x18` are scratch in the early window,
`x19`/`x20`/`x21` hold the reset-handler data, the boot args and the CPU-data PA; and the asm markers must
use a TRB inside the endpoint's configured ring (`pool+0x1400`), not a private slot - a TRB outside the ring
never completes and leaves the endpoint busy, after which the C-side writer silently drops every line.

## 3d. State at the end of the session (observed)

With the bootstrap TTBR0 kept (see 3c) and the sink's flush waiting instead of dropping lines, the boot
reaches:

```
7 entering arm_vm_init -> 8 leaving bootstrap TTBR0 -> 10 TTBR0 off; TLB flushed
11 physmap table pointers rebound   <- last reliable line
```

and stops there. `arm_vm_init` has just rebound the physmap (`kva_active = TRUE`, `phystokv()` now uses the
new tables), which is exactly where the sink's V=PA windows stop being valid: the next console write does
not arrive. Mapping attempts at that point (`ml_io_map` before/after `pmap_bootstrap`, live-TTBR1 patching)
were inconclusive - either `ml_io_map` is not usable yet or the mapping lands in a table the MMU does not
walk.

Also learned: the sink is **lossy under bursts** (one 4 KiB buffer, drop when the endpoint is busy); a burst
of markers (e.g. every lock group) silently truncates the log, which cost several confusing iterations.
The current build waits up to ~2M spins instead of dropping, which is better but still not a queue.

## 3e. Prepared, not yet run (device was disconnected)

Two changes are implemented in the local build tree and compile, but have not been booted:

1. **The early sink is now a queue, not a single buffer.** `sg_putc` appends to a 1 KiB byte queue and
   `sg_pump` sends chunks only when the previous transfer's *event* has landed (`sg_inflight`, cleared by
   `GEVNTCOUNT`). Using `DEPCMD.CMDACT` alone was wrong: it reports command acceptance, not completion, so
   the data buffer was overwritten while the controller was still reading it (the garbled marker text seen
   in one run). Lines are only lost past a 1 KiB backlog - the burst truncation that cost several
   iterations is gone.
2. **`pmap_map_bd` instead of `ml_io_map`.** After the physmap rebind in `arm_vm_init` (mark 11) the two
   windows are mapped through the pmap itself - DWC3 (`0x11200000`, device) at `SWEET_EARLY_FB_VA` and the
   DMA pool (`0xF8800000`, `PMAP_MAP_BD_WCOMB`) one 32 MB block above - and `sweet_early_set_windows()`
   repoints the sink. `ml_io_map` was the wrong tool there: it needs the pmap fully up, and its failure
   was silent.

If the mapping works, mark 18 ("console rewired (pmap_map_bd)") appears and the rest of `arm_vm_init`,
`serial_init` and the startup phases become visible.

**Note for the next session:** keeping the bootstrap TTBR0 alive (`#if defined(SWEET)` in
`arm_vm_init.c`) is a debugging aid, not a fix - it also applies to bluejay in this local tree and must not
be merged as-is.

## 4. Next steps

1. Identify the per-CPU access between marks 12 and 14 (add marks between the individual statements, or
   disassemble `arm_init`; `otool -tv` in the local toolchain did not produce output for this Mach-O).
2. If it is `cpu_data_init(&BootCpuData)`, check what sets `TPIDR_EL0`/the boot per-CPU base on this tree -
   a valid bootstrap thread pointer may be missing for gs201.
3. Then `PE_init_platform` -> `arm_vm_init` -> `serial_init`; the remaining marks (2, 3, 15, 16, 19, 20)
   will show the progress.
4. Phase 2 (gs201 UFS cold init, 38.4 MHz tables) so `mountroot` works and XNU's own USB log driver
   (`sweet_usb_probe`, started from `sweet_ufs_init`) becomes available in addition to the early sink.

## 5. Notes on the device

- The phone always came back to Android by itself in the last runs (ABL watchdog, ~60-100 s); the shim
  test builds deliberately leave the watchdogs armed.
- No UART cable is worth buying: measured with root + debugfs `pinmux-pins`, no pin is muxed for the
  console UART (`10a00000.serial`, ttySAC0); only `uart18` (`181b0000.serial`) has pins. The DT's
  `uart_virt_states = "0000000000000000"` matches that.
- The display is alive but DSC-compressed (see the previous report); screen output is its own project.
