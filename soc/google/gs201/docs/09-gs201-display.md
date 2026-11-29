# gs201 display: the panel's pipe is still up after the bootloader (cheetah)

Status: **the shim console renders on the Pixel 7 Pro panel** (observed on
hardware 2026-11-01, build `img-disp2`, log `/tmp` capture `disp2.log`, photo of
the phone showing the red test screen with the boot log in white text).

Nothing about the panel, DSIM or DPHY is reprogrammed here. The bootloader leaves
the DSI link, both PHY windows and the DECON's DSC encoder configured; the only
thing it tears down is the DECON **window** (and the frame trigger is left
masked). Re-enabling window 0 with DPP0 as its channel makes the pipe push frames
again, and the DECON's read channel still points at the bootloader's splash
buffer, which becomes our framebuffer.

## What is measured after handover (2026-11-01, `XNU_UFS=1 DISP_PROBE=1`)

The survey prints every nonzero word of the blocks below. The values that matter:

| block | register | value | meaning |
|---|---|---|---|
| DECON0 main `0x1C240000` | `GLOBAL_CON` (+0x020) | `0x00000133` | command mode (bit 8), DECON enabled (bits 0,1), run status (bit 4) |
| | `TRIG_CON` (+0x030) | `0x00003070` | HW trigger **masked** (bit 4), TE source DDI0, edge/active bits 12,13 set |
| | `HW_TE_CNT` (+0x038) | `0x06330633` | TE is arriving (two counter halves equal) |
| | `BLD_BG_IMG_SIZE_PRI` (+0x220) | `0x0C3005A0` | background 1440x3120 |
| | `DATA_PATH_CON_0` (+0x200) | `0x000000B1` | compressed output path selected |
| | `OF_SIZE_0/1/2` (+0x290/294/298) | `0x0C3000F0`, `0xF0`, `0x003400F0` | out-FIFO 1440x3120, compressed slice 52x240 |
| DECON sub `0x1C260000` | `DSC_CONTROL_0/1` (+0x00/04) | `0x0000000E`, `0x00000222` | DSC encoder enabled, dual-slice/programmed |
| | `DSC_PPS00_03`..`PPS84_87` (+0x020..0x074) | `0x11000089`, `0x30800C30`, `0x02D00034`, ... | PPS in the encoder: same table as the panel's, with the encoder-side fields (per-encoder width `0x2D0` = 720 = 1440/2, initial decode delay) derived |
| DSIMIF `0x1C268000` | `DSIMIF_TE_TIMEOUT_CON` (+0x004, each +0x100) | `0x00000032` | TE timeout set by the bootloader |
| DPP0 `0x1C0B0000` | `RCD_IN_CTRL_0` (+0x008) | `0xFF400000` | read channel armed, no block mode |
| | `RCD_SRC_WIDTH` (+0x010), `RCD_IMG_SIZE` (+0x018) | `0x0C3005A0` | 1440x3120 source |
| | `RCD_BASEADDR_P0` (+0x040) | **`0xFAC00000`** | the splash framebuffer - our fb_base, read not guessed |
| DSIM0 `0x1C2C0000` | 30 words, incl. `0x0C30` (3120) at +0x30, `0x1E0` (480) at +0x38 | | DSI link live, DSC-compressed line length |
| DPHY `0x1C2E0100`, `0x1C2E0000` | 60 + 58 words | | both PHY windows programmed |
| SYSREG_DISP `0x1C220000` | +0x1008 | `1` | DPU_MIPI_PHY_CON: PHY power on |

The panel is **samsung,s6e3hc4** (`/sys/bus/mipi-dsi/devices/1c2c0000.drmdsim.0/driver`
on the running Android), which is the DT's `panel@3` node
(`device/google/cheetah/hardware/kernel-devicetree.dts`). Its driver
(`panel-samsung-s6e3hc4.c`, branch `android-gs-pantah-5.10-android15`) is what the
encoder PPS above matches: 1440x3120, 2 encoders, slice height 52, 8 bpc.

## What the shim writes (and nothing else)

