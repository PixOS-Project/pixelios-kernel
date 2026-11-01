# 08 - gs201 UFS PHY calibration (research note)

Status: **tables extracted, sequence not implemented yet.** This note records where
the gs201 UFS PHY data comes from, what `tools/gen-ufsphy-tables-gs201.py` emits, and
what the cold-init sequence must do. Everything here is *read from source*
(LineageOS `android_kernel_google_gs201`, branch `lineage-21`) unless marked otherwise.

## Source

```
drivers/scsi/ufs/gs201/ufs-cal.h        enums (lyr, pmd), USE_UFS_REFCLK
drivers/scsi/ufs/gs201/ufs-cal-if.h     board enum (SMDK/ASB/HSIE/ZEBU/UNIV)
drivers/scsi/ufs/gs201/ufs-cal-if.c     tables + the apply sequence
drivers/scsi/ufs/ufs-exynos.c           UFS controller bring-up (HCI/UniPro)
```

`ufs-cal.h` sets `USE_UFS_REFCLK = USE_38_4_MHZ` (value 2). `ufs-cal-if.c` selects the
38.4 MHz rows with `#if (USE_UFS_REFCLK == USE_38_4_MHZ)`. The gs101 tables were built
for 26 MHz and must not be reused.

## What is generated

`tools/gen-ufsphy-tables-gs201.py <ufs-cal-if.c>` writes
`soc/google/gs201/shim/ufsphy_tables.h` (checked in; regenerated only when re-deriving).
It:

- resolves the `USE_UFS_REFCLK` `#if` blocks to the 38.4 MHz branch;
- drops `BRD_ZEBU` (emulation-only) rows;
- skips the `*_card` tables (`HOST_CARD` test mode, not a phone);
- keeps `evt0` and `evt1` separate (the chip EVT revision selects one).

Each row is `{ lyr, pmd, off, val }`:

| field | meaning (ufs-cal.h) |
|---|---|
| `lyr` | access path: `UFS_L_PCS_*`, `UFS_L_PMA_*`, `UFS_L_UNIPRO_*`, `UFS_L_*_WAIT` |
| `pmd` | power mode the row applies to (`UFS_PMD_PWM*`, `UFS_PMD_HS*`, `UFS_PMD_ALL`) |
| `off` | register offset in that block (`ufs_cal_phy_cfg.addr`) |
| `val` | value to write (`ufs_cal_phy_cfg.val`) |

gs201-specific rows that gs101 does not have and that the generator keeps:
`0x0A4 = 0x22` and `0x0F0 = 0x14` (both `UFS_L_PMA_COMN`), plus `0x2808 = 0x2`.

## The access mechanism (`__config_uic`, ufs-cal-if.c)

| `lyr` | what to do |
|---|---|
| `UFS_L_UNIPRO_STD_MIB` / `_DBG_MIB` / `_DBG_APB` | `unipro_writel(val, addr)` |
| `UFS_L_PCS_*` | `__set_pcs(lane, addr, val)`: write `__WSTRB | __SEL_IDX(lane)` to `UNIP_COMP_AXI_AUX_FIELD`, then `val` to `offset`, then `__WSTRB` to the AUX field |
| `UFS_L_PMA_COMN` | `pma_writel(val, addr)` |
| `UFS_L_PMA_TRSV` | `pma_writel(val, addr + PHY_PMA_LANE_OFFSET*lane)` |
| `UFS_L_PLL_WAIT` / `_CDR_WAIT` / `_CDR_AFC_WAIT` | poll the PHY lock bits (bounded) |
| `UFS_L_COMMON_WAIT` | `udelay(val)` |

`__set_pcs` is the only indirect path (PCS is reached through the UniPro AUX field). PMA
and UniPro are direct register writes.

## The sequence

```
ufs_cal_pre_link(p):
    p->mclk_period / _rnd_off / _unipro_18 = __get_mclk_period*()   (from the ref clock)
    apply init_cfg_evt0 (evt_ver==0) or init_cfg_evt1 (evt_ver==1)
ufs_cal_post_link(p):      apply post_init_cfg_evtX
ufs_cal_pre_pmc(p):        apply calib_of_pwm  (PWM) | calib_of_hs_rate_a/_b (HS gears)
ufs_cal_post_pmc(p):       apply post_calib_of_pwm / post_calib_of_hs_rate_a/_b
```

