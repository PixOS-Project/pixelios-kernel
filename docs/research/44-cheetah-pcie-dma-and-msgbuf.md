# 44 - cheetah PCIe1 DMA path and minimal msgbuf bring-up (desk research, 2026-11-20)

Nothing here has run. Tags: [src] source, [dts] cheetah `hardware/kernel-devicetree.dts`/`iomem.txt`, [repo] repo doc, [guess].
Sources (outside git): **G** = google-modules/soc/gs @ `057ab18a9cc0` (rc.c = `dwc-whi/pcie-exynos-rc.c`, iommu-whi = `iommu/exynos-pcie-iommu-whi`); **P** = `kernel/google-modules/wlan/bcmdhd/bcm4389` `android-gs-pantah-6.1-android16` @ `1366c40e1c7e`; **L** = `pcie-designware-host.c` @ `b07b626e`.

## 1. DMA path PCIe1 -> DRAM

| Block | Node / base | Notes |
|---|---|---|
| PCIe SysMMU | `sysmmu@145C0000`, `compatible = "samsung,pcie-sysmmu"`, `port-name = "PCIe_CH1"`, `hsi-block-num = 2`, `pcie-vid-num = 1`, no `power-domains`, no `secure_base` [dts l.2035-2047] | Bound by the pcie-iommu driver, not via `iommus =` (the RC node has no `iommus`/`s2mpu` phandle) [dts l.12585-12632] |
| HSI2 S2MPU | `s2mpu_hsi2@145e0000`, `compatible = "google,s2mpu"`, `always-on`, `sysmmu_syncs` -> `sysmmu_sync_hsi2@145f0000` [dts l.6129-6136, 2940] | gs201 builds `pkvm-s2mpu` (v1/v2 regs), `CONFIG_PKVM_S2MPU=m` [src gs201_defconfig:183, G Kbuild:71] |
| UFS | `ufs@14700000` (HSI2 block, 0x1460_0000..0x1478_9fff) [dts l.5243, iomem] | `dma-coherent`, no `iommus`, no `s2mpu` phandle |

How Linux uses the SysMMU (all [src]):
- `use-sysmmu` (rc.c:1863-1875) -> `pcie_sysmmu_enable(hsi 2)` at link-up (rc.c:3417, :85); the BCM EP gets `pcie_dma_ops` (rc.c:3502-3507).
- Every map is `pcie_iommu_map(dma_addr, dma_addr, ...)`: **identity, IOVA == PA** (rc.c:252-253, 296-297); mask 36 bit (rc.c:5294), XNU RAM 0x8_8000_0000..0x9_BE80_0000 fits [repo board.json].
- Enable: PT_BASE_PPN_VID, flush, CFG, `CTRL |= 0x5`, `CTRL_VID |= 1`, IOCC `CFG_VID |= bits 29:28` (iommu-whi.c:164-200). Disable ends with `CTRL := 0`, "full disable (by pass) as default" (:203-222).
- IOCC: RC own-conf `0x8E8 := 0x10101010`, sysreg HSI2 `0x730` bits 1:0 := 3 (rc.c:1649-1710, rc.h:170, 227-231).

Untouched SysMMU: `CTRL == 0` is bypass [src]; reset value 0 is a **guess**. If left enabled, an empty table faults in stall mode (:191) and could wedge PCIe1 [guess].

S2MPU: Android programs it from pKVM at EL2 (G `pkvm-s2mpu/common/hyp/s2mpu.c:180-212`). `CTRL0.ENABLE = 0` lets "all traffic through" (:194), yet S2MPUs "*must* reset to a state where all DMA traffic is blocked" (:186-191) [src]. L1 entries for GB 4..33 are read-only PROT_NONE (`kvm_s2mpu.h:351-353`); XNU RAM is GB 34..38. No pKVM runs under XNU: state = what ABL/EL3 left [guess]. gs101 G3D S2MPUs read `CTRL0=0` under XNU [repo research/30:52].

UFS is not behind `sysmmu@145C0000` (PCIe_CH1 only) [dts]. UFS DMA into XNU RAM works [repo], so `s2mpu_hsi2` (if it covers the whole HSI2 master port [guess]) is disabled or open for UFS's VID on GB 34+. That does **not** prove PCIe1 passes: tables are per VID (8) [src kvm_s2mpu.h:20].