`soc/google/gs201/shim/disp.c`, offsets from `samsung/cal_9845/regs-decon.h`
(`WIN_OFFSET(id)`, `DECON_CON_WIN(id)`), values from
`decon_reg_9845.c` `decon_reg_set_window_control()` / `decon_reg_set_win_bnd_function()`:

| register | value | why |
|---|---|---|
| `WIN_SECURE_CON(0)` | `1` | `TZPC_FLAG_WIN_NONSECURE` |
| `WIN_FUNC_CON_0(0)` | `0x00FF0D02` | plane alpha 0xFF, `PD_FUNC_USER_DEFINED` (0xD), alpha mult source = AF |
| `WIN_FUNC_CON_1(0)` | `0x06000600` | `BND_COEF_PLANE_ALPHA0` for the colour and alpha terms, zero for the background |
| `WIN_START_POSITION(0)` | `0` | window at (0,0) |
| `WIN_END_POSITION(0)` | `0x0C2F059F` | (1439,3119) |
| `WIN_START_TIME_CON(0)` | `0` | |
| `DECON_CON_WIN(0)` | `0x01` | `WIN_CHMAP(0)` (DPP0's id is the DPP channel number: `exynos_drm_decon.c`, `win_info.ch = dpp->id`) + `WIN_EN_F` |
| `SHD_REG_UP_REQ` (+0x050) | `0x80100000` | latch: `SHD_REG_UP_REQ_GLOBAL | SHD_REG_UP_REQ_CMP` |
| `TRIG_CON` (+0x030) | `0x3071` | unmask the DECON HW trigger and enable it (reads back `0x3061`: the IP clears the mask bit itself) |

After that each panel TE pushes a frame, so every later console write appears
within one frame (16.7 ms at 60 Hz). The console paints into `0xFAC00000`
(`fb_base`, stride 5760, a8r8g8b8) and the pipe carries it out.

`board.json` therefore gains `fb_base = 0xFAC00000` (measured from the DPP
register, not copied from bluejay) and the display is part of the normal boot, not
an experiment. `DISP_PROBE=1` additionally prints the survey above; `DISP_TRY=1`
runs the window enable without taking the console to the panel (kept for
regression checks).

## Why writing `0xFAC00000` is safe here

It is System RAM inside the DT's first memory bank (`0x80000000` + 2 GiB,
`memory@80000000`), it is not inside any reserved-memory node (the nearest are
`abl@f8800000`, `ramoops_mem@fd3ff000`), and it is far below XNU's window
(`xnu_ram = 0x880000000`, `board.json`). The frame is 1440*3120*4 = 0x1124A00
bytes, i.e. `0xFAC00000..0xFBE4A00`, inside the same bank.

## XNU's own console follows (observed on hardware 2026-11-01)

The same framebuffer carries the kernel console: `tools/mkadt.py` emits a
`/sweet-fbcon` node from `board.json`'s `fb_base`/`fb_width`/`fb_height`/`fb_stride`,
and XNU's `fbcon_probe()` (patch 0003, `pexpert/arm/pe_serial.c`) maps that region
and registers the framebuffer as a serial device. In the run with the regenerated
ADT the kernel logged `SWEET EARLY 17: fbcon config read; mapping` and
`SWEET EARLY 18: fbcon mapping returned`, and the boot text appeared on the panel
after the jump. Before that (ADT without the node, `fb_base = 0`) the screen froze
on the shim's last frame - that is the symptom to look for when the node is missing.

## Limits of this step

- The refresh rate and the panel's own init stay the bootloader's. We do not send
  a single DSI packet: brightness (DCS), LP/self-refresh modes and the 120 Hz
  LTPO switch are not ours yet.
- The DECON DSC encoder keeps the bootloader's PPS. If the panel or the ABL changes
  its compression parameters, the picture would be garbage: re-read `DSC_PPS*`
  before trusting a new bootloader.
- iOS userland needs `IOMobileFramebuffer` (sweet's `SweetFramebuffer.cpp`), not
  just a console. That driver currently assumes a raw RAM framebuffer scanned out
  by the panel, which is what we now have, but it also needs the DECON window to
  stay enabled while XNU runs - it does, because nothing in XNU touches DECON.
