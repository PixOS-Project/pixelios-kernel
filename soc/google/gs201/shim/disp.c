/*
 * disp.c - gs201 display path (Pixel 7 Pro, cheetah): survey and bring-up.
 *
 * Measured starting point (device/google/cheetah/docs/SESSION-2026-10-30.md):
 * the bootloader tears its splash pipe down (DECON windows cleared) but leaves
 * DSIM0, both DPHY windows and - measured 2026-11-01 - the DECON's DSC encoder,
 * the DPP0 read channel and the DECON background/out-FIFO sizes programmed. The
 * panel (samsung,s6e3hc4 on DSIM0, read from the running device's
 * /sys/bus/mipi-dsi/devices/1c2c0000.drmdsim.0/driver) holds its last frame in
 * its own memory. So a console on the panel needs DECON + its DSC encoder driven
 * against the DSIM/panel state the bootloader left behind - and the one thing
 * missing is the DECON window that feeds DPP0 into the pipe.
 *
 * Register offsets are the vendor's, not mainline's: samsung/cal_9845/regs-decon.h,
 * samsung/cal_9845/regs-dpp.h and samsung/cal_9845/regs-dsim.h from
 * kernel/google-modules/display, branch android-gs-pantah-5.10-android15
 * (soc/google/gs201/docs/09-gs201-display.md cites file and line for each).
 * The survey is read-only apart from one shadow register it saves and restores,
 * so every printed line is evidence from hardware.
 */
#include <stdint.h>
#include <stddef.h>
#include "shim_assert.h"
#include "console.h"
#include "usbprobe.h"		/* try_read32: fault-guarded MMIO */

/* Fault-guarded 32-bit MMIO write (shim.c). Declared here because usbprobe.h
 * only carries the read half; every write below is reported, never assumed. */
int try_write32(uintptr_t address, uint32_t value);

/* Vendor block map, samsung/cal_9855/regs-decon.h: [ DISP BASE ADDRESS ]. */
#define DECON0_MAIN	0x1C240000UL	/* +0x1000 per DECON id: 0,1,2 */
#define DECON_WIN	0x1C250000UL	/* +0x1000 per window */
#define DECON_SUB	0x1C260000UL	/* DSC encoders */
#define DSIMIF0		0x1C268000UL	/* DSIMIF_OFFSET(0) = 0x8000 in DECON_SUB */
#define DECON0_WINCON	0x1C270000UL	/* +0x1000 per window */
#define CMU_DISP	0x1C200000UL
#define SYSREG_DISP	0x1C220000UL
#define DPP0_DMA	0x1C0B0000UL	/* drmdpp@1C0B0000, dpp,id = 0 (device DT) */
#define DPP_COMMON	0x1C0D0000UL
#define DSIM0		0x1C2C0000UL	/* drmdsim@1C2C0000, "dsi" window 0x300 */
#define DPHY_DSIM0	0x1C2E0100UL	/* "dphy" window 0x700 */
#define DPHY_DSIM_SYS	0x1C2E0000UL	/* "dphy-extra" window 0x100 */

/* DECON_MAIN (regs-decon.h). */
#define GLOBAL_CON		0x0020
#define GLOBAL_CON_OPERATION_MODE_CMD	(1 << 8)
#define GLOBAL_CON_DECON_EN		(1 << 1)
#define GLOBAL_CON_DECON_EN_F		(1 << 0)
#define GLOBAL_CON_RUN_STATUS		(1 << 4)
#define TRIG_CON		0x0030
#define TRIG_CON_HW_TRIG_EN		(1 << 0)
#define TRIG_CON_SW_TRIG_EN		(1 << 8)
#define TRIG_CON_HW_TRIG_MASK_DECON	(1 << 4)
#define SHD_REG_UP_REQ		0x0050
#define SHD_REG_UP_REQ_GLOBAL		(1u << 31)
#define SHD_REG_UP_REQ_CMP		(1u << 20)
#define BLD_BG_IMG_SIZE_PRI	0x0220	/* RW shadow register: the write probe */
#define RCD_BASEADDR_P0		0x0040

