# Review 1: patches 0425/0426 and the gs201 GPU writers (adversarial, 2026-11-22)

Scope: `xnu/patches/0425-sweet-mali-csf-gs201.patch` (new `bsd/dev/sweet_mali_csf.c` 1417 lines, `gpucs.h`,
`gpufw.h`, `sweet_mali_csf.h`), `xnu/patches/0426-sweet-mali-csf-iokit.patch` (`iokit/Kernel/arm/SweetMaliCSF.cpp`),
the shim writers (`shim/gpufw.c`, `shim/gpucs.h`, `shim/gpul2.c`, `shim/gpuprobe.c`, `shim/gpus2mpu.c`,
`shim/gpurails.c`, `shim/shim.ld`), `tools/mkpayload.py --gpufw`, `soc/google/gs201/soc.json` (gpu, s2mpg13) and
`tools/boards.py` (`_GPU_PINS_GS201`, `_ACPM_S13_REGS`). Line numbers are lines of the patch files.

Author: Claude (Anthropic). Reviewer: DeepSeek (different family, AGENTS.md rule 6). Reviewer ran no
adb/fastboot and touched no hardware; `tools/stack-apply --only-new 0426` PASS 373/373 (so the reviewed text is
the applied one), `tools/run-preflight --gen-bootargs --check --patches-only` PASS,
`tools/gen-wlan-hunks --check 0174 0206` in sync, `tools/audit_wlanh1.py --self-test` PASS,
`tools/test_mkpayload_gpufw.py` OK.

## Verdict

**No blocker for the use these patches were written for** (single client, `sweetcsf=3/4`, local `wip/*`, the phone
booted with `fastboot boot`). One MED and three SHOULD-FIX findings stand between this and "understood enough to
keep": they are all in the *concurrency* and *allowlist exactness* area, not in the bring-up sequence, which is
consistent with the observed runs. **Do not push, do not enable `sweetcsf` by default, do not let a second client
run as-is.** Also: the two open d3 problems have a concrete candidate cause here (S1), which is worth testing
before the next Mesa run.

## Findings

### M1 (MED): a waiting thread can keep using a group that another thread destroys or reuses

- Where: `0426:494-501` (`case 8` drops `fLock`, then `sweet_csf_wait(g, ...)`) against `0426:463-475` (`case 6`
  waits 5 s and calls `sweet_csf_group_destroy`), `0426:196-212` (`teardown`) and `0425:1613-1622`
  (`sweet_csf_group_create` reusing a slot).
- The group array is static, so nothing is freed, but after `groupDestroy` a waiter keeps polling
  `g->cs_in/cs_out/sync` and can ring `G_DOORBELL0 + (g->slot+1)*0x10000` for a slot that `groupCreate` has
  handed to another client, and reads `g->vm->as` of a destroyed (or reused) VM. With the user client opened
  by two processes (the d2/d3 setup already ran two clients) this is reachable from user space.
