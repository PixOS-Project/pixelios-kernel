# Pixel 7 Pro (cheetah) port status

Target: `fastboot boot` the PixOS shim on cheetah, then give XNU the same kind of machine the Pixel 6a
gets. Everything below is *read from source*; no value has been measured on the phone yet.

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

1. **framebuffer base and size** - `board.json` has `fb_base = 0`. No framebuffer node in the DT, so it
   must be measured. Until then a cheetah image must not be booted (the console writes to `FB_BASE`).
2. **live memory map / carve-outs** - the DT is the kernel's view; the shim must print its own before
   `xnu_ram` is set.
3. **UFS cold re-init** - `soc/google/gs201/shim` refuses; the 38.4 MHz tables and sequence are not
   ported (see `soc/google/gs201/docs/gs201-facts.md`).
4. **ACPM/PMIC, WLAN, GPU, touch, keys, userdata size** - not read for gs201. Do not copy bluejay's.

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
2. **Phase 1.** A read-only probe (no framebuffer writes, no gs101 register pokes) booted with
   `fastboot boot` on the phone: prints the live FDT memory map, whether the bootloader left a
   framebuffer (live video node) and the PSCI/SMCCC/MIDR/GIC/timer state. The framebuffer base itself
   must come from the DECON scanout registers, which have not been read for gs201 yet. Then fill
   `fb_base`/`fb_size`/`xnu_ram` and run `tools/pix check cheetah`.
3. **Phase 2.** Port gs201 UFS cold init from the vendor tree (38.4 MHz tables, PRDT layout), then a
   read-only `--udump` compared against Android's view.
4. **Phase 3.** XNU: ADT for gs201 (GIC/timer/8 CPUs), UFS driver check (patch 0080), then the iOS
   root in `userdata`.

Safety: unlocking wipes the phone; use a spare. Everything up to the final `userdata` flash runs via
`fastboot boot`, which writes nothing. Check `fastboot getvar product` (`cheetah`) before every boot.