/* DECON_WIN (regs-decon.h: WIN_OFFSET(id) = 0x1000 * id). */
#define WIN_SECURE_CON(w)	(DECON_WIN + 0x1000 * (w) + 0x00)
#define WIN_FUNC_CON_0(w)	(DECON_WIN + 0x1000 * (w) + 0x04)
#define WIN_FUNC_CON_1(w)	(DECON_WIN + 0x1000 * (w) + 0x08)
#define WIN_START_POSITION(w)	(DECON_WIN + 0x1000 * (w) + 0x0C)
#define WIN_END_POSITION(w)	(DECON_WIN + 0x1000 * (w) + 0x10)
#define WIN_START_TIME_CON(w)	(DECON_WIN + 0x1000 * (w) + 0x1C)

#define WIN_ALPHA1_F(v)		(((v) & 0xFF) << 24)
#define WIN_ALPHA0_F(v)		(((v) & 0xFF) << 16)
#define WIN_FUNC_F(v)		(((v) & 0xF) << 8)
#define WIN_ALPHA_MULT_SRC_SEL_F(v) ((v) & 0x3)
#define WIN_FG_ALPHA_D_SEL_F(v)	(((v) & 0xF) << 24)
#define WIN_BG_ALPHA_D_SEL_F(v)	(((v) & 0xF) << 16)
#define WIN_FG_ALPHA_A_SEL_F(v)	(((v) & 0xF) << 8)
#define WIN_BG_ALPHA_A_SEL_F(v)	(((v) & 0xF) << 0)
#define WIN_STRPTR_Y_F(v)	(((v) & 0x3FFF) << 16)
#define WIN_STRPTR_X_F(v)	(((v) & 0x3FFF) << 0)
#define WIN_ENDPTR_Y_F(v)	(((v) & 0x3FFF) << 16)
#define WIN_ENDPTR_X_F(v)	(((v) & 0x3FFF) << 0)

/* Values from the same header. */
#define WIN_SECURE_CON_NONSECURE 1	/* TZPC_FLAG_WIN_NONSECURE */
#define PD_FUNC_USER_DEFINED	0xD	/* decon_cal.h enum decon_win_func */
#define BND_COEF_ZERO		0x0
#define BND_COEF_PLANE_ALPHA0	0x6	/* decon_reg_9845.c enum decon_win_alpha_coef */
#define ALPHA_MULT_SRC_SEL_AF	2	/* enum decon_win_alpha_src_sel */

/* DECON_WINCON (regs-decon.h: DECON_CON_WIN(id) = 0x1000 * id). */
#define DECON_CON_WIN(w)	(DECON0_WINCON + 0x1000 * (w))
#define WIN_CHMAP_F(ch)		(((ch) & 0x7) << 4)
#define WIN_EN_F		(1 << 0)

/* The framebuffer the bootloader's DPP0 read channel still points at
 * (DPP0 + RCD_BASEADDR_P0, read as 0xFAC00000 on hardware 2026-11-01). Writing
 * it is safe: it is System RAM in the low bank that neither XNU's window
 * (board.json xnu_ram, 0x880000000+) nor the shim image covers. */
#define FB_ADDR			0xFAC00000UL

/* Surveyed blocks. Index order is the print order; no pointer table, so the
 * object keeps zero ABS64 relocations (build.sh rejects them). */
static const uintptr_t region_base[] = {
	DECON0_MAIN, DECON0_MAIN + 0x1000, DECON0_MAIN + 0x2000,
	DECON_WIN, DECON_SUB, DSIMIF0, DECON0_WINCON,
	DPP0_DMA, DPP_COMMON, SYSREG_DISP, CMU_DISP,
	DSIM0, DPHY_DSIM0, DPHY_DSIM_SYS,
};
static const uint32_t region_size[] = {
	0x1000, 0x1000, 0x1000,
	0x3000, 0x3000, 0x1000, 0x3000,
	0x1000, 0x1000, 0x2000, 0x2000,
	0x400, 0x700, 0x100,
};
#define NREGION (sizeof region_base / sizeof region_base[0])

