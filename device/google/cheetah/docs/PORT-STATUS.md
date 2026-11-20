# Pixel 7 Pro (cheetah) port status

Target: `fastboot boot` the PixOS shim on cheetah, then give XNU the same kind of machine the Pixel 6a
gets.

**State 2026-11-20:** iOS boots on cheetah and the UI works - panel, touch, battery, power and volume
keys (*observed on hardware*, session 2026-11-18 and patches 0179-0183); Bluetooth answers
`HCI_Reset`/`Read_Local_Version` over UART18 (*observed*); Wi-Fi reached the BCM4389 firmware under XNU
on the old branch and now moves onto main's Wi-Fi stack (`docs/ON-MAIN-2026-11-20.md`). The port table
below is the original Phase-0 record; the 2026-11-19/20 topic docs supersede the open items.

## Where the data came from

- `hardware/kernel-devicetree.dts` - the DT the bootloader passes to the kernel, extracted from the
  device. Line numbers in `soc/google/gs201/docs/gs201-facts.md` refer to it.
- `hardware/iomem.txt` - `/proc/iomem` from the same boot.
- `LINEAGEOS/android_kernel_google_gs201` (`lineage-21`) as the vendor-kernel reference; every claim
  taken from it names the file.

## What is already known

| Fact | Value | Status |
|---|---|---|
| DRAM | six 2 GiB banks: 0x80000000 and 0x880000000 / 0x900000000 / 0x980000000 / 0xa00000000 / 0xa80000000 | read from source |
| High RAM | 0x880000000..0xb00000000 is contiguous (10 GiB), no reserved-memory node inside | read from source |
| GIC | GICD 0x10400000/0x10000, GICR 0x10440000/0x100000 | read from source |
| Timer | 24576000 Hz, virtual timer INTID 27 | read from source / derived |
| CPUs | 8: 4x A55 (MPIDR 0x000-0x300), 2x A78 (0x400-0x500), 2x X1 (0x600-0x700) | DT + platform spec |
| UFS | HCI 0x14700000, UniPro 0x14780000, PMA 0x14704000 | read from source |
| UFS refclk | **38.4 MHz**, own calibration tables, standard DWORD PRDT | read from source |
| USB | DWC3 0x11210000/0x10000, ABL no-map window 0xf8800000/16 MiB | read from source |
| Display | 1440x3120 panel (s6e3hc4), stride 5760 | read from source |

## What is still unknown (hard stop)

1. ~~**framebuffer base and size**~~ - **answered: there is none.** No framebuffer node is handed over, and
   a read-only dump of the whole DECON0 window after handover (0x1c240000 + 0x6000, all 6144 words readable)
   holds no window base and no DRAM address: the bootloader clears its splash windows. `fb_base` stays 0 and a
   cheetah image runs with the screen console off; log via USB. A panel console would mean porting DECON+DSIM.
2. ~~**live memory map / carve-outs**~~ - **measured.** The probe printed all six /memory banks and all 43
   reserved-memory children. `board.json` now carries `xnu_ram = 0x880000000 + 0x13E000000` (4.97 GiB): the
   contiguous free part of the high bank below the first carve-out (faceauth_tpu at 0x9be800000).
3. ~~**UFS cold re-init**~~ - **ported** (patches 0371/0372, the 38.4 MHz PHY tables in
   `soc/google/gs201/shim/ufsphy_tables.h`); the iOS root mounts from `userdata` (*observed on hardware*).
4. ~~**ACPM/PMIC, WLAN, GPU, touch, keys, userdata size**~~ - ACPM rails, the MAX77759 battery/charger,
   the power key, touch and the volume keys are read/observed (*observed on hardware*, patches 0182/0183,
   0179); Wi-Fi and BT have their own docs (`WIFI-BT-RESEARCH-2026-11-19.md`, `ON-MAIN-2026-11-20.md`);
   the GPU is still research only (gs101 results, nothing on gs201).

## Phase 1 progress (2026-10-30, observed on hardware)

`fastboot boot` on cheetah now runs the full probe and streams its log live over
the USB CDC-ACM gadget (`--usb-gadget`, `tools/usb-log.py capture`). Two gs101
leftovers blocked that and are fixed: the DWC3 base was hardcoded to 0x11110000
in two files (cheetah's is 0x11210000), and `usbprobe.c` read gs101 PMU words
that fault on gs201.

Measured: entry at EL2, `CNTFRQ_EL0` = 24.576 MHz, PSCI 1.1 with all 8 cores
coming up (MIDRs: 4x A55 0xD05, 2x A78 0xD41, 2x X1 0xD44), GICD_TYPER
0x079041E, UFS HCI readable, DWC3 in device role with the event buffer inside
`abl@f8800000`, and **no framebuffer** - the bootloader hands none over, so the
screen console stays off and the log is USB/pstore only.

pstore is write-only in practice on cheetah: the bootloader rewrites the
ramoops zone with its own ~30 KB log at every boot, so a shim checkout never
reaches Android. Use the USB log.

## Order of work

1. **Phase 0 (done here, host only).** gs201 `soc.json` and cheetah `board.json` from cited sources;
   gs201 shim refuses instead of applying gs101's tables; bluejay stays byte-identical; gate green.
2. **Phase 1 (done, on hardware).** The read-only probe boots with `fastboot boot` and logs over the USB
   CDC-ACM gadget: FDT memory map (6 banks, 43 reservations), PSCI 1.1 with all 8 cores, MIDRs, GIC/TYPER,
   timer, UFS HCI, DWC3, DECON. `xnu_ram` is in `board.json`; the framebuffer turned out not to exist.
3. **Phase 2.** Port gs201 UFS cold init from the vendor tree (38.4 MHz tables, PRDT layout), then a
   read-only `--udump` compared against Android's view.
4. **Phase 3.** XNU: ADT for gs201 (GIC/timer/8 CPUs), UFS driver check (patch 0080), then the iOS
   root in `userdata`.

Safety: unlocking wipes the phone; use a spare. Everything up to the final `userdata` flash runs via
`fastboot boot`, which writes nothing. Check `fastboot getvar product` (`cheetah`) before every boot.
