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

## 4. Milestone: XNU boots to SMP bring-up on a live USB console (observed)

The early sink was the wrong thing to keep fighting. Three fixes together unblocked the whole boot:

1. **TRB ring-slot rotation** in the early sink (`sweet_early.c`): reusing ring slot 0 for every
   transfer left the endpoint busy after the first line, so all later markers were dropped. Rotating
   slots 0-3 (like `shim/usbgadget.c` does) made the sink reliable end to end.
2. **Keep bootstrap TTBR0 alive** for SWEET builds (`arm_vm_init.c`, `#if defined(SWEET)` skips
   `set_mmu_ttb(invalid_ttep)`): the sink's V=P windows stay valid right through the physmap rebind.
3. **`sweet_gadget_serial_functions.init` was NULL** in `pexpert/arm/pe_serial.c`; `serial_init()`
   calls every registered entry's `init()`, so the NULL pointer caused a fetch abort at `pc=0`.
   Replaced with a no-op `sweet_gadget_init()` (the shim already armed the gadget).

With those, the boot (all on hardware, `cheetah`) now reaches:

```
... arm_vm_init -> pmap_bootstrap -> early I/O tables -> serial_init returned
kprintf initialized
initialize_screen: No video - forcing serial mode
Darwin Kernel Version 22.6.0 ...
vm_page_bootstrap: 321823 free pages, 3809 wired pages
VM bootstrap done
IOKit IOMD ...
iBoot version: sweet-shim
SWEET PRNG / pthread / AMFI / trust caches ...
SWEET: platform expert registered  (AKS / WDT / Surface / HID / battery)
ml_processor_register: 8 CPUs (cpu_number 0..7)
SWEET CPU: requested=8 selected=8
cpu_start() cpu: 0  ->  cpu=0 entered initCPU mpidr=0x0 ... SGI1 OK, ~1185 MHz
cpu_start() cpu: 1  ->  cpu=1 PSCI CPU_ON rc=0   <-- stalls here
```

The early console (V=P) hands over cleanly to the real `sweet_gadget` CDC-ACM console in
`pe_serial.c`, so the **full kprintf log now streams over the shim's enumerated USB gadget** - the
console problem is solved. The boot now stalls bringing up the first secondary CPU: PSCI CPU_ON
returns 0 but CPU 1 never reaches `initCPU` (no "cpu=1 entered initCPU" line), and the boot CPU
waits on it. The secondary re-runs the `start.s` Stage-0c hex marker, which points at the
secondary-entry/reset-vector routing (`sweet_secondary_entry` -> `LowResetVectorBase` ->
`reset_vector` CPU-data lookup) as the next thing to instrument.

Note (still true): keeping bootstrap TTBR0 alive also affects bluejay in this local tree and must
not be merged as-is; the early sink's TRB/data buffers (`0x1400`/`0x2600`) and the `pe_serial.c`
gadget's (`0x1400..0x1430`/`0x1500`) overlap the same endpoint, so the handover is racy but works.

## 5. SMP bring-up: 7 of 8 CPUs up, secondary stalls in arm_init_cpu (observed)

Two cache fixes unblocked the secondary-core path, which previously hung at the MMU enable:

1. **D-cache flush before the MMU enable** (`start.s`, common_start): the secondary comes out of
   PSCI CPU_ON with Android's stale D-cache lines at the very addresses the first translation walk
   reads. `bl FlushPoC_Dcache` (clean+invalidate by set/way) before `msr SCTLR_EL1` fixed the first
   hang. (Google Tensor's PSCI does not invalidate caches; Qualcomm's does, which is why the
   reference sweet port on Redmi never needed this.)
2. **Full D-cache clean before PSCI CPU_ON** (`cpu.c`, cpu_start): `CleanPoC_Dcache()` so the final
   kernel tables (`TTBR1 = cpu_ttep`, L1 at 0x88269c000, `L1[2016] = 0x20000008826a0003`) reach DRAM.

With those, the secondary now runs the whole asm path and reaches the V=P->KVA trampoline:

```
sweet_secondary_entry -> LowResetVectorBase -> reset_vector (finds CPU 1, MPIDR 0x100)
-> start_cpu -> common_start -> MMU on -> Ltrampoline -> arm_init_tramp
-> bl phystokv (leaf, returns) -> ret arm_init_cpu   <- then stalls
```