/* Nonzero words of one region, one line per word. Faulting reads are counted
 * and reported once per region so a gated block cannot flood the log. */
static void survey_region(uintptr_t base, uint32_t size)
{
	SHIM_ASSERT(size != 0u);
	SHIM_ASSERT((base & 3u) == 0u);
	uint32_t faults = 0;
	uint32_t words = size / 4;

	for (uint32_t i = 0; i < words; i++) {
		uint32_t v;

		if (!try_read32(base + i * 4, &v)) {
			faults++;
			continue;
		}
		if (v)
			con_hex2("DISP", "base+", (uint32_t)base + i * 4, "val=", v);
	}
	if (faults)
		con_hex2("DISP faulted", "base=", (uint32_t)base, "words=", faults);
}

/* Does the DECON block accept writes, i.e. is its IP clock running? The
 * background-size register is a plain shadow register; the saved value is
 * restored before the caller can trigger anything. */
static void survey_write_probe(void)
{
	/* style-allow: assert values come from the captured DT */
	uint32_t before = 0, back = 0, after = 0;
	uintptr_t addr = DECON0_MAIN + BLD_BG_IMG_SIZE_PRI;

	if (!try_read32(addr, &before)) {
		con_str("DISP write probe", "read faulted");
		return;
	}
	if (!try_write32(addr, 0x0AAA0555u)) {
		con_str("DISP write probe", "write faulted");
		return;
	}
	(void)try_read32(addr, &back);
	(void)try_write32(addr, before);
	(void)try_read32(addr, &after);
	con_hex2("DISP write probe", "before=", before, "wrote=", back);
	con_hex2("DISP write probe", "restored=", after, "ok=", back == 0x0AAA0555u);
}

/* Decode the handful of bits that say whether the pipe is still powered. */
static void survey_state(void)
{
	/* style-allow: assert report only, prints the surveyed state */
	uint32_t gcon = 0, trig = 0;

	(void)try_read32(DECON0_MAIN + GLOBAL_CON, &gcon);
	(void)try_read32(DECON0_MAIN + TRIG_CON, &trig);
	con_hex2("DISP GLOBAL_CON", "cmd_mode=", !!(gcon & GLOBAL_CON_OPERATION_MODE_CMD),
		 "en=", !!(gcon & (GLOBAL_CON_DECON_EN | GLOBAL_CON_DECON_EN_F)));
	con_hex2("DISP GLOBAL_CON", "run=", !!(gcon & GLOBAL_CON_RUN_STATUS), "raw=", gcon);
	con_hex2("DISP TRIG_CON", "hw=", !!(trig & TRIG_CON_HW_TRIG_EN),
		 "sw=", !!(trig & TRIG_CON_SW_TRIG_EN));
	con_hex2("DISP TRIG_CON", "mask_decon=", !!(trig & TRIG_CON_HW_TRIG_MASK_DECON),
		 "raw=", trig);
}

void gs201_disp_survey(void)
{
	/* style-allow: assert read-only survey, register list is constant */
	con_str("DISP", "gs201 display survey: nonzero words, base+offset");

	for (uint32_t i = 0; i < NREGION; i++)
		survey_region(region_base[i], region_size[i]);

	survey_state();
	survey_write_probe();
	con_str("DISP", "survey done");
}

/*
 * Window 0 of DECON0 <- DPP0, opaque, full panel, then unmask the HW trigger so
 * every panel TE pushes a frame. Offsets: regs-decon.h WIN_OFFSET(id) /
 * DECON_CON_WIN(id) (0x1000 per window); values from decon_reg_9845.c
 * decon_reg_set_window_control() and decon_reg_set_win_bnd_function(). The DPP
 * channel is DPP0's id: exynos_drm_decon.c puts "win_info.ch = dpp->id".
 */
