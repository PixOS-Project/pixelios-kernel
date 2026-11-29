<!-- Publication review, package 5 (gpu), 2026-11-29. Reviewer: DeepSeek V4.1 Flash (opencode-go/deepseek-v4.1-flash, plan agent, read-only, different family; AGENTS.md rule 8). Reviewed tree: kernel wip/cheetah-on-main at ac64cac. Prompt: device/google/cheetah/docs/REVIEW-REQUEST-2026-11-29.md. Reviewer output below, unedited except for dropping its 'I'll start by reading' preamble line(s). The author's disposition of every finding: device/google/cheetah/docs/PORT-STATUS.md, section 'Publication review 2026-11-29'. -->

## Package 5 review — GPU (shim `gpu*`, xnu 0425/0426/0446/0447)

Read: `shim/gpufw.c/.h`, `gpul2.c/.h`, `gpucs.h`, `gpujob.c`, `gpuprobe.c/.h`, `gpurails.c`, `gpus2mpu.c`, `gpupower.c`, `shim.c` (`.gpufw`/blob), `build.sh`, `soc/google/gs201/soc.json`, `tools/audit_gs201.py`, `tools/test_mkpayload_gpufw.py`, `mkpayload.py`, `tools/test-bluejay-boot.py` (diff + gpu sections), xnu 0425/0426/0446/0447 and their history. No phone, no build, no adb/fastboot.

### Review-1 status

- **M1 fixed.** `0425:1636-1678` `csf_group_hold/release` + `csf_group_quiesce`; `0426:671-700` case 8 holds the reference before `ulk()` and `sweet_csf_group_destroy` waits for `waiters == 0`. Slot reuse is no longer reachable from a waiter.
- **S1 fixed.** `0425:1546-1610` `csf_wait` takes `csf.lock` per iteration around `csf_service_csgs()` and the 20 ms kick, and drops it for the poll/`csf_dump_stuck` (which re-locks, `0425:1528`). No lock is held across the 10 s loop.
- **S2 open** — see G1. **S3 open** — see G2. **S4 open and now wider** — see G3.

### Findings

**G1 (SHOULD-FIX, S2): `LOCKADDR` is still not checked.** `0425:739` `case 0x10: case 0x14: return 1; /* LOCKADDR: a region of this VM's own space */` — the only allowlist entry with no value test. If `cs_lock_region()` (`0425:229`) is wrong for a range, or a caller locks a range the PTEs do not cover, the MCU keeps stale TLB entries while the host rewrites page tables: silent GPU-side reads/writes to the wrong BO, no fault, no log line. Failure: `vmBind` of a 2 MiB range at a VA below 2 MiB, the LOCK lands on a wider region, the firmware keeps a cached translation for a page the client then unbinds → the GPU writes a freed BO. Fix: store the expected `LOCKADDR` in `vm` at LOCK time and compare, as the other cases do.

**G2 (SHOULD-FIX, S3): `AS_STATR` bit 0 as "pending" still uncited.** `0425:631` `#define AS_STATR(n) (AS_BASE(n) + 0x28u)` (no macro name) and `wait_for(AS_STATR(vm->as), 0, 1, 0, 100000)` at `:1237, :1258, :1295, :1311`. If bit 0 is not `MMU_AS_STATUS_ACTIVE`, every live map is unsynchronised and the 100 ms waits are no-ops. `shim/gpufw.c:17` does name `AS_STATUS.ACTIVE`; 0425 does not. Fix: name the panthor macro at each site (or pin the tree in `refs/`).

**G3 (SHOULD-FIX): a half-finished map is left mapped.** `0425:1229` `(void)vm_reserve(vm, (unsigned)(bytes >> 21) + 6);` ignores the reservation result, `0425:1243-1250` breaks out of the PTE loop with `rc != 0` after earlier pages were written, and `0426:397-401` returns the error without unbinding. Since 199d083 the pool grows on demand, so "pool exhausted mid-map" is a live path. Failure scenario (review-1 S4, unchanged): a client maps 33 pages into a 32-page VM, page 33 fails, retries at the same VA with a different BO — both BOs are reachable at that VA and `vmUnbind` can never remove the first. Fix: reserve first and refuse before the first PTE, or unmap `[va, va + o)` on failure in `sweet_csf_vm_map`.

