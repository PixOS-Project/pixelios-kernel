# Pixel 7 Pro (cheetah) port status

Target: `fastboot boot` the PixOS shim on cheetah, then give XNU the same kind of machine the Pixel 6a
gets.

**State 2026-11-20:** iOS boots on cheetah and the UI works - panel, touch, battery, power and volume
keys (*observed on hardware*, session 2026-11-18 and patches 0179-0183); Bluetooth answers
`HCI_Reset`/`Read_Local_Version` over UART18 (*observed*); Wi-Fi reached the BCM4389 firmware under XNU
on the old branch and now moves onto main's Wi-Fi stack (`docs/ON-MAIN-2026-11-20.md`). The port table
below is the original Phase-0 record; the 2026-11-19/20 topic docs supersede the open items.

**State 2026-11-29:** iOS 16.7 runs as a daily-usable test system: GPU-composited UI (Mesa on the Mali-G710 CSF),
touch, keys, battery, Wi-Fi (boot join, Settings join/switch, status-bar RSSI), Bluetooth (pairing, AirPods connect, no
audio), Safari, a continuous Google -> Apple -> lock-screen boot screen. One command builds the standard image
(`tools/cheetah-standard-image`, `standard/README.md`). Experimental: everything here runs on one author's phone only.
See "Publication review 2026-11-29" at the end for what was reviewed and what is still open.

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

1. ~~**framebuffer base and size**~~ - **answered 2026-11-01: 0xFAC00000** (DPP0 still points there; re-enabling DECON
   window 0 drives the panel, `board.json` notes.fb). The first reading below ("there is none") is superseded: No framebuffer node is handed over, and
   a read-only dump of the whole DECON0 window after handover (0x1c240000 + 0x6000, all 6144 words readable)
   holds no window base and no DRAM address: the bootloader clears its splash windows. (Then: `fb_base` stays 0,
   screen console off, log via USB.)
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

## Publication review 2026-11-29

Before the first push to a public fork, everything on `wip/cheetah-on-main` (kernel) and `wip/cheetah-gpu` (userland) was
reviewed by a model of a different family (DeepSeek V4.1 Flash, read-only), in 9 packages
(`docs/REVIEW-REQUEST-2026-11-29.md`; results `docs/reviews/cheetah-pub-*-r1.md`). **No package has a blocker** (no write
outside userdata, no uncited dangerous register value, no identifier/credential/firmware/Apple binary, no loosened safety
audit, bluejay intact). The user chose (2026-11-29) to fix what needs no phone run now and to record the rest here as known
limitations, to be fixed and tested with the phone later. The history was scrubbed of device identifiers, home-network
addresses and the authors' e-mail addresses before publishing.

### Fixed for publication
- usb F1-F4: gadget patches name their gs201 gate; 0407 records its device evidence; `shim/usbgadget.h` comments.
- wifi W1: the G2L/glue harness literals follow the 14-chunk CLM change; W3/W6 (witness-misc): partial BSSIDs masked.
- witness-misc W1/W2: private LAN addresses masked in docs and history; commits use a GitHub noreply identity.
- boot S4, bt-power-input N3/S1 (claims), ufs N2, wifi W5: stale "unreviewed / no framebuffer / not run / host-tested /
  no wlan block" statements corrected in patch headers, `board.json`, `gs201-facts.md` and the topic docs.
- userland F3/F5: `tools/mesa-csf/libsweetgl.dylib` and Mesa build dirs ignored; stale "not reviewed" notes dropped.

### Known limitations (open, need code changes and a phone run)
- **Power/clocks (boot S1).** The standard image requests five DVFS levels through ACPM before XNU (`DVFS201_REQ`,
  `shim/dvfs201.c`); values are the DT maxima (cited), there is no thermal driver under XNU.
- **Watchdog (boot S5).** `shim/ramlog.c` pets CL0 on every log line in WDT_ARMED images: a loop that keeps logging never
  resets. Only cycle images use WDT_ARMED.
- **Audit coverage (boot S2/S3, display D5, gpu G4, bt-power-input S2).** The gs201 shim writers (`disp.c`, `gpufw.c`,
  `gpul2.c`, `btuart.h`, the battery/touch I2C/SPI writers) are guarded by in-code allowlists and host tests, not by
  `tools/test-bluejay-boot.py`; several shim host tests run for gs101 only; `audit_gs201.py` checks the gs201 Wi-Fi call site
  by removing it after asserting its form. `disp.c` restates DECON/DSIM bases instead of using `soc.json`.
- **UFS (ufs S1-S4).** `ufsroot=` can name another partition and `ufsrw=1` would then write inside it (the standard command
  line uses neither: `rd=ufsroot0` mounts userdata); `ufs_recover()` resets controller and device but does not re-apply the
  PHY tables; two vendor row types (UniPro adapt length, embedded CDR wait) are skipped; the SYSREG 0x710 shareability write
  is cited for gs101 only.
- **Display (display D1-D4).** 0445 (brightness over DSIM0, `sweetbacklight=2`) has **never run**: its INTSRC clear is a
  guess, it has no gs201 gate, no lock and checks DSIM liveness only once; fix D1-D3 before the first run, which needs the
  user's OK. 0444 (`sweetbacklight=1`) stalls backboardd ~5 s per frame: keep it off. `disp.c` writes the DECON trigger as a
  boot-time constant instead of read-modify-write.
- **GPU (gpu G1-G3, G7).** Review-1's M1/S1 are fixed; open: LOCKADDR is not value-checked, `AS_STATR` bit 0 is uncited, a
  failed map is left half-mapped, a `clientClose` with stuck waiters can block up to ~8 x 12 s. The G3D S2MPU is disabled,
  so a bad PTE lets the GPU reach any DRAM.
- **Wi-Fi (wifi W2/W4/W6/W7).** `sweetwlanflow` is not bounded against the ring depth; 0441 treats any reason-8 disassoc
  while joining as our own; the L25 witness prints the phone's own MAC; `swg_dp_flow_assume` is a static in a header.
- **Battery / keys / waits (bt-power-input S3-S6).** 0416 reports 100 %/full when it has no sample; 0415's SRAM write
  allowlist is the whole window; one ACPM timeout disables the power key until reboot; `hsi2c.h`/`btuart.h` waits are
  time-bounded only. The host tests of 0412/0415/0416 exist only on an unpublished older branch.
- **Witnesses (witness-misc W3-W5).** 0431 dereferences a possibly exiting thread (`sweetcpuplace=1` only); 0436 stops
  counting after a mediaserverd restart; 0438 can print raw XPC strings (`sweetipcldump`).
- **Userland (userland F1, F2, F4).** `build-ios-root-rootless.sh`'s "last repair pass changed nothing" check is always true;
  cheetah root tweaks (datamigrator/driverkitd removal, `com.pixos.*` jobs) also apply to bluejay roots; `sweet_drm_csf.c`
  keys stand-in fds by number only (a recycled fd can import a stale surface).
- **USB log.** The gadget log sometimes stops for good during the Wi-Fi bring-up burst; the system keeps running.
- **Secrets in images.** A standard image built with Wi-Fi carries the network's passphrase (from the gitignored `.env`) in
  `shim/out/*.img`: never share an image.