static uint32_t window0_enable(void)
{
	/* style-allow: assert display window step, values are table data */
	const uint32_t h = FB_H > 0 ? (FB_H - 1) : 0;
	const uint32_t wmax = FB_W > 0 ? (FB_W - 1) : 0;
	static struct { uintptr_t addr; uint32_t val; } const seq[] = {
		{ WIN_SECURE_CON(0), WIN_SECURE_CON_NONSECURE },
		{ WIN_FUNC_CON_0(0), WIN_ALPHA1_F(0) | WIN_ALPHA0_F(0xFF) |
		    WIN_FUNC_F(PD_FUNC_USER_DEFINED) | WIN_ALPHA_MULT_SRC_SEL_F(ALPHA_MULT_SRC_SEL_AF) },
		{ WIN_FUNC_CON_1(0), WIN_FG_ALPHA_D_SEL_F(BND_COEF_PLANE_ALPHA0) |
		    WIN_BG_ALPHA_D_SEL_F(BND_COEF_ZERO) |
		    WIN_FG_ALPHA_A_SEL_F(BND_COEF_PLANE_ALPHA0) |
		    WIN_BG_ALPHA_A_SEL_F(BND_COEF_ZERO) },
		{ WIN_START_POSITION(0), WIN_STRPTR_Y_F(0) | WIN_STRPTR_X_F(0) },
		{ WIN_END_POSITION(0), 0 },	/* patched with the panel size below */
		{ WIN_START_TIME_CON(0), 0 },
		{ DECON_CON_WIN(0), WIN_CHMAP_F(0) | WIN_EN_F },
	};
	uint32_t failed = 0;
	uint32_t endpos = WIN_ENDPTR_Y_F(h) | WIN_ENDPTR_X_F(wmax);

	for (uint32_t i = 0; i < sizeof seq / sizeof seq[0]; i++) {
		uint32_t want = seq[i].addr == WIN_END_POSITION(0) ? endpos : seq[i].val;
		uint32_t rb = 0;

		if (!try_write32(seq[i].addr, want) ||
		    !try_read32(seq[i].addr, &rb) || rb != want) {
			failed++;
			con_hex2("DISP window0 write", "addr=", (uint32_t)seq[i].addr, "want=", want);
			con_hex2("DISP window0 write", "read back=", rb, "failed=", failed);
		}
	}
	return failed;
}

/*
 * Arm the panel pipe for the console. The bootloader clears its DECON window, so
 * nothing scans our RAM out until window 0 is enabled again; its read channel
 * still points at the splash buffer (board.json fb_base), which is the buffer the
 * console then paints. Refuses (and touches nothing) when that address is not
 * what the register says, so a different bootloader cannot make the console
 * paint into somebody else's memory.
 */
int32_t gs201_disp_enable(void)
{
	/* style-allow: assert linear display enable, refusals logged */
	uint32_t dpp_base = 0, trig = 0;
	uint32_t failed;

	if (!try_read32(DPP0_DMA + RCD_BASEADDR_P0, &dpp_base)) {
		con_str("DISP", "DPP0 read fault; panel console stays off");
		return 0;
	}
	if (dpp_base != FB_ADDR) {
		con_hex2("DISP", "DPP0 src=", dpp_base, "expected=", FB_ADDR);
		con_str("DISP", "unexpected framebuffer; panel console stays off");
		return 0;
	}

	failed = window0_enable();
	(void)try_write32(DECON0_MAIN + SHD_REG_UP_REQ,
	    SHD_REG_UP_REQ_GLOBAL | SHD_REG_UP_REQ_CMP);
	(void)try_write32(DECON0_MAIN + TRIG_CON,
	    (0x3070u & ~TRIG_CON_HW_TRIG_MASK_DECON) | TRIG_CON_HW_TRIG_EN);
	(void)try_read32(DECON0_MAIN + TRIG_CON, &trig);
	con_hex2("DISP window0", "failed_writes=", failed, "fb=", dpp_base);
	con_hex2("DISP TRIG_CON", "after=", trig, "hw=", !!(trig & TRIG_CON_HW_TRIG_EN));
	return failed == 0 && (trig & TRIG_CON_HW_TRIG_EN);
}