- Failure scenario: client A `wait(seq)` (0 or short timeout, i.e. Mesa's fence poll), client B
  `groupDestroy` -> A's next loop iteration services/kicks B's (or a new client's) group. No panic is expected
  (all pointers stay inside the core's static arrays), but the observed state is then not attributable.
- Fix: a `uint32_t waiters` per group, incremented under `csf.lock` before the loop and decremented after it;
  `csf_group_destroy` returns `EBUSY` (or waits) while `waiters != 0`. Alternatively keep the client's `fLock`
  during the wait and make the emulation single-threaded, but that blocks `boClose` for up to 5 s.

### S1 (SHOULD-FIX, and a candidate cause of the d3 stall): `csf_wait` writes hardware outside `csf.lock`

- Where: `0425:1370-1440` (`csf_wait`: `csf_service_csgs()` at `:1392`, the 20 ms kick at `:1409-1411`),
  `0425:1162-1171` (`csf_ring_csg`, a read-modify-write of `GLB_IN_DOORBELL_REQ`),
  `0425:1644-1651` (`sweet_csf_wait` takes no `csf.lock`, unlike every other wrapper), `0425:1626-1641`
  (`sweet_csf_submit` holds the lock while writing the same GLB word and the same doorbells).
- The lock comment (`0425:650-651`) says it "serializes the GLB interface, AS commands and doorbells (ping thread
  vs core API)". `csf_wait` violates that: the `r & ~bit | (~ack & bit)` sequence is not atomic, so a concurrent
  `csf_submit` (second client) or the 5 s ping thread can lose a CSG doorbell.
- This matches the d3 symptom exactly: *"one more queue doorbell always finishes it"* and *"with two GPU clients
  both stalled; sweetcsftest alone did 201 jobs without a stall"*. A lost doorbell and the documented workaround
  (re-ring after 20 ms) are the same phenomenon, and the stall needs two clients - i.e. the configuration where
  the race exists.
- Fix: take `csf.lock` around `csf_service_csgs()` and around the kick (`csf_ring_csg(g->slot)`), not around the
  poll loop (the loop must not block the ping thread for up to 10 s). Then re-run d3: if the kick stops firing,
  S1 was the cause; if it still fires, the stall is real and the next lead is the MCU wake-up (the doc's
  `GPU_IRQ_MASK 0` observation).

### S2 (SHOULD-FIX): the allowlist accepts any `LOCKADDR`

- Where: `0425:727` `case 0x10: case 0x14: return 1; /* LOCKADDR: a region of this VM's own space */`.
- Everything else in `csf_allowed` is an exact address/value pair; this one is not a check. The value is computed
  by `cs_lock_region()` (`0425:229-243`) from `[va, va+bytes)`, so a bug there, or a caller passing a range the
  PTE writes do not cover, locks the wrong region and the MCU keeps using stale TLB entries while the host writes
  page tables: silent corruption, no fault, no allowlist line.
- Fix: derive the expected value from the pending update (store it next to `vm->groups` before the LOCK) and
  compare, like the other cases. The 4 KiB alignment and the `< 2^48` bound (`0425:1089`) are already checked;
  the exact LOCKADDR is the missing one.

### S3 (SHOULD-FIX, citation): `AS_STATR & 1` as "operation pending" is not traced to a source

- Where: `0425:1094`, `:1108`, `:1140`, `:1156` - every UPDATE/LOCK/UNLOCK waits for `AS_STATR` bit 0 to be 0.
- If that is not the pending bit (panthor's `MMU_AS_STATUS_*`), the LOCK is not awaited and every live map is
  unsynchronised; if it is, the patch still has to say so where it is used. The cited files
  (`panthor_mmu.c:570-597`, `panthor_fw.h`, `panthor_gpu_regs.h`) are not under `~/pixelios-artifacts/refs/` on
  this host, so a reviewer cannot re-check the bit, the LOCKADDR encoding or `COH_NONE`/`RAW_RESET_DONE`.
- Fix: name `file:line` and the macro at each use, or pin the panthor tree in `refs/` like the wlan refs.

### S4 (SHOULD-FIX): a failed `vmBind` leaves the pages it already wrote mapped

- Where: `0426:286-318` (`vmBind`): `sweet_csf_vm_map` can fail part-way (VM table pool exhausted,
  `0425:1063-1070`), the PTEs written before that stay valid, and no `fBind` entry is recorded, so `vmUnbind`
  can never remove them and the range counts as free in the overlap check (`0426:291-294`).
- Failure scenario: a client that maps 33 pages into a 32-page VM fails on the last one, retries at the same VA
  with a different BO, and now both BOs are reachable at the same VA in the MCU's view; the first BO's pages are
  leaked for the VM's lifetime.
- Fix: on failure, unmap `[va, va + i*4K)` before returning (the already-written prefix), or make
  `sweet_csf_vm_map` all-or-nothing by checking the pool need first.

### L1 (LOW): `drain()` can hold a client lock for 20 s

`0426:184-193` waits 5 s per group, called from `clientClose`, `free`, `boClose` and `vmUnbind` with `fLock` held.
With the known stall that is 20 s of a stuck close. Log once and continue; fine for now.

### L2 (LOW): `covered()` adds without an overflow guard

`0426:260-268` `va + size <= fBind[i].va + fBind[i].size`; the callers cap the size (1 MiB, `0426:481`) and
`sweet_csf_submit` re-checks against `SWEET_CSF_VA_LIMIT`, so it is unreachable today. State the invariant in the
comment.

### L3 (LOW): `clientMemoryForType` maps whatever BO holds the handle now

`0426:358-371` returns the descriptor for `type == handle`; a client that maps an old handle after `boClose` and a
new `boNew` maps the new BO. Only ever a same-client mistake; note it.

### L4 (LOW, doc): the d3 section names a symbol that does not exist

`GPU-G710-2026-11-21.md` stage (d3), open problem 2, guesses `0426 ... bo_map_locked`. There is no such function
in 0426; name `clientMemoryForType` / `externalMethod` case 1 and 3, or drop the guess.

### L5 (LOW): `csf_dump_stuck()` is not read-only

`0425:1341-1367` prints a dump *and* rings one more queue doorbell (the working workaround) and sleeps 200 ms.
That is fine, but the comment should say "dump + re-ring", because a reader of "read-only dump" would not expect a
write.

### L6 (LOW): the wait loop services CSGs every 1 ms

`0425:1430` `delay(1000)` with `csf_service_csgs()` per iteration; d3 counted ~180 serviced events per stall. A
10 us .. 1 ms backoff (or servicing only when `JOB_RAW` says so) would cut the register traffic.

## What the reviewer could not verify

- The panthor citations (register offsets, `pack_region_range`, `MMU_AS_STATUS`, `CS_LOCK` encoding). No panthor
  tree is on this host; only the patch's own comments and the shim copy were cross-checked against each other.
- `fw_bcmdhd.map` is mentioned as a next lead for the Wi-Fi ack gap but is not in the tree (it is in the vendor
  image); nothing in this review depends on it.
- The userland side (`sweet_drm_csf.c`, the Mesa patch) is out of scope; the ioctl numbering in 0426's header
  comment was read against the emulation's calls and matches.

## What this means for the next d3 run

1. Fix S1 first (lock around servicing + kick) and re-run the *same* Mesa test. If `kick` stops printing, the
   "MCU is not woken" theory in the doc is unnecessary - it was a lost doorbell between two threads. If `kick`
   still fires, the stall is in the firmware/host contract and the leads in the doc stand.
2. Fix M1 before running two clients again; otherwise "both stalled" cannot be attributed to the GPU.
3. S2/S3 are cheap and make the next live-map failure explainable instead of silent.