Diagnosed with temporary asm USB tags (TTRAMP1/TTRAMP2, since removed): the trampoline's `br x0`
to the KVA and `bl phystokv` both work, so the kernel pmap (`cpu_ttep`) and the physmap are valid.
The stall is the FIRST stack-using operation: `arm_init_cpu`'s prologue (`sub sp,sp,#0x40; stp ...`)
or `cpu_flags &= ~SleepState`. Verified on the boot CPU that cpu 1's `intstack_top`
(0xfffffe...c04000) is mapped (`L1 valid, topword=0`) and `cpu_ttep`/the kernel-text L1 entry are
correct, so the next thing to check is the actual SP value and `phystokv`'s return on the secondary
itself (the kprintf probe at arm_init_cpu's entry never prints, but the boot CPU's kprintf works
without a thread, so the argument pointer or the secondary's SP is the open question).

Note: the early `SWEET EARLY` marks and `SWEET CPU:` lines now all reach the log cleanly; the
Stage-0c/0e asm markers were removed because they re-ran on each secondary and corrupted the shared
USB endpoint.

## 6. SMP bring-up complete; boot reaches UFS mountroot (observed)

Two more fixes, then all eight CPUs came up and the boot ran into the BSD layer:

- **`pmap_clear_user_ttb()` cleared TTBR0 on the secondaries**, which broke the
  `pe_serial` gadget console: that console writes its DMA pool through the
  *physical* V=P address, and the boot CPU keeps TTBR0 alive (the arm_vm_init
  bring-up aid). Guard `pmap_clear_user_ttb()` with `#if !defined(SWEET)` in
  `arm_init_cpu` so the secondaries keep TTBR0 too. With that, CPU 1..7 each run
  `arm_init_cpu -> cpu_machine_idle_init -> cpu_init -> initCPU`, and the boot log
  ends with:
  `SWEET CPU: 8/8 CPUs initialized, SGI1 verified`.
- One of my own diagnostics was also a trap: the trampoline `bl sweet_usb_hex`
  clobbered `lr` right before `ret`, so `ret` looped back into the trampoline.
  It is removed; the trampoline is the clean `mov x19,lr / phystokv / mov lr,x19 / ret`.

With `sweetusb=1` (probe only, not `=2`) the boot then passes SMP, IOKit and the
BSD network stack (`ifnet_attach` lo0/gif0/stf0), and reaches the UFS driver at
`mountroot`:

```
SWEET CPU: 8/8 CPUs initialized, SGI1 verified
... ifnet_attach lo0/gif0/stf0 ...
SWEET UFS: command 0x00 timed out
```

So the current wall is **UFS init on gs201**: the controller does not answer the
first command (0x00), i.e. the cold bring-up (clock/power/PHY/reset) that Linux
does in `ufs-qcom`/`ufs-mediatek` is missing. `sweetusb=2` (the full USB gadget,
which creates a network interface at mountroot) is not usable yet either: it
`zalloc`s before the network stack is up and panics with a NULL zone.

## 6b. UFS state at the mountroot wall (observed)

`sweet_ufs` takes over the bootloader's UFS host (the shim does not run its cold
init on cheetah: `XNU_UFS` is not set, so `shim/shim.c` never calls
`ufs_cold_init()`). The take-over checks pass, but the first SCSI command never
completes. Register dump from the timeout:

```
SWEET UFS: command 0x00 timed out
  (slot 1 dbr 0x2 hce 0x1 hcs 0x10f is 0x0 cap 0x1303ff1f
   utrlba 0x84f84000/8 rsr 0x1 ocs 0xf)
```

So HCE is on, HCS says DP|UTRLRDY|UTMRLRDY (`0x10f`), the request-list run bit is
set (`rsr 0x1`), our list base was accepted, the doorbell for slot 1 is written
(`dbr 0x2`) - but the controller never fetches the UTRD (`ocs 0xf` = invalid, the
UTRD is untouched). Two variations were tried without changing it: `ufsdword=1`
(the standard DWORD PRDT instead of gs101's byte layout, since cheetah's DT has
`fixed-prdt-req_list-ocs`) and the gs101 slot-1 vs standard slot-0 split.

That points at the **gs201 UFS cold bring-up** - the PHY reference clock is
38.4 MHz (gs101 uses 26 MHz) and its calibration tables are not in the tree yet
(see `soc/google/gs201/docs/gs201-facts.md`, "UFS: the reason gs101's code must
not be copied"). Until those tables exist the controller will not fetch work.

## 7. Next steps

1. Extract the gs201 UFS PHY tables and sequence from the vendor source
   (`drivers/scsi/ufs/gs201/ufs-cal-if.c`, `ufs-cal.h`: `USE_38_4_MHZ`,
   `init_cfg`, `post_init_cfg`, `calib_of_pwm`, `calib_of_hs_rate_a/b`) into a
   generated `ufsphy_tables.h`, review it, then have the shim do the cold init
   (`XNU_UFS`) before the XNU jump.
2. Once the controller fetches requests, mount the root volume and continue to
   the iOS userland hand-off.
3. Capture the bring-up changes (SMP guard, D-cache flush, early console, the
   `byte_gran` override) as patches before anything is merged.



1. Bring up the gs201 UFS controller: GCC clocks, UFS PHY, controller reset and
   the reference clock, before the first command. Compare with the gs201 Linux
   UFS driver at the cited commit.
2. Once the root volume mounts, continue to the iOS userland hand-off.
3. Capture these bring-up changes (pmap_clear_user_ttb guard, D-cache flush,
   early console) as patches before anything is merged.



1. Pin down the secondary stall in `arm_init_cpu`: dump the secondary's SP and the `phystokv`
   return value (a leaf asm probe that does not touch the stack, or move the kprintf to after
   `machine_set_current_thread`).
2. Once all 8 CPUs reach `initCPU`, continue past `ml_cpu_init_completed` toward `mountroot`
   (gs201 UFS cold init) and XNU's ADT/UFS drivers.



1. Instrument the secondary-CPU path (`sweet_secondary_entry`, `reset_vector` CPU-data lookup,
   `start_cpu`) with the same Stage-0 asm markers to find where CPU 1 stops; the boot CPU then
   times out after 5 s.
2. Once all 8 CPUs come up, continue past `ml_cpu_init_completed` toward `mountroot` (gs201 UFS
   cold init) and XNU's ADT/UFS drivers.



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
- **The display works (observed 2026-11-01).** The bootloader hands over a live pipe (DSIM0, both DPHY
  windows, the DECON DSC encoder incl. PPS and DPP0's read channel, which still points at the splash
  buffer 0xFAC00000) and clears only the DECON window. `soc/google/gs201/shim/disp.c` re-enables window 0
  with DPP0 as its channel and unmasks the HW trigger on every gs201 boot, so the shim console renders on
  the panel, and XNU's own console follows through the `/sweet-fbcon` node (mkadt.py takes it from
  board.json `fb_base = 0xFAC00000`; the kernel logs `SWEET EARLY 17: fbcon config read; mapping` and the
  boot text is on the panel). Details, register values and citations: `soc/google/gs201/docs/09-gs201-display.md`.