Root port Command.MASTER: `dw_pcie_setup_rc` sets it (L:758-763) but our S22 is skipped [repo gs201 wlan_seq.json step 22]; BME=0 there may block upstream requests [guess]. Linux programs no inbound iATU [src].

## 2. Read-only probe registers

PCIe SysMMU, base 0x145C0000 (iommu-whi.h:94-139):
| Off | Reg | Meaning |
|---|---|---|
| 0x000 | MMU_CTRL | bit0 enable (ENABLE = 0x5, BLOCK 0x7); 0 = bypass |
| 0x004 / 0x008 | MMU_CFG / STATUS | QoS bits 10:7, override bit11; status undocumented |
| 0x030 / 0x034 / 0x038 | CAPA / VERSION / CAPA_1 | raw ver = bits 31:17 |
| 0x060 | INT_STATUS | pending faults |
| 0x070 / 0x078 / 0x080 / 0x088 | FAULT_AR_ADDR / AR_INFO / AW_ADDR / AW_INFO | last fault |
| 0x8000 / 0x9000 | CTRL_VID(0) / CTRL_VID(1) | bit0 enable, bit3 stall |
| 0x8004 / 0x9004 | CFG_VID | bits 29:28 shareable |
| 0x800C / 0x900C | PT_BASE_PPN_VID | page table PA >> 12 |

Skip 0x8010-0x8024 / 0x9010-0x9024 (flush) and 0x1000+ (TLB select).

HSI2 S2MPU, base 0x145E0000 (kvm_s2mpu.h:224-259, 286-345, s2mpu-regs.h):
| Off | Reg | Meaning |
|---|---|---|
| 0x000 | CTRL0 | bit0 ENABLE (0 = all traffic passes), bit1 IRQ, bit2 fault resp |
| 0x004 / 0x010 | CTRL1 / CFG | |
| 0x060 | VERSION | bits 31:24 arch: 0x11 = v1, 0x20 = v2 |
| 0x064 / 0x068 | INFO / STATUS | STATUS bit0 busy |
| 0x100 / 0x104 | NUM_CONTEXT / CONTEXT_CFG_VALID_VID | v2 VID->context map |
| 0x2000 | FAULT_STATUS | |
| 0x2004 / 0x2008 / 0x2010 + vid*0x20 | FAULT_PA_LOW / HIGH / INFO | INFO: VID 26:24, type 23:21, RW bit20 |
| 0x4004 + vid*0x200 + gb*8 | L1ENTRY_ATTR | bit0 L2TABLE_EN, bit1 RD, bit2 WR, bits 5:4 granule |
| 0x4000 + vid*0x200 + gb*8 | L1ENTRY_L2TABLE_ADDR | L2 PA >> 4 |

Read gb 34..38 x vid 0..7. XNU RAM passes if `CTRL0.bit0 == 0` or attr has RD|WR with `L2TABLE_EN == 0`; with L2TABLE_EN only log the address (never dereference). Skip 0x1000-0x1030 (invalidation) and 0x3000+ (select writes).

Also read: sysreg HSI2 `0x14420000 + 0x730` (IOCC shareability), RC DBI `+0x04` (root port Command) and `+0x8E8`.
Fault risk [guess]: a gated clock or EL2/secure-owned block can SError or hang; use guarded reads as `--gpu-s2mpu` [repo research/28 s.6].

## 3. Minimal msgbuf bring-up (P line numbers)

Flags 0x70050107 [repo] = (bcmpcie.h:44-118) v7, ASSERT_BUILT, DMA_INDEX, D2H_SYNC_XORCSUM, HOSTRDY, NO_OOB_DW, INBAND_DS; no 2BYTE_INDICES (4-byte index slots, dhd_pcie.c:13788), no IDMA, no DAR (:13841), no USE_MAILBOX.

