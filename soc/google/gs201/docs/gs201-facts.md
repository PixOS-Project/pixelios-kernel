# gs201 (Google Tensor G2): what is known, and how

Every number in `soc/google/gs201/soc.json` is **read from source**, not measured on a phone. The two
sources are:

- **D** = `device/google/cheetah/hardware/kernel-devicetree.dts`, the device tree the Pixel 7 Pro's
  bootloader hands to the kernel (extracted from the phone; line numbers below refer to that file),
  plus `device/google/cheetah/hardware/iomem.txt` from the same boot.
- **V** = `LINEAGEOS/android_kernel_google_gs201`, branch `lineage-21` (a public mirror of Google's
  `android-gs-*` gs201 tree).

If a value is not in this table it is not in `soc.json`. Nothing here has been executed on cheetah.

## SoC constants

| Key | Value | Source | Status |
|---|---|---|---|
| `gicd_base` / `gicd_size` | `0x10400000` / `0x10000` | D `interrupt-controller@10400000` (l. 18825) | read from source |
| `gicr_base` / `gicr_size` | `0x10440000` / `0x100000` | D same node | read from source |
| `gicr_stride` | `0x20000` | derived: 8 CPUs x 0x20000 = the 0x100000 GICR window | derived, unmeasured |
| `timer_freq` | `24576000` | D `/timer clock-frequency = <0x1770000>` (l. 6176) | read from source |
| `vtimer_intid` | `27` | derived: the `arm,armv8-timer` node lists PPIs 13, 14, 11, 10; virtual = PPI 11 = 16 + 11 | derived |
| `uart_base` | `0x10a00000` | D bootargs `earlycon=exynos4210,mmio32,0x10A00000`; `iomem.txt` 0x10a00000-0x10a000ff | read from source |
| `watchdog_bases` | `0x10060000`, `0x10070000` | `iomem.txt` l. 2-3 (`watchdog_cl0`, `watchdog_cl1`) | read from source |
| `decon_base` | `0x1c240000` | D `drmdecon@1C240000` (decon id 0, l. 11380) | read from source |
| `psci_system_reset` | `0x84000009` | PSCI 1.x SYSTEM_RESET; the CPU nodes use `enable-method = "psci"` (D, V `gs201-cpu.dtsi`) | read from source |
| `boot_header_version` | `4` | carried over from gs101 (Android boot image v4) | **guess** until a shim image boots |

## CPUs

D `/cpus/cpu@0,100,...,700` and V `arch/arm64/boot/dts/google/gs201-cpu.dtsi` agree:

- cluster 0: `cpu0..cpu3`, reg `0x0000..0x0300`, capacity 250, dyn-power 89
- cluster 1: `cpu4..cpu5`, reg `0x0400..0x0500`, capacity 927, dyn-power 513
- cluster 2: `cpu6..cpu7`, reg `0x0600..0x0700`, capacity 1024, dyn-power 757

The DT only says `arm,armv8`; the 4x Cortex-A55 / 2x Cortex-A78 / 2x Cortex-X1 attribution is Google's
Tensor G2 platform spec, not a DT fact. It feeds ADT CPU nodes only, never a register write.

## UFS: the reason gs101's code must not be copied

The UFS register layout is the same as gs101 (D `ufs@14700000`, l. 5243):

```
HCI 0x14700000 +0x200   vendor 0x14701100 +0x200   UniPro 0x14780000 +0xa000
protector 0x14600000 +0x100   PHY PMA 0x14704000 +0x3000   CPORT 0x14708000 +0x804
```

Two things differ and both change what gets written:

1. **Reference clock 38.4 MHz, not 26 MHz.** V `drivers/scsi/ufs/gs201/ufs-cal.h`:
   `USE_UFS_REFCLK = USE_38_4_MHZ`. The gs101 PHY tables in `soc/google/gs101/shim/ufsphy_tables.h`
   were generated for gs101's clock; the PCS/PMA calibration rows differ (V
   `drivers/scsi/ufs/gs201/ufs-cal-if.c`, e.g. `0x2808=0x2`, extra `0x0A4=0x22` and `0x0F0=0x14`).
2. **PRDT granularity.** V `drivers/scsi/ufs/ufs-exynos.c` sets
   `UFSHCD_QUIRK_PRDT_BYTE_GRAN` and clears it when the DT node has `fixed-prdt-req_list-ocs`. D's
   UFS node has that property (l. 5264), so cheetah uses the standard DWORD PRDT layout:
   `ufs_prdt_byte_gran = 0` (gs101 has no such property and uses the byte layout).

`shim/ufsinit.c` and `shim/ufsdiag.c` in this directory therefore write and read **nothing** yet; they
log a refusal. The next step is to extract the 38.4 MHz tables and the sequence from V
(`ufs-cal-if.c`: `init_cfg`, `post_init_cfg`, `calib_of_pwm`, `calib_of_hs_rate_a/b`), put them in a
generated `ufsphy_tables.h` with the generator and a research note, and get the result reviewed.

## USB

D `/usb@11210000/dwc3` `reg = <0 0x11210000 0x10000>` (l. 7234); `iomem.txt` maps
0x11210000-0x1121ffff. The event-buffer window is D's no-map `abl@f8800000`
`reg = <0 0xf8800000 0x1000000>` (l. 17624). That the DWC3 GEVNTADR lies inside it is observed on
bluejay, not here.

## Deliberately missing (do not copy from gs101)

- **ACPM / PMIC.** D's `acpm_ipc` is at 0x18210000 (mbox) + 0x18500000 (SRAM, 0x48000), channel 0x0c,
  `initdata-base = 0xa000`, `fvmap_addr = 0x31000` (l. 6180-6189). gs101's `acpm` block in `soc.json`
  (0x17610000 / 0x2039000, channel 2, S2MPG10) is a different chip and must not be reused. gs201's
  PMIC (S2MPG12/13) rails have not been read.
- **WLAN.** gs201's PCIe/PMU/pinctrl words differ (e.g. `iomem.txt` lists a PCIe controller at
  0x11920000 that has no gs101 counterpart). No `wlan` block.
- **GPU.** V `gs201-gpu.dtsi` exists; no addresses have been read or pinned here.
- **Touch / keys.** V `gs201-cheetah-touch.dtsi` exists; the GPIO banks are not gs101's.

## What a cheetah image does today

`soc/google/gs201/shim` refuses UFS, and `tools/pix build cheetah` can produce an image, but
`device/google/cheetah/board.json` has `fb_base = 0` (the splash framebuffer is unmeasured). **Do not
boot such an image**: the shared console would write to physical address 0. Phase 1 of the port is a
UART/pstore-only probe that measures the framebuffer and the live memory map first.