The rows are filtered by `pmd`: a row runs when `row.pmd & requested_pmd` (e.g. `PMD_ALL`
always, `PMD_HS` only for a high-speed gear change). `ufs_cal_init` (ufs-cal-if.c:1226)
drives the whole thing for the driver.

## Result (observed on hardware): the UFS root is readable

After the cold init + the device-init the boot reads the storage and reaches
`mountroot`:

```
UFSINIT linkstartup res=0            (link up)
SWEET UFS: fDeviceInit set -> 0      (QUERY REQUEST 0x16, slot 0, response 0x36)
SWEET UFS: fDeviceInit done after 0 ms
SWEET UFS: "userdata" on LUN 0: first block 0x245de6, 112550 MiB, read-only
BSD root: ufsroot0, major 1, minor 0
hfs_ValidateHFSPlusVolumeHeader: unknown Volume Signature : 2b77
cannot mount root, errno = 19
```

So the UFS host + device are fully operational: the GPT is read and `userdata`
is found at LBA 0x245de6. The HFS+ mount then fails only because `userdata`
still holds Android's filesystem, not an HFS+ root - that is a *file system*
content step (`fastboot flash userdata` with the iOS root, destructive and
user-confirmed), not a UFS bug.

Two device details found on the way:
- Query/device-management UPIUs (fDeviceInit) must go to **slot 0**
  (`HCI_UTRL_NEXUS_TYPE 0xFFFFFFFE`); SCSI goes to slot 1.
- The first TEST UNIT READY is refused (response 0x01 / status 0x02) but the
  READ(10) commands succeed, so the driver proceeds and reads the GPT correctly.

## Earlier result: the cold init links up (observed on hardware)

`soc/google/gs201/shim/ufsinit.c` now implements the cold init from these tables
(offset conventions: PCS/UniPro are byte offsets in 0x14780000, PMA is a byte
offset in 0x14704000, PMA lane 1 = +0x800; the table `off` is already a byte
offset). With `XNU_UFS=1` the link comes up: `UFSINIT linkstartup res=0`, HCS
reports the link, and the first SCSI commands now **complete** instead of timing
out. The device answers the first TEST UNIT READY with
`response 0x01 status 0x02` (TARGET_FAILURE / CHECK CONDITION) with an empty
sense block, so `mountroot` still stops - but at the device response now, not at
a dead controller.

What is still missing (next step):
1. The device answers **every** LUN (0-7, 0xB0) the first TEST UNIT READY with the
   same `response 0x01 status 0x02` (TARGET_FAILURE / CHECK CONDITION, empty
   sense), so it is not a LUN or slot selection: cheetah's UFS device needs the
   UFS **device-init** step (fDeviceInit / the device power mode) after the ABL
   shutdown, which neither the shim nor sweet_ufs does today. The gs101 device is
   already initialised by ABL, cheetah's is not.
2. The gs101 pre-HCE PMU probe is gs101-only; gs201's PMU is 0x18060000 (device
   DT "samsung,gs101-pmu"), the UFS-power offset there is not yet read from V.

## What is still missing (next step, needs review)

`soc/google/gs201/shim/ufsinit.c` is still the refusal stub. The cold init needs:

1. the PHY access primitives above (PCS indirect, PMA, UniPro) against
   `UNIPRO 0x14780000` / `PMA 0x14704000`, plus the UniPro AUX-field strobe;
2. `__get_mclk_period*()` for the 38.4 MHz ref clock (ufs-cal-if.c);
3. the row filter (pmd) and the sequence order above;
4. the controller/link bring-up around the PHY (the gs101 `ufsinit.c` shows the
   HCI/UniPro link steps and is the structural template, but its PMA/PCS offsets are
   gs101-specific and must be replaced by these tables).

Hardware-touching, so it must be reviewed by a different model family than the author
before it is trusted (AGENTS.md rule 6). Until then `ufs_cold_init()` keeps returning -1
so every caller takes its error path instead of touching the controller.