**pciedev_shared_t offsets** (bcmpcie.h:358-433): flags 0x00, console 0x14, dma_rxoffset 0x24, h2d_mb 0x28, d2h_mb 0x2C, rings_info 0x30, scratch_len 0x34, scratch addr 0x38 (sh_addr_t lo,hi), host_scb 0x40, flags2 0x50, **host_cap 0x54**, **host_trap_addr 0x58**.
**ring_info_t** at 0x40c870 (:305-339): ringmem_ptr 0x00, h2d_w_idx_ptr 0x04, h2d_r_idx_ptr 0x08, d2h_w_idx_ptr 0x0C, d2h_r_idx_ptr 0x10, h2d_w/h2d_r/d2h_w/d2h_r _hostaddr 0x14/0x1C/0x24/0x2C, max_tx_flowrings 0x34, max_submission_queues 0x36, max_completion_rings 0x38.
**ring_mem_t** (16 B, :290-297): idx u16, type u8, rsvd, max_item u16 @4, len_items u16 @6, base_addr @8. Five consecutive entries: 0 H2D ctrl, 1 rxpost, 2 D2H ctrl cpl, 3 tx cpl, 4 rx cpl (:179-187; dhd_pcie.c:14139-14200). Index of H2D ring i at h2d_*_idx_ptr + 4i, D2H ring j at d2h_*_idx_ptr + 4(j-2).

DMA indices are optional: without `*_hostaddr` DHD uses "w/r indices in TCM" (dhd_pcie.c:13844-13966, override :7867); the firmware following suit is a [guess]. Index updates are 16-bit TCM writes (:6446-6497).

Doorbell: PCIe core `PCIH2D_MailBox` 0x140, DB1 0x144 (pcie_core.h:1030-1031, dhd_pcie.c:659-686), reached at **BAR0 + 0x2000 + reg** regardless of the window (pcicfg.h:652, aiutils.c:1135-1180): DB0 = BAR0+0x2140, DB1 = BAR0+0x2144. Value 0xFF000000 | ring<<16 | wr (dhd_msgbuf.c:116, :11545).