**G4 (SHOULD-FIX, rule-8 process): the two new gs201 writers are outside the shim audit.** `grep gpufw\|gpul2 tools/*.py` returns nothing; `tools/test-bluejay-boot.py` covers only `gpupower.c`/`gpujob.c` and only runs `if [ "$gs101" = 1 ]` (`build.sh:1207`). For `--gpu-fw`/`--gpu-l2` the only checks are the `nm -u` whitelist and "exactly one `try_write32` call site" (`build.sh:1188-1201`). `shim/AGENTS.md` requires extending `test-bluejay-boot.py` with a new register; the in-code allowlists and the host-test negatives (`gpul2_host_test.c:99-103`, `gpufw_host_test.c:447-449`) are good but a widened allowlist or a second write path in these files would not be caught by the gate. Not a weakening of bluejay; a coverage gap.

**G5 (NIT): no MCU halt on the fallback stop path.** `gpufw.c:807-818`: `if (out) { … halt … }` then `(void)w32(G_MCU_CTRL, MCU_DISABLE, sc);` — when the global interface was unusable the MCU is disabled without the halt that `panthor_fw_stop` does first. Harmless with no groups, but the deviation is undocumented; either halt unconditionally or say why not.

**G6 (NIT): stale comment.** `gpufw.c:4` "Freestanding, no static state" vs `shim.c:3274` "zeroed with .bss"; `shim.ld` places `.gpufw` `NOLOAD` after the stacks and `start.S` does not zero it — `gpufw.c:414-416` does. Also `gpujob.h:14` declares `int gpu_job_run(void)` for a `int32_t` definition (same width).

**G7 (NIT, known limitation):** `csf_group_quiesce` waits up to 12 s per group (`0425:1664-1677`), called from `drain()` → a `clientClose` with stuck waiters can block for ~8×12 s. Put it in `PORT-STATUS.md` with the stall section.

### Checked and clean

- **No partition/GPT/flash path:** nothing in `shim/gpu*` or 0425/0426 touches UFS or a partition; the shim writers write only GPU registers plus their own `.gpufw` scratch (`ram32` bounds-checked to `FW_RAM_BYTES`).
- **No firmware blob in git:** no binary additions in `origin/main..HEAD`; the blob is appended at build time from `$A/cheetah-fw/gpu/…` (`build.sh:652-665`, `tools/cheetah-standard-image:27`), `shim/out/` is ignored, and `mkpayload --gpufw` only carries it in the generated payload. `gpufw_host_test.c` skips the real blobs when absent.
- **Rails/regulators:** this package writes no PMIC/ACPM/clock: `gpurails.c` is read-only with gates and cited S2MPG13 offsets; `--gpu-fw` implies `--gpu-rails` (read) but not `--gpu-rail-on`; `gpupower.c` is still `#if SOC_GS101`.
- **S2MPU:** `gpus2mpu.c` is read-only (no store, no `try_write32`); one instance on gs201 with a cited base. Worth one line in `PORT-STATUS.md`: the G3D S2MPU is disabled, so a bad PTE lets the GPU DMA anywhere in DRAM.
- **Bluejay:** all gs201 additions are `#if SOC_GS201`-gated; `gpuprobe.c`'s `CMU_PLL_CONS` keeps the gs101 loop at 1..4; `gpujob.c` changes are type/comment only.
- 0446/0447 are read-only; the lock-free totals clamp per group (`min(sync, submitted)`), so a torn 64-bit read can only shift a gate decision by one tick.

**Verdict: PUBLISH OK AFTER FIXES: G1 G2 G3 G4**