Ordered host steps, mirroring `dhd_prot_init` (dhd_msgbuf.c:4296-4450) and `dhd_set_host_cap` (:3829-3990):
1. Read ring_info and the 5 ring_mem entries; log max_* (DHD rejects zeros, dhd_pcie.c:13873-13930).
2. `host_cap` (0x54) := 7 | `DS_NO_OOB_DW` 0x1000 | `H2D_ENABLE_HOSTRDY` 0x400 | `UR_FW_NO_TRAP` 0x800000 = **0x00801407**. EXTENDED_TRAP_DATA is left out, so no trap buffer is needed (deviation from DHD).
3. `host_trap_addr` (0x58) := 0 (DHD writes a 4 KiB buffer here, :3988-3989; 0 is a [guess]).
4. For ids 0..4: ring_mem.base_addr := PA (lo,hi), max_item, len_items, then WR := 0, RD := 0 (`dhd_prot_ring_init`, :11035-11055). Item sizes (bcmmsgbuf.h:59-70): H2D ctrl 40, rxpost 32, D2H ctrl cpl 24, tx cpl 24, rx cpl 40 (v7). 64 items each fit 1 page [guess that the firmware accepts host-chosen counts].
5. Scratch: 0x38 := PA, 0x34 := 8 (:4370-4375, DMA_D2H_SCRATCH_BUF_LEN :140).
6. HostReady: DB1 (BAR0+0x2144) := 0x12345678 (`dhd_bus_hostready`, dhd_pcie.c:9220-9244; called at dhd_msgbuf.c:4379-4381).
7. Post 1 IOCTL response buffer on ring 0: `ioctl_resp_evt_buf_post_msg_t` (bcmmsgbuf.h:410-420): msg_type 0xB, epoch = seq % 253 (seq starts 254: bcmmsgbuf.h:39), flags 0, request_id = token, host_buf_len 8192, host_buf_addr (lo,hi). Write it, WR := 1, ring DB0 (`dhd_prot_rxbufpost_ctrl` :6129-6340). Event buffers (0xD) are optional for one IOCTL [guess].
8. IOCTL `ioctl_req_msg_t` (bcmmsgbuf.h:390-407; dhd_msgbuf.c:10746-10870): type 0x9, request_id 0xFFFE, cmd, trans_id, in/out len, host_input_buf_addr. Simplest: `WLC_GET_MAGIC` (0) -> 0x14e46c77 (wlioctl_defs.h:435, 680); DHD's first is `WLC_GET_VAR` "wlc_ver" (:5320-5326). Clean caches, WR := 2, DB0.
9. Poll D2H ctrl cpl WR at TCM d2h_w_idx_ptr (DHD reads the same, :12185-12188; no interrupts needed). Per 24-byte item: invalidate, require `epoch == seq % 253` (first = 1) and XOR of its 6 words == 0 (`dhd_prot_d2h_sync_xorcsum` :1485-1530, init :1776-1800). Expect 0xA IOCTLPTR_REQ_ACK, then 0xC IOCTL_CMPLT (`ioctl_comp_resp_msg_t` bcmmsgbuf.h:767-780: status, resp_len, trans_id, cmd; request_id = the response buffer's token, :7807-7892). Then write RD to the TCM d2h_r_idx (:11603-11640). The response data starts at the buffer start (:7892).

No other D2H ready handshake precedes DHD's first IOCTL [src]. SRPWR requests around TCM writes (dhd_pcie.c:6516) are skipped as at W3 [repo].

## 4. Host memory

- Contiguous, page-aligned (DHD needs 4 B, padded to a cache line: dhd_msgbuf.c:138, 370, 1875-1900): 5 ring pages, 8 KiB response, 1 page IOCTL input + scratch, all in GB 34-38.
- Non-coherent (no IOCC): clean before doorbells, invalidate before reading D2H data [repo research/30:61].
- The dongle gets **PA** (bypass or Linux's identity map), 64-bit lo/hi.

## 5. Risks and staged plan

Risks: SysMMU stall, S2MPU blocking the PCIe VID (error response, maybe firmware trap), root port BME=0, firmware DMA to zero addresses, cache incoherence, small rings rejected.

(a) **Read-only probe** (new boot-arg level). Read the section 2 tables plus the root port Command. Proof line: `SWEET WLAN: dma probe sysmmu ctrl=.. vid1=.. ptbase=.. s2mpu ver=.. ctrl0=.. gb34..38 vid0..7 attr=.. rc_cmd=.. iocc=..`. Go only if `sysmmu ctrl bit0 == 0` and (`ctrl0 bit0 == 0` or every VID has RD|WR on GB 34-38).
(b) **BME on, host addresses zero**: EP Command := 0x0006 (root port MASTER if clear), 2 s of console + fault/AER polls. Pre-ring firmware DMA is not answerable from source [guess: none, every host address is 0]. Proof: `... bme on: no trap, s2mpu fault=0 sysmmu int=0 aer=0`.
(c) **Rings + one IOCTL** (steps 1-9). Proof: ACK line, then `SWEET WLAN: ioctl cmd=0 status=0 len=4 val=0x14e46c77`. On timeout dump console, ring_mem and indices, then BME := 0.

## Observed: DMA-path state after ABL with the link held (2026-11-20)
Shim `WLAN_DMA_STATE=1 --wlan-hold`, `logs/cycle-20261120T064714Z.log`. Read-only; the reads marked FAULT were caught by
`try_read32` (unimplemented offsets).

| Block | Register | Value | Meaning |
|---|---|---|---|
| PCIe SysMMU 0x145C0000 | MMU_CTRL | 0x24 | bit0 enable = 0, so **bypass** |
| | VERSION | 0x80200001 | |
| | CTRL_VID0 / CTRL_VID1 | 0 | |
| | PT_BASE (both VIDs) | 0 | |
| | INT_STATUS | 0 | |
| | CAPA (0x30), CAPA_1 (0x38), FAULT_* (0x70-0x88) | FAULT | not implemented |
| HSI2 S2MPU 0x145E0000 | CTRL0 | 0 | **disabled, all traffic passes** |
| | VERSION | 0x11000002 | v1 (so 0x100/0x104 fault) |
| | L1 attr, GB 34-38 × VID 0-7 | all 0 | irrelevant while disabled |
| | FAULT_STATUS | 0 | |
| sysreg HSI2 | +0x730 | 0x10 | |
| Root port DBI | Command (+0x04) | 0x00100000 | Command 0: **MEM and MASTER off**; status has the capability list |
| | +0x8E8 | 0 | |

**Consequence.** The dongle can DMA to physical addresses in the XNU RAM once both bus-master bits are set:
- the endpoint Command (bit 2),
- the root port Command (MEM|MASTER = 0x6, as `pcie-designware-host.c:758-763`; our skipped S22).

No SysMMU or S2MPU programming is needed in the state ABL leaves.
