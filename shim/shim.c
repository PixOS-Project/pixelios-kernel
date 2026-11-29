/*
 * Milestone 2: one boot answers the questions that decide the XNU port.
 *   - CPU feature registers (16K granule, GIC sysreg interface)
 *   - PSCI/SMCCC version and which PSCI calls the Qualcomm TZ offers
 *   - SMP: PSCI CPU_ON for the 7 secondaries, each reports its MPIDR
 *   - GICv3 Group 1 IRQ from the virtual timer (INTID 19 on Qualcomm)
 * Any unexpected exception paints a blue panic screen.
 */
#include <stdint.h>
#include "console.h"
#include "mmu.h"
#include "loader.h"
#include "fdt.h"
#include "pstore.h"
#include "shim_assert.h"
#include "pr3run.h"
#include "ufs.h"
#include "ufsinit.h"
#include "usbprobe.h"
#include "wlanprobe.h"
#include "wlanrails.h"
#include "pmicsrc.h"
#include "wlanen.h"
#include "wlansmc.h"
#include "wlanlink.h"
#include "gpuprobe.h"
#include "gpupower.h"
#include "gpuclk.h"
#include "gpurails.h"
#include "gpul2.h"
#include "gpufw.h"
#include "gpurailon.h"
#include "gpus2mpu.h"
#include "acpm.h"
#include "gpujob.h"
#include "touchprobe.h"
#ifdef EL2_TRAP
#include "el2.h"
#endif
#ifdef BOOT_XNU
#include "loader.h"
#endif
#include "ramlog.h"
#ifdef USB_GADGET
#include "usbgadget.h"
#include "usbpool.h"
#ifdef UDUMP
#if !defined(USB_GADGET)
#error "--udump requires the USB gadget (build.sh forces --usb-gadget)"
#endif
#include "udump.h"
#endif
#endif

#if defined(TOUCH_DVFS)
/* The CPU DVFS result (L-28): owned here, not in touchprobe.o (the audit allows no
 * writable static state there); loader.c reads it. */
#ifdef TOUCH_DVFS_WRITE
struct touch_dvfs_res touch_dvfs_res_g;
#define DVFS_RES (&touch_dvfs_res_g)
#else
#define DVFS_RES ((struct touch_dvfs_res *)0)
#endif
static struct touch_dvfs_res *dvfs_res_fresh(void)
{
#ifdef TOUCH_DVFS_WRITE
	touch_dvfs_res_init(&touch_dvfs_res_g);
	SHIM_ASSERT(touch_dvfs_res_g.rc == 4u);
	SHIM_ASSERT(touch_dvfs_res_g.on == 0u);
#endif
	return DVFS_RES;
}
#endif

#ifdef PMIC_SRC
/* .bss: empty until pmic_src() ran; loader.c appends it to the XNU command line */
char pmic_src_tok[PMIC_SRC_TOK_MAX];
#endif

#define IMEM_RESTART_REASON	0x146aa65cUL	/* qcom,msm-imem restart_reason@65c */
#define RESTART_BOOTLOADER	0x77665500U
#define PSHOLD			0x0c264000UL

#define GICR_TYPER		0x08
#define GICR_WAKER		0x14
#define GICR_SGI		0x10000
#define GICR_IGROUPR0		(GICR_SGI + 0x080)
#define GICR_ISENABLER0		(GICR_SGI + 0x100)
#define GICR_ICENABLER0		(GICR_SGI + 0x180)
#define GICR_IPRIORITYR		(GICR_SGI + 0x400)
#define GICR_ISPENDR0		(GICR_SGI + 0x200)
#define GICR_ISACTIVER0		(GICR_SGI + 0x300)
#define GICR_ICFGR1		(GICR_SGI + 0xc04)
#define PTIMER_INTID		18	/* DT: <GIC_PPI 2 ...> */
#define SGI_INTID		1

#define PSCI_VERSION		0x84000000UL
#define PSCI_CPU_SUSPEND	0xc4000001UL
#define PSCI_CPU_OFF		0x84000002UL
#define PSCI_CPU_ON		0xc4000003UL
#define PSCI_MIGRATE_INFO_TYPE	0x84000006UL
#define PSCI_FEATURES		0x8400000aUL
#define PSCI_SYSTEM_SUSPEND	0xc400000eUL
#define PSCI_SYSTEM_RESET2	0xc4000012UL
#define SMCCC_VERSION		0x80000000UL

#define rsr(r) ({ uint64_t _v; __asm__ volatile("mrs %0, " r : "=r"(_v)); _v; })
#define wsr(r, v) __asm__ volatile("msr " r ", %0" : : "r"((uint64_t)(v)))
#define isb() __asm__ volatile("isb" ::: "memory")

static inline uint32_t rd32(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline uint64_t rd64(uintptr_t a) { return *(volatile uint64_t *)a; }
static inline void wr32(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline void wr8(uintptr_t a, uint8_t v) { *(volatile uint8_t *)a = v; }

extern char secondary_entry[];
#if SOC_GS201
/* soc/google/gs201/shim/disp.c (built only where the SoC has one) */
extern void gs201_disp_survey(void);
extern int gs201_disp_enable(void);
#endif
/* The probe sections (watchdog, FDT, PSCI/CPU report, pstore, USB) are built for
 * the Pixel SoCs this port targets. Anything gs101-specific inside them is
 * guarded by its own SOC_GS101 block (DECON re-arm, PMU CPU prep, reset chain);
 * other SoCs keep the legacy loader/UFS path in shim_main(). */
#define SHIM_PROBE (SOC_GS101 || SOC_GS201)
#if SHIM_PROBE
static const uint64_t board_mpidrs[NR_CPUS] = {
	BOARD_MPIDR_0, BOARD_MPIDR_1, BOARD_MPIDR_2, BOARD_MPIDR_3,
	BOARD_MPIDR_4, BOARD_MPIDR_5, BOARD_MPIDR_6, BOARD_MPIDR_7,
};
#endif

static const char *stage;	/* set at runtime: no absolute pointers in data */
volatile uint64_t probe_entry_el;
static volatile uint32_t probe_guard, probe_fault;
#if SHIM_PROBE
static volatile uintptr_t probe_fault_address;
#endif
static volatile uint64_t sec_mpidr[NR_CPUS];
static volatile uint64_t sec_probe[4];	/* CPU1 redistributor write test */
static volatile uint32_t irq_count, irq_other, irq_last;
static volatile int irq_src;
static volatile uint64_t cpu_report[NR_CPUS][7];
static uint64_t now(void);


static void delay_ms(unsigned ms);
static uintptr_t find_gicr(void);

/* ICC_SGI1R_EL1 value targeting the calling core only. */
static uint64_t sgi_self(uint32_t id)
{
	/* style-allow: assert returns the affinity value for an id from MPIDR */
	uint64_t m = rsr("mpidr_el1");
	return ((m >> 16) & 0xff) << 32 |	/* Aff2 */
	       ((m >> 8) & 0xff) << 16 |	/* Aff1 */
	       (uint64_t)id << 24 |
	       (1U << (m & 0xf));		/* target list: Aff0 */
}

static uint64_t smc(uint64_t fn, uint64_t a1, uint64_t a2, uint64_t a3)
{
	register uint64_t x0 __asm__("x0") = fn;
	register uint64_t x1 __asm__("x1") = a1;
	register uint64_t x2 __asm__("x2") = a2;
	register uint64_t x3 __asm__("x3") = a3;
	__asm__ volatile("smc #0"
			 : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
			 :
			 : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
			   "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	return x0;
}

/*
 * Fault-guarded MMIO read, shared with usbprobe.c (declared in
 * usbprobe.h): sets probe_guard around the load so a data abort or
 * SError from a gated clock/power domain lands in exc_handler's
 * probe_guard skip and the caller prints "unreadable" instead of
 * panicking. The skip is compiled for the probe SoCs (gs101 and gs201);
 * callers on other boards get an unguarded read.
 */
int32_t try_read32(uintptr_t address, uint32_t *value)
{
	/* style-allow: assert fault-guarded accessor: a bad address returns 0, never stops */
	probe_fault = 0;
	probe_guard = 1;
	uint32_t v = rd32(address);
	__asm__ volatile("dsb sy\n\tmsr daifclr, #4\n\tisb\n\tmsr daifset, #4" ::: "memory");
	probe_guard = 0;
	if (!probe_fault)
		*value = v;
	return !probe_fault;
}

#if SHIM_PROBE
/* Defined for the probe SoCs only; declared (with try_read32) in
 * shim/usbgadget.h, whose only caller is usbgadget.c - linked into the
 * shim only when build.sh runs with --usb-gadget. */
int32_t try_write32(uintptr_t address, uint32_t value)
{
	/* style-allow: assert fault-guarded accessor: a bad address returns 0, never stops */
	probe_fault = 0;
	probe_guard = 1;
	wr32(address, value);
	__asm__ volatile("dsb sy\n\tmsr daifclr, #4\n\tisb\n\tmsr daifset, #4" ::: "memory");
	probe_guard = 0;
	return !probe_fault;
}

struct wdt_state {
	uint32_t wtcon;
	uint32_t wtcnt;
	uint32_t after;
	int read_ok;
	int write_ok;
#if SOC_GS201
	/* measure_watchdog(): read-only, before any write (gs201 only: bluejay keeps main's layout) */
	int meas_ok;
	uint32_t m_wtcon, m_wtdat, m_cnt0, m_cnt1;
	uint64_t m_dt;		/* generic-timer ticks between the two WTCNT reads */
#endif
};

#if SOC_GS201
/* Read-only: WTCON (+0), WTDAT (+4) and WTCNT (+8) twice, 100 ms apart on the generic timer, so the
 * report gives the counter's real rate and the timeout the bootloader armed (WTDAT / rate). Offsets
 * are
 * the s3c2410 layout (torvalds drivers/watchdog/s3c2410_wdt.c, docs/research/05-fact-check.md); a
 * counter that does not count down steadily shows that the layout does not hold on this SoC. */
static void measure_watchdog(uintptr_t base, struct wdt_state *s)
{
	/* style-allow: assert reads the ADT watchdog block, refusals logged */
	s->meas_ok = 0;
	if (!base)
		return;
	uint64_t t0, t1;
	if (!try_read32(base, &s->m_wtcon) || !try_read32(base + 4, &s->m_wtdat))
		return;
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(t0));
	if (!try_read32(base + 8, &s->m_cnt0))
		return;
	wait_ticks(counter_freq() / 10);
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(t1));
	if (!try_read32(base + 8, &s->m_cnt1))
		return;
	s->m_dt = t1 - t0;
	s->meas_ok = 1;
}

static void report_watchdog_measure(const char *label, const struct wdt_state *s)
{
	/* style-allow: assert report only, nothing to check */
	if (!s->meas_ok) {
		con_str(label, "measure: read fault");
		return;
	}
	con_hex2(label, "WTCON=", s->m_wtcon, "WTDAT=", s->m_wtdat);
	con_hex2(label, "WTCNT0=", s->m_cnt0, "WTCNT1=", s->m_cnt1);
	/* WDT ticks per second; seconds from WTDAT reload to reset */
	uint32_t rate = 0, timeout_s = 0;
	if (s->m_cnt0 > s->m_cnt1 && s->m_dt)
		rate = (uint32_t)((uint64_t)(s->m_cnt0 - s->m_cnt1) * counter_freq() / s->m_dt);
	if (rate)
		timeout_s = s->m_wtdat / rate;
	con_hex2(label, "rate/s=", rate, "timeout_s=", timeout_s);
	con_hex2(label, "dt_ticks=", (uint32_t)s->m_dt, "remain_s=", rate ? s->m_cnt1 / rate : 0);
}
#endif	/* SOC_GS201 */

static void disable_bluejay_watchdog(uintptr_t base, struct wdt_state *s)
{
	s->read_ok = 0;
	s->write_ok = 0;
	if (!base)
		return;
	if (try_read32(base, &s->wtcon) && try_read32(base + 8, &s->wtcnt)) {
		s->read_ok = 1;
		uint32_t val = s->wtcon & ~((1U << 5) | (1U << 0)); /* Clear ENABLE (bit 5) & RSTEN (bit 0) */
		if (try_write32(base, val) && try_read32(base, &s->after))
			s->write_ok = 1;
	}
}

static void report_bluejay_watchdog(const char *label, const struct wdt_state *s)
{
	if (!s->read_ok) {
		con_str(label, "WTCON/WTCNT read fault");
		con_hex("WDT FAR", probe_fault_address);
		return;
	}
	con_hex2(label, "WTCON=", s->wtcon, "WTCNT=", s->wtcnt);
	if (!s->write_ok) {
		con_str(label, "WTCON write/read fault");
		con_hex("WDT FAR", probe_fault_address);
		return;
	}
	con_hex2(label, "stopped=", s->after, "disabled=", (s->after >> 5) & 1);
}

/* Bluejay exit: try every reset we know and print each result, so a phone
 * that does not reset stays on screen with the reason (never a silent hang).
 * PSCI SYSTEM_RESET, then SYSTEM_RESET2 (arch warm reset), then a 1-tick WDT
 * reset. ponytail: the WDT path assumes the s3c2410 layout and an unmasked
 * PMU reset source (UNSURE on gs101); it only runs after both PSCI calls
 * returned, i.e. already failed. */
#ifdef REBOOT_BL
/* Reset INTO THE BOOTLOADER without a button press (docs/research/10): ABL reads the volatile PMU register
 * SYSIP_DAT0 (0x17460810) after reset; 0xfc = "reboot bootloader". Only EL3 can write it: the PMU SMC
 * 0x82000504 (x1 = PA, x2 = 1 write, x3 = value) is what ABL itself uses. Then SYSTEM_CONFIGURATION.SWRESET_SYSTEM
 * (0x17463a00 bit 1) through the same SMC. No flash/misc write; ABL clears the register on the next boot.
 * Unverified on hardware until the first run: every step prints its result, and we never reset unless the
 * readback is 0xfc. */
/* SYSIP_DAT0 readback after the arm SMC, for the print only */
static uint32_t rbl_arm_after = 0xdead;
/* set before the SMC: the arm runs at most once, even if the readback faults */
static int rbl_armed;

/* Arm step: the SYSIP_DAT0 write + readback, done while the USB gadget still serves (before
 * usb_gadget_finish) so the result reaches the host log, not only the screen. Nothing resets in
 * between; ABL clears the register on the next boot (docs/research/10). Runs at most once. */
static void bluejay_bootloader_arm(void)
{
	/* style-allow: assert on the stop path (STYLE-C rule 4) */
	const uintptr_t sysip = 0x17460810UL;
	uint32_t before = 0xdead, after = 0xdead, rst = 0xdead;
	if (rbl_armed)
		return;
	rbl_armed = 1;
	try_read32(sysip, &before);
	try_read32(0x17463b44UL, &rst);
	uint64_t r1 = smc(0x82000504UL, sysip, 1, 0xfc);
	try_read32(sysip, &after);
	rbl_arm_after = after;
	con_hex2("REBOOT_BL SYSIP before", "", before, "RST_STAT", rst);
	con_hex2("REBOOT_BL SMC ret", "", (uint32_t)r1, "after", after);
	if (after != 0xfc)
		con_str("REBOOT_BL",
			"arm FAILED: register not 0xfc, the end reset will not go to the bootloader");
}

static void bluejay_reset_bootloader(void)
{
	/* style-allow: assert on the stop path (STYLE-C rule 4) */
	const uintptr_t sysip = 0x17460810UL, swreset = 0x17463a00UL;
	uint32_t now = 0xdead;
	bluejay_bootloader_arm();		/* no-op when the gadget path armed it already */
	try_read32(sysip, &now);
	con_hex2("REBOOT_BL SYSIP at reset", "", now, "armed", rbl_arm_after);
	wait_ticks(counter_freq() * 8);		/* leave the numbers on screen for the camera */
	if (now != 0xfc) {
		con_str("REBOOT_BL", "register not 0xfc: no bootloader reset");
		wait_ticks(counter_freq() * 8);
		return;
	}
	con_hex("REBOOT_BL SWRESET SMC ret", (uint32_t)smc(0x82000504UL, swreset, 1, 2));
	wait_ticks(counter_freq() * 2);
	con_str("REBOOT_BL", "still running: falling back to the reset chain");
}
#endif

static void __attribute__((noreturn)) bluejay_reset_chain(void)
{
	/* style-allow: assert on the stop path (STYLE-C rule 4) */
#ifdef REBOOT_BL
	bluejay_reset_bootloader();
#endif
	con_hex("RESET PSCI SYSTEM_RESET ret", smc(PSCI_SYSTEM_RESET, 0, 0, 0));
	con_hex("RESET PSCI SYSTEM_RESET2 ret", smc(PSCI_SYSTEM_RESET2, 0x80000000UL, 0, 0));
	if (WDT_CL0_BASE) {
		int32_t ok = try_write32(WDT_CL0_BASE + 4, 1) && try_write32(WDT_CL0_BASE + 8, 1) &&
			 try_write32(WDT_CL0_BASE, (3U << 3) | (1U << 5) | 1U);
		con_hex("RESET WDT CL0 armed", ok);
		wait_ticks(counter_freq());
	}
	con_str("RESET", "all resets failed: hold Power+VolDown");
	/* bounded: halt on purpose: all resets failed, wait for the hold-power reset */
	for (;;) __asm__ volatile("wfi");
}

	/* WTCON/WTCNT layout and ENABLE/RSTEN bits: https://github.com/torvalds/linux/blob/master/drivers/watchdog/s3c2410_wdt.c */
/* Linaro reports ABL disables DECON HW trigger: https://patchew.org/linux/20241216-gs101-simplefb-v1-0-8ccad1830281%40linaro.org/ */
/* DECON0 is 0x1c300000 in GS101 DTS; TRIG_CON is 0x30 and HW_TRIG_EN is bit 0: https://android.googlesource.com/kernel/google-modules/display/+/661047c0c1c4939aa81fcc822bb21dc5a484f913/samsung/cal_9845/regs-decon.h */
/* Whole-word command-mode trigger value 0x3061: https://gitlab.com/postmarketOS/pmaports/-/blob/v26.06/device/testing/soc-google-gs101/00-enable-fb.sh */
static void decon_rearm_trigger(void)
{
	/* style-allow: assert one display trigger store, fixed register */
#if SOC_GS101
	const uintptr_t trigger = DECON_BASE + 0x30;
	uint32_t before, after;
	if (!try_read32(trigger, &before)) {
		con_str("DECON", "trigger read fault");
		con_hex("DECON FAR", probe_fault_address);
		return;
	}
	if (!try_write32(trigger, 0x3061) || !try_read32(trigger, &after)) {
		con_str("DECON", "trigger write/read fault");
		con_hex("DECON FAR", probe_fault_address);
		return;
	}
	con_hex2("DECON TRIG", "before=", before, "after=", after);
#else
	/* The three citations above are gs101 sources (DECON0 0x1c300000, cal_9845
	 * register set, the 0x3061 whole-word command). gs201's DECON is a different
	 * block at 0x1c240000 (device/google/cheetah/hardware/kernel-devicetree.dts,
	 * drmdecon@1C240000) and neither its trigger offset nor its command word has
	 * been read from gs201 source, so nothing is written here until it has. */
	con_str("DECON", "trigger re-arm not derived for this SoC; nothing written");
#endif
}

static void report_cpu(uint32_t cpu)
{
	/* style-allow: assert report only: prints the CPU's registers */
	uint64_t midr, mpidr, mmfr0, isar1;
	__asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
	__asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
	__asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(mmfr0));
	__asm__ volatile("mrs %0, id_aa64isar1_el1" : "=r"(isar1));
	con_hex2("CPU MIDR", "id=", cpu, "value=", midr);
	con_hex("MPIDR", mpidr);
	con_hex("MMFR0", mmfr0);
	con_hex("ISAR1", isar1);
	con_hex2("PAC APA/API", "APA=", (isar1 >> 4) & 0xf, "API=", (isar1 >> 8) & 0xf);
	con_hex2("PAC GPA/GPI", "GPA=", (isar1 >> 32) & 0xf, "GPI=", (isar1 >> 36) & 0xf);
	con_hex("CNTFRQ", rsr("cntfrq_el0"));
	con_hex("timer freq used", counter_freq());
}

#if SOC_GS101
static int32_t prepare_bluejay_cpu(uint32_t cpu)
{
	/* style-allow: assert cpu comes from MPIDR, the caller walks the cores */
	uint64_t caller = rsr("mpidr_el1");
	const uintptr_t inform = 0x17460000UL + 0x0860 + ((caller >> 8) & 7) * 4;
	const uintptr_t bid_enable = 0x17470200UL;
	const uintptr_t bid_upend = 0x17470208UL;
	const uintptr_t bid_clear = 0x1747020cUL;
	uint32_t pending = 0;
	/* GS101 SMC args and caller-indexed CPU_INFORM: https://android.googlesource.com/kernel/gs/+/ebc441967af0637888ccb51502855ce76671a726/drivers/soc/samsung/gs101-pmu.c and https://android.googlesource.com/kernel/gs/+/ebc441967af0637888ccb51502855ce76671a726/drivers/soc/samsung/exynos-pmu.c; see docs/research/05-fact-check.md section 5. */
	uint64_t smc_ret = smc(0x82000504UL, inform, 1, 0);
	int32_t ok = (int64_t)smc_ret == 0;
	uint32_t enabled = 0;
	if (ok) ok = try_read32(bid_enable, &enabled);
	if (ok) ok = try_write32(bid_enable, enabled & ~(1U << cpu));
	if (ok) ok = try_read32(bid_upend, &pending);
	if (ok) ok = try_write32(bid_clear, pending & (1U << cpu));
	con_hex("PMU SMC ret", smc_ret);
	con_hex("PMU intr-gen success", ok);
	return ok;
}
#endif	/* SOC_GS101 */

#ifdef USB_GADGET
/* ---- stage-2 USB CDC-ACM log gadget (build flag --usb-gadget, default OFF) ----
 * Runs after the stage-1 probe and before the
 * pager. Fail closed at every step: a refused pool or a failed init
 * touches no register and falls through to the pager. */
#ifndef USB_GADGET_SECONDS
#define USB_GADGET_SECONDS 600u	/* window in which the host may attach */
#endif
extern char _head[], _end[];

static uint64_t usbg_ticks(void)
{
	return now();
}

/* Log streaming state. cursor is an ABSOLUTE ramlog line number
 * (ramlog_total() based), so it survives eviction. Every new host
 * session (ready 0 -> 1) replays the whole retained log first. */
static struct {
	uint32_t cursor;
	int was_ready;
	size_t len, off;
	char buf[4096];
} usbg;

/* Non-zero while the live-log pump still holds unsent console lines. loader.c
 * waits on this (plus the endpoint) before it hands over to a kernel: after the
 * jump nobody calls con_service(), so queued lines would never be sent. */
#if SOC_GS201
int
usbg_log_pending(void)
{
	return usbg.len > usbg.off;
}
#endif

static void usbg_pump(void)
{
	/* style-allow: assert no argument; services whatever the controller queued */
	if (!usbgadget_ready()) {
		usbg.was_ready = 0;
		return;
	}
	uint32_t total = ramlog_total();
	uint32_t first;
	if (!usbg.was_ready) {
		usbg.was_ready = 1;
		usbg.cursor = total - ramlog_lines();	/* new session: replay all */
		usbg.len = usbg.off = 0;
	}
	if (usbg.off < usbg.len) {
		usbg.off += usbgadget_write(usbg.buf + usbg.off, usbg.len - usbg.off);
		return;
	}
	usbg.len = usbg.off = 0;
	if (usbg.cursor == total)
		return;	/* nothing new: skip the (uncached, O(n)) ring scan */
	first = total - ramlog_lines();
	if ((int32_t)(usbg.cursor - first) < 0)
		usbg.cursor = first;	/* those lines were evicted: skip them */
	/* A few lines per call keeps each poll iteration int16_t (ramlog_copy_line scans). */
	for (uint32_t n = 0; n < 8 && (int32_t)(total - usbg.cursor) > 0; n++) {
		char line[RAMLOG_LINE_MAX];
		uint32_t l = ramlog_copy_line(usbg.cursor - first, line, sizeof line);
		if (usbg.len + l + 2 > sizeof usbg.buf)
			break;
		for (uint32_t i = 0; i < l; i++)
			usbg.buf[usbg.len++] = line[i];
		usbg.buf[usbg.len++] = '\r';
		usbg.buf[usbg.len++] = '\n';
		usbg.cursor++;
	}
}

static uint32_t usbg_be32(uintptr_t p)
{
	const volatile uint8_t *b = (const volatile uint8_t *)p;
	return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

static int usbg_on;
static uint64_t usbg_end;

/* Runs from every console line and wait loop once the gadget is up. */
static void usbg_service(void)
{
	if (!usbg_on)
		return;
	usbgadget_poll();
	usbg_pump();
	if (usbgadget_faulted()) {	/* dead for good: stop polling it */
		usbg_on = 0;
		con_service_hook = 0;
	}
}

/* Bring the gadget up EARLY (right after the display/watchdog setup) and hook
 * it into the console, so the host sees every later line live and a hang shows
 * up as "the last line before silence". Fails closed: on any refusal the probe
 * simply continues without USB. */
static void usb_gadget_start(uintptr_t dtb)
{
	/* style-allow: assert dtb is validated by fdt_* first, refusals are logged */
	static struct fdt_memmap mm;	/* ~2 KiB: keep it off the 32 KiB stack */
	struct usbpool_avoid avoid[5];
	uint32_t lo, hi;
	uint64_t pool = 0, initrd_lo = 0, initrd_hi = 0;
	const char *why = "";

	con_str("SECTION", "USB gadget (live log)");
	if (!fdt_collect_memmap(dtb, &mm)) {
		con_str("USB gadget", "memmap failed: skipped");
		return;
	}
	if (!try_read32(USBPROBE_DWC3_BASE + USBPROBE_GEVNTADRLO_OFF, &lo) ||
	    !try_read32(USBPROBE_DWC3_BASE + USBPROBE_GEVNTADRHI_OFF, &hi)) {
		con_str("USB gadget", "GEVNTADR unreadable: skipped");
		return;
	}
	int32_t have_lo = fdt_chosen_u64(dtb, "linux,initrd-start", &initrd_lo);
	int32_t have_hi = fdt_chosen_u64(dtb, "linux,initrd-end", &initrd_hi);
	if (have_lo != have_hi) {	/* half-present initrd: cannot be avoided */
		con_str("USB gadget refused", "initrd range incomplete");
		return;
	}
	avoid[0].lo = (uint64_t)(uintptr_t)_head;
	avoid[0].hi = (uint64_t)(uintptr_t)_end;
	avoid[0].what = "pool overlaps the shim image";
	avoid[1].lo = dtb;
	avoid[1].hi = dtb + usbg_be32(dtb + 4);
	avoid[1].what = "pool overlaps the FDT";
	avoid[2].lo = initrd_lo;
	avoid[2].hi = initrd_hi;
	avoid[2].what = "pool overlaps the initrd";
	avoid[3].lo = pstore_zone_addr();
	avoid[3].hi = avoid[3].lo + pstore_zone_size();
	avoid[3].what = "pool overlaps the pstore zone";
	avoid[4].lo = FB_BASE;
	avoid[4].hi = (uint64_t)FB_BASE + FB_SIZE;
	avoid[4].what = "pool overlaps the framebuffer";
#ifdef USB_DMA_HI_BASE
	con_hex("USBDMA hi base", USB_DMA_HI_BASE);
	if (usbpool_choose_hi(&mm, USB_DMA_HI_BASE, USBG_POOL_MIN, avoid, 5, &pool, &why)) {
#else
	if (usbpool_choose(&mm, (uint64_t)hi << 32 | lo, USBG_POOL_MIN, "abl",
			   avoid, 5, &pool, &why)) {
#endif
		con_str("USB gadget refused", why);
		return;
	}
	con_hex("USB gadget pool", pool);
	static struct usbgadget_hooks hooks;
	hooks.ticks = usbg_ticks;
	hooks.ticks_freq = counter_freq();
	if (usbgadget_init((uintptr_t)pool, USBG_POOL_MIN, &hooks)) {
		con_str("USB gadget", "init failed: pager only");
		return;
	}
	con_str("USB gadget", "run tools/usb-log.py capture on the PC");
	usbg_end = now() + counter_freq() * USB_GADGET_SECONDS;
	usbg_on = 1;
	con_service_hook = usbg_service;
}

/* End of the probe: keep serving the host for the rest of the window (at least
 * 8 s so the last lines are delivered), then halt the core before the pager /
 * reset chain. */
static void usb_gadget_finish(void)
{
	if (!usbg_on)
		return;
	uint64_t min_end = now() + counter_freq() * 8;
	uint64_t end = (int64_t)(usbg_end - min_end) > 0 ? usbg_end : min_end;
	while ((int64_t)(end - now()) > 0 && usbg_on)
		wait_ticks(counter_freq() / 1000);	/* polls the gadget via the console hook */
	con_str("USB gadget", usbgadget_faulted() ? "faulted: window ended" : "window over");
	con_service_hook = 0;
	usbg_on = 0;
	usbgadget_stop();
}
#ifdef UDUMP
/* Userdata dump (build flag --udump): stream the first N MiB of
 * the GPT 'userdata' partition as framed records over the gadget, read-
 * only, inside the REMAINING gadget window (udump_run stops at usbg_end
 * and every chunk is bounded by 5 s, so the reset chain is never
 * blocked). Runs after the UFS/GPT match was found (ufs_full_sequence)
 * and after the USB probe, before the window is handed back. */
static int32_t udump_log_pending(void)
{
	/* style-allow: assert report only: prints the log backlog */
	return usbg.off < usbg.len || usbg.cursor != ramlog_total();
}

static void udump_gadget_poll(void)
{
	usbgadget_poll();
	usbg_pump();
}

static void udump_dump(void)
{
	/* style-allow: assert report only: prints the collected log */
	uint64_t first, last;
	if (!ufs_userdata_found(&first, &last)) {
		con_str("UDUMP refused", "userdata not found in GPT");
		return;
	}
	static struct udump_hooks uh;	/* keep the hooks off the 32 KiB stack */
	uh.read = ufs_read_userdata;
	uh.poll = udump_gadget_poll;
	uh.log_pending = udump_log_pending;
	uh.ticks = usbg_ticks;
	uh.ticks_freq = counter_freq();
	int32_t rc = udump_run(&uh, ufs_udump_stage, sizeof ufs_udump_stage,
			   first, last, UDUMP_MIB_BLOCKS, usbg_end);
	con_hex2("UDUMP result", "rc=", (uint32_t)rc, "mib=", UDUMP_MIB);
}
#endif
#endif

#if defined(KEY_PROBE) && SOC_GS201
/* Read-only key survey (gs201). The captured cheetah DT names the volume keys gpio-keys
 * button@2 = gpa8 pin 5 (pinctrl@180E0000) and button@1 = gpa10 pin 1 (pinctrl@180D0000),
 * active low (device/google/cheetah/hardware/kernel-devicetree.dts l. 2715-2735, phandles 0x1e3
 * and 0x1dd resolved at l. 6399 and 12319). The DT does not give each bank's register offset, so
 * this samples the DAT word (+0x4, Exynos bank layout CON +0 / DAT +4, 0x20 per bank; the same
 * layout the gs101 key driver uses, docs/research/16-keys-gs101.md) of the first 16 banks of both
 * controllers and reports which bits change while the user presses one key. Nothing is written
 * except the watchdog keepalive (WTCNT := WTDAT, as loader.c) so a WDT_ARMED build survives. */
#define KP_BANKS 16u
static const uintptr_t kp_ctl[2] = { 0x180E0000UL, 0x180D0000UL };

static void kp_pet(void)
{
	/* style-allow: assert pets the ABL watchdog, fixed register */
#if defined(WDT_ARMED) && defined(WDT_CL0_BASE)
	volatile uint32_t *wdt = (volatile uint32_t *)WDT_CL0_BASE;
	uint32_t con = wdt[0], dat = wdt[1];
	if ((con & (1u << 5)) && dat != 0 && dat != 0xffffffffu)
		wdt[2] = dat;
#endif
}

static void kp_sample(uint32_t v[2][KP_BANKS], uint32_t ok[2])
{
	SHIM_ASSERT(v != NULL);
	SHIM_ASSERT(ok != NULL);
	for (uint32_t c = 0; c < 2; c++) {
		ok[c] = 0;
		for (uint32_t b = 0; b < KP_BANKS; b++) {
			v[c][b] = 0;
			if (try_read32(kp_ctl[c] + b * 0x20u + 4u, &v[c][b]))
				ok[c] |= 1u << b;
		}
	}
}

static void kp_window(const char *what)
{
	/* style-allow: assert pin bank index is compile-time data */
	uint32_t base[2][KP_BANKS], now[2][KP_BANKS], ok[2], ok2[2], chg[2][KP_BANKS];
	kp_sample(base, ok);
	for (uint32_t c = 0; c < 2; c++)
		for (uint32_t b = 0; b < KP_BANKS; b++)
			chg[c][b] = 0;
	con_str("KEYPROBE", what);
	for (uint32_t t = 0; t < 600; t++) {		/* 600 x 20 ms = 12 s */
		kp_sample(now, ok2);
		for (uint32_t c = 0; c < 2; c++)
			for (uint32_t b = 0; b < KP_BANKS; b++)
				if ((ok[c] & ok2[c] & (1u << b)) != 0)
					chg[c][b] |= now[c][b] ^ base[c][b];
		if ((t % 50) == 0)
			kp_pet();
		wait_ticks(counter_freq() / 50);
	}
	uint32_t any = 0;
	for (uint32_t c = 0; c < 2; c++)
		for (uint32_t b = 0; b < KP_BANKS; b++)
			if (chg[c][b]) {
				con_hex2("KEYPROBE changed", "bank_pa=", (uint32_t)(kp_ctl[c] + b * 0x20u),
					"bits=", chg[c][b]);
				con_hex2("KEYPROBE   idle", "bank_pa=", (uint32_t)(kp_ctl[c] + b * 0x20u), "dat=",
					base[c][b]);
				any++;
			}
	if (!any)
		con_str("KEYPROBE", "no bit changed in this window");
}

static void key_probe(void)
{
	/* style-allow: assert linear key probe, table is compile-time data */
	uint32_t v[2][KP_BANKS], ok[2];
	kp_sample(v, ok);
	con_hex2("KEYPROBE readable banks", "180E=", ok[0], "180D=", ok[1]);
	for (uint32_t c = 0; c < 2; c++)
		for (uint32_t b = 0; b < KP_BANKS; b++)
			if (ok[c] & (1u << b)) {
				uint32_t con = 0;
				(void)try_read32(kp_ctl[c] + b * 0x20u, &con);
				con_hex2("KEYPROBE bank", "pa=", (uint32_t)(kp_ctl[c] + b * 0x20u), "con=", con);
			}
	kp_window("idle: do NOT touch any key (12 s)");
	kp_window(">>> PRESS AND RELEASE VOLUME UP several times (12 s) <<<");
	kp_window(">>> PRESS AND RELEASE VOLUME DOWN several times (12 s) <<<");
	con_str("KEYPROBE", "done");
}
#endif

#if defined(PIN_PROBE) && SOC_GS201
/* Read-only survey of the pin banks the touch controller uses (gs201). Captured cheetah DT
 * (device/google/cheetah/hardware/kernel-devicetree.dts): touchscreen@0 on spi@10D10000
 * (synaptics,tcm-spi, l. 16572-16640); ts-irq = gpa7-0 (l. 6504), ts-reset = gpp23-2 (l. 10460),
 * SPI pins gpp20-0..3 function 3 / CS function 1 (l. 10298-10403), ap2aoc-spi-sel = gph1-0
 * (l. 14355). Banks: gpa* in pinctrl@180E0000/@180D0000, gpp20..27 in pinctrl@10C40000,
 * gph0/1 in pinctrl@11840000. Bank offsets are not in the DT, so CON (+0) and DAT (+4) of the
 * first banks of each controller (0x20 apart, the layout measured for the volume keys) are printed,
 * then the DAT words are watched for 10 s for any change (the touch IRQ line). Nothing is written
 * but the watchdog keepalive. A PERIC1/HSI1 block whose clock is off can stall the bus instead of
 * faulting; the armed watchdog then resets the phone, which is itself the answer. */
static const struct { uintptr_t base; unsigned banks; } pp_ctl[] = {
	{ 0x180E0000UL, 8 }, { 0x180D0000UL, 8 }, { 0x10C40000UL, 8 }, { 0x11840000UL, 2 },
};
#define PP_N (sizeof pp_ctl / sizeof pp_ctl[0])

static void pin_probe(void)
{
	/* style-allow: assert linear pin probe, table is compile-time data */
	uint32_t base[PP_N][8], chg[PP_N][8];
	for (uint32_t c = 0; c < PP_N; c++) {
		con_hex("PINPROBE controller", (uint32_t)pp_ctl[c].base);
		for (uint32_t b = 0; b < pp_ctl[c].banks; b++) {
			uintptr_t pa = pp_ctl[c].base + b * 0x20u;
			uint32_t con = 0xdeadbeef, dat = 0xdeadbeef;
			int32_t ok = try_read32(pa, &con) && try_read32(pa + 4u, &dat);
			base[c][b] = dat;
			chg[c][b] = 0;
			con_hex2(ok ? "PINPROBE bank" : "PINPROBE FAULT", "pa=", (uint32_t)pa, "con=", con);
			con_hex2("PINPROBE      ", "pa=", (uint32_t)pa, "dat=", dat);
		}
	}
	for (uint32_t t = 0; t < 500; t++) {		/* 500 x 20 ms = 10 s */
		for (uint32_t c = 0; c < PP_N; c++)
			for (uint32_t b = 0; b < pp_ctl[c].banks; b++) {
				uint32_t dat = 0;
				if (try_read32(pp_ctl[c].base + b * 0x20u + 4u, &dat))
					chg[c][b] |= dat ^ base[c][b];
			}
		if ((t % 50) == 0) {
#if defined(WDT_ARMED) && defined(WDT_CL0_BASE)
			volatile uint32_t *wdt = (volatile uint32_t *)WDT_CL0_BASE;
			uint32_t wcon = wdt[0], wdat = wdt[1];
			if ((wcon & (1u << 5)) && wdat != 0 && wdat != 0xffffffffu)
				wdt[2] = wdat;
#endif
		}
		wait_ticks(counter_freq() / 50);
	}
	for (uint32_t c = 0; c < PP_N; c++)
		for (uint32_t b = 0; b < pp_ctl[c].banks; b++)
			if (chg[c][b])
				con_hex2("PINPROBE changed", "pa=", (uint32_t)(pp_ctl[c].base + b * 0x20u),
					"bits=", chg[c][b]);
	con_str("PINPROBE", "done");
}
#endif

#if defined(ACPM_PROBE) && SOC_GS201
/* READ-ONLY look at the gs201 ACPM IPC area, before anything may ask the APM to read the PMIC.
 * Nothing is written (no SRAM slot, no queue pointer, no doorbell): only try_read32.
 * Addresses, captured cheetah DT (device/google/cheetah/hardware/kernel-devicetree.dts, acpm_ipc
 * l. 6180-6195): mailbox 0x18210000 (size 0x1000), APM SRAM 0x18500000 (size 0x48000),
 * initdata-base 0xA000; s2mpg12mfd acpm-ipc-channel = 2 (l. 11510).
 * Layout, google-modules/soc/gs 057ab18a drivers/soc/google/acpm/fw_header/framework.h:36-82,
 * 125-134
 * (u32 pointers, CONFIG_GS_ACPM_MODULE): acpm_framework.ipc_channels @+0x08, ipc_ap_max @+0x18;
 * struct ipc_channel stride 0x48 as hand-derived for gs101 (docs/research/23, verified there on a
 * dump) = guess on gs201 until this dump is compared. Mailbox INTSR0 = +0x2c (acpm_ipc.h:108).
 * Also the PUD (+8, exynos850 bank layout, guess on gs201) next to CON/DAT of the touch IRQ bank
 * gpa7 (0x180E0020), the reset bank gpp23 (0x10C40060) and gph1 (0x11840020): with PUD = 0
 * (no internal pull, as Linux sets ts-irq: DT l. 6503-6508) a high IRQ line while the IC is held
 * in reset means an external pull-up has power (guess: to the touch VIO rail, LDO25M). */
#define AP_MBOX		0x18210000UL
#define AP_SRAM		0x18500000UL
#define AP_SRAM_SIZE	0x48000u
#define AP_INIT		0xA000u
#define AP_STRIDE	0x48u
#define AP_PMIC_CH	2u

static int32_t ap_rd(uint32_t off, uint32_t *v)
{
	SHIM_ASSERT(v != NULL);
	/* no assert on off: the caller passes SRAM words as offsets too (ap_rd(p, &q)), and an
	 * unaligned/out-of-range one is already refused and counted below, not a code bug */
	*v = 0xdeadbeefu;
	if (off > AP_SRAM_SIZE - 4u || (off & 3u))
		return 0;
	return try_read32(AP_SRAM + off, v);
}

static void acpm_probe(void)
{
	/* style-allow: assert linear ACPM probe, refusals logged */
	uint32_t w[8], v;
	static const uintptr_t pins[] = { 0x180E0020UL, 0x10C40060UL, 0x11840020UL };

	for (uint32_t i = 0; i < sizeof pins / sizeof pins[0]; i++) {
		uint32_t con = 0xdeadbeefu, dat = 0xdeadbeefu, pud = 0xdeadbeefu;
		int32_t ok = try_read32(pins[i], &con) && try_read32(pins[i] + 4u, &dat)
			&& try_read32(pins[i] + 8u, &pud);
		con_hex2(ok ? "ACPMPROBE pin" : "ACPMPROBE pin FAULT", "pa=", (uint32_t)pins[i], "con=",
			con);
		con_hex2("ACPMPROBE pin", "dat=", dat, "pud=", pud);
	}
	v = 0xdeadbeefu;
	con_hex2(try_read32(AP_MBOX + 0x2cu, &v) ? "ACPMPROBE mbox" : "ACPMPROBE mbox FAULT",
		"INTSR0@", (uint32_t)(AP_MBOX + 0x2cu), "=", v);
	for (uint32_t i = 0; i < 8; i++)
		if (!ap_rd(AP_INIT + 4u * i, &w[i])) {
			con_hex2("ACPMPROBE FAULT", "init+", 4u * i, "pa=",
				(uint32_t)(AP_SRAM + AP_INIT + 4u * i));
			con_str("ACPMPROBE", "done (fault)");
			return;
		}
	for (uint32_t i = 0; i < 8; i += 2)
		con_hex2("ACPMPROBE init", "w", w[i], "w+1", w[i + 1]);
	uint32_t tab = w[2], n = w[6];
	con_hex2("ACPMPROBE table", "ipc_channels=", tab, "ipc_ap_max=", n);
	if (n == 0 || n > 32u || tab >= AP_SRAM_SIZE || n * AP_STRIDE > AP_SRAM_SIZE - tab) {
		con_str("ACPMPROBE", "done (table implausible, stop)");
		return;
	}
	for (uint32_t i = 0; i < n; i++) {
		uint32_t id = 0xdeadbeefu, type = 0xdeadbeefu, qlen = 0xdeadbeefu, esz = 0xdeadbeefu;
		uint32_t d = tab + i * AP_STRIDE;
		ap_rd(d, &id);
		ap_rd(d + 0x0cu, &type);
		ap_rd(d + 0x34u, &qlen);
		ap_rd(d + 0x38u, &esz);
		con_hex2("ACPMPROBE ch", "idx=", i, "id=", id);
		con_hex2("ACPMPROBE   ", "type=", type, "qlen=", qlen);
		con_hex2("ACPMPROBE   ", "esz=", esz, "desc@", d);
		if (id != AP_PMIC_CH)
			continue;
		for (uint32_t k = 0; k < 18; k += 2) {
			uint32_t a = 0, b = 0;
			ap_rd(d + 4u * k, &a);
			ap_rd(d + 4u * (k + 1u), &b);
			con_hex2("ACPMPROBE pmic desc", "w", a, "w+1", b);
		}
		/* rx_* (AP->APM) at words 4..6, tx_* (APM->AP) at 10..12: SRAM offsets of the index
		 * words / buffers */
		static const uint32_t ix[] = { 4, 5, 10, 11 };
		for (uint32_t k = 0; k < 4; k++) {
			uint32_t p = 0, q = 0xdeadbeefu;
			ap_rd(d + 4u * ix[k], &p);
			ap_rd(p, &q);
			con_hex2("ACPMPROBE pmic idx", "ptr=", p, "val=", q);
		}
	}
	con_str("ACPMPROBE", "done");
}
#endif

#if defined(ACPM_RAILS_READ) && SOC_GS201
/* Ask the APM to READ the two S2MPG12 touch rail registers (L25M_CTRL 0x44,
	L26M_CTRL 0x45; soc.json gs201 acpm). Goes through
 * shim/acpm.c acpm_pmic_read: describe + validate the channel, refuse unless both queues are empty,
 * then ONE FUNC_READ request per
 * register (writes: one SRAM request slot, the request queue front, the mailbox doorbell; after the
 * reply the reply rear and INTCR0).
 * Nothing is written to the PMIC: acpm.c cannot build an UPDATE in a gs201 image (#error). Decode:
 * s2mpg12-regulator.c:282-285. */
static void acpm_rails_read(void)
{
	/* style-allow: assert reads two rail registers, refusals logged */
	struct acpm_cfg c;
	static const uint32_t regs[2] = { 0x44u, 0x45u };

	acpm_cfg_init(&c);
	for (uint32_t i = 0; i < 2; i++) {
		struct acpm_trace t;
		uint32_t v = 0xdeadbeefu;
		int32_t e;

		acpm_xfer_zero(&t.a);
		acpm_xfer_zero(&t.b);
		t.seq = 1u + i;
		e = acpm_pmic_read(&c, regs[i], &v, &t);
		con_hex2("ACPMREAD reg", "reg=", regs[i], "err=", (uint32_t)e);
		con_hex2("ACPMREAD    ", "why=", t.a.why, "ret=", t.a.ret);
		con_hex2("ACPMREAD    ", "published=", t.a.published, "writes=", t.a.n);
		con_hex2("ACPMREAD    ", "req1=", t.a.req[1], "rep1=", t.a.rep[1]);
		if (e) {
			con_str("ACPMREAD reason", acpm_why(t.a.why));
			con_hex2("ACPMREAD state", "rr/rf=", (t.a.state[0] << 16) | (t.a.state[1] & 0xffffu),
				"sr/sf=", (t.a.state[2] << 16) | (t.a.state[3] & 0xffffu));
			break;		/* no further request after any failure */
		}
		if (i == 0)
			con_hex2("ACPMREAD LDO25M", "value=", v, "mV=",
				(v & 0x80u) ? 700u + 25u * (v & 0x3fu) : 0u);
		else
			con_hex2("ACPMREAD LDO26M", "mode(7:6)=", (v >> 6) & 3u, "mV=",
				1800u + 25u * (v & 0x3fu));
	}
	con_str("ACPMREAD", "done");
}
#endif

#if defined(PWRKEY_READ) && SOC_GS201
/* Power key, step 1 (READ only): poll S2MPG12 PM STATUS1 (soc.json gs201 acpm.pwrkey,
	0x0A bit 0) over ACPM for 30 s and log every
 * change of the register, so a press/release by hand shows which value means pressed. Each poll is
 * one FUNC_READ through
 * acpm.c acpm_pwrkey_read (the transaction the touch-rail reads use, observed working 2026-11-19);
 * nothing is written to the PMIC.
 * Never touches the read-to-clear INT registers. Stops at the first failed read. Source:
 * s2mpg12-regulator.c:184-198. */
static void pwrkey_read(void)
{
	/* style-allow: assert one read of the PMIC status word */
	struct acpm_cfg c;
	struct acpm_trace t;
	uint32_t v = 0, last = 0xffffffffu, n = 0, changes = 0, presses = 0;
	uint64_t f = counter_freq(), t0 = now();

	acpm_cfg_init(&c);
	t.seq = 1;
	con_str("PWRKEY",
		"polling STATUS1 for 30 s: press the power key a few times now (int16_t presses)");
	while (f && now() - t0 < 30u * f) {
		int32_t e;

		acpm_xfer_zero(&t.a);
		acpm_xfer_zero(&t.b);
		e = acpm_pwrkey_read(&c, &v, &t);
		n++;
		if (e) {
			con_hex2("PWRKEY read failed", "err=", (uint32_t)e, "n=", n);
			con_str("PWRKEY reason", acpm_why(t.a.why));
			break;
		}
		if (v != last) {
			con_hex2("PWRKEY status1", "ms=", (uint32_t)((now() - t0) * 1000u / f), "val=", v);
			if (last != 0xffffffffu) {
				changes++;
				if (((v >> ACPM_PWRKEY_BIT) & 1u) && !((last >> ACPM_PWRKEY_BIT) & 1u))
					presses++;
			}
			last = v;
		}
		wait_ticks(f / 50);	/* 20 ms */
	}
	con_hex2("PWRKEY done", "reads=", n, "changes=", changes);
	con_hex2("PWRKEY bit set->", "rises=", presses, "last=", last);
}
#endif

#if defined(TOUCH_PINS) && SOC_GS201
/* Touch steps 2+3 (gs201, WRITES): put the touch pins into the state Linux uses,
	then release the IC's reset and watch ATTN.
 * Bank offsets: google-modules/soc/gs 057ab18a drivers/pinctrl/gs/pinctrl-gs201.c:85-90,130-143
 * (CON +0, DAT +4, PUD +8, DRV +0xC;
 * CONPDN +0x10, PUDPDN +0x14 for gpp/gph); controller bases from the captured cheetah DT. Pin
 * states, same DT:
 * spi0-bus gpp20-0..2 function 3 (l. 10085-10090), ts_spi_cs_active gpp20-3 function 1 = GPIO
 * output, CS active low
 * (l. 10325-10331), ap2aoc-spi-sel gph1-0 driven low = AP (l. 14355-14361; TOUCH-RESEARCH),
 * ts-reset gpp23-2 active low
 * (l. 10460; syna_spi_hw_reset releases it and waits 200 ms). ts-irq gpa7-0 input, active low (l.
 * 6503-6508).
 * The ONLY writes are the five (register, mask) pairs of tp_ok(), each a read-modify-write inside
 * its mask, read back.
 * Nothing is written unless every bank still reads as measured on 2026-11-18/19
 * (logs/cycle-20261118T222012Z.log,
 * logs/cycle-20261119T061342Z.log). The state stays as set; the next reset restores ABL's.
 * Touch-research steps 2 and 3. */
#define TP_GPP20	0x10C40000UL
#define TP_GPP23	0x10C40060UL
#define TP_GPH1		0x11840020UL
#define TP_GPA7		0x180E0020UL

static int32_t tp_ok(uintptr_t pa, uint32_t mask)
{
	SHIM_ASSERT(mask != 0u);
	SHIM_ASSERT((pa & 3u) == 0u);	/* GPIO bank registers are word aligned */
	return (pa == TP_GPP20 + 4u && mask == (1u << 3))	/* CS gpp20-3 level high (inactive) */
	    || (pa == TP_GPP20 && mask == 0xFFFFu)		/* gpp20-0..3 functions 3,3,3,1 */
	    || (pa == TP_GPH1 + 4u && mask == 1u)		/* ap2aoc gph1-0 level low */
	    || (pa == TP_GPH1 && mask == 0xFu)			/* gph1-0 output */
	    /* reset gpp23-2 level: high = released, low = ABL's state (restore) */
	    || (pa == TP_GPP23 + 4u && mask == (1u << 2));
}

static int32_t tp_w(uintptr_t pa, uint32_t mask, uint32_t val)
{
	SHIM_ASSERT(mask != 0u);
	SHIM_ASSERT((val & ~mask) == 0u);	/* a read-modify value outside its mask is a caller bug */
	SHIM_ASSERT((pa & 3u) == 0u);
	uint32_t old = 0xdeadbeefu, back = 0xdeadbeefu, nv;

	if (!tp_ok(pa, mask) || (val & ~mask)) {
		con_hex2("TOUCHPINS REFUSED", "pa=", (uint32_t)pa, "mask=", mask);
		return 0;
	}
	if (!try_read32(pa, &old)) {
		con_hex2("TOUCHPINS read FAULT", "pa=", (uint32_t)pa, "mask=", mask);
		return 0;
	}
	nv = (old & ~mask) | val;
	if (!try_write32(pa, nv) || !try_read32(pa, &back)) {
		con_hex2("TOUCHPINS write FAULT", "pa=", (uint32_t)pa, "new=", nv);
		return 0;
	}
	con_hex2("TOUCHPINS w", "pa=", (uint32_t)pa, "old=", old);
	con_hex2("TOUCHPINS  ", "new=", nv, "back=", back);
	return (back & mask) == val;
}

static void tp_dump(const char *what)
{
	/* style-allow: assert report only, prints the pin banks */
	static const uintptr_t b[4] = { TP_GPP20, TP_GPP23, TP_GPH1, TP_GPA7 };

	con_str("TOUCHPINS dump", what);
	for (uint32_t i = 0; i < 4; i++) {
		uint32_t v[6];
		uint32_t n = i == 3 ? 4u : 6u;
		for (uint32_t k = 0; k < 6; k++) {
			v[k] = 0xdeadbeefu;
			if (k < n)
				try_read32(b[i] + 4u * k, &v[k]);
		}
		con_hex2("TOUCHPINS bank", "pa=", (uint32_t)b[i], "con=", v[0]);
		con_hex2("TOUCHPINS     ", "dat=", v[1], "pud=", v[2]);
		con_hex2("TOUCHPINS     ", "drv=", v[3], "pdn=", (v[4] << 16) | (v[5] & 0xffffu));
	}
}

static void tp_pet(void)
{
	/* style-allow: assert pets the ABL watchdog, fixed register */
#if defined(WDT_ARMED) && defined(WDT_CL0_BASE)
	volatile uint32_t *wdt = (volatile uint32_t *)WDT_CL0_BASE;
	uint32_t wcon = wdt[0], wdat = wdt[1];
	if ((wcon & (1u << 5)) && wdat != 0 && wdat != 0xffffffffu)
		wdt[2] = wdat;
#endif
}

static void touch_pins(void)
{
	/* style-allow: assert linear touch reset/ATTN, refusals logged */
	/* style-allow: func-len one linear touch reset + ATTN sequence (measure, step 2, reset,
	 * 10 s sample, report) whose counters and clock base are shared with its reset restore */
	uint32_t c20 = 0, c23 = 0, d23 = 0, ch1 = 0, dh1 = 0, ca7 = 0, da7 = 0;

	tp_dump("before");
	if (!(try_read32(TP_GPP20, &c20) && try_read32(TP_GPP23, &c23) && try_read32(TP_GPP23 + 4u,
		&d23) &&
	      try_read32(TP_GPH1, &ch1) && try_read32(TP_GPH1 + 4u, &dh1) && try_read32(TP_GPA7,
	      	&ca7) &&
	      try_read32(TP_GPA7 + 4u, &da7))) {
		con_str("TOUCHPINS", "read fault: nothing written");
		return;
	}
	/* expected (measured): gpp20-0..3 input; gpp23-2 output driven low; gph1-0 input reading
	 * low; gpa7-0 input */
	if ((c20 & 0xFFFFu) != 0 || ((c23 >> 8) & 0xFu) != 1u || (d23 & (1u << 2)) || (ch1 & 0xFu) != 0
		|| (dh1 & 1u) ||
	    (ca7 & 0xFu) != 0) {
		con_str("TOUCHPINS", "state differs from the measured one: nothing written");
		return;
	}
	con_hex2("TOUCHPINS attn before", "gpa7dat=", da7, "bit0=", da7 & 1u);
	/* step 2: CS level inactive before the pin becomes an output, then the functions; ap2aoc low
	 * before it becomes an output */
	if (!tp_w(TP_GPP20 + 4u, 1u << 3, 1u << 3) || !tp_w(TP_GPP20, 0xFFFFu, 0x1333u) ||
	    !tp_w(TP_GPH1 + 4u, 1u, 0u) || !tp_w(TP_GPH1, 0xFu, 1u)) {
		con_str("TOUCHPINS", "step 2 failed: reset NOT released");
		tp_dump("after step 2 failure");
		return;
	}
	tp_dump("after step 2");
	/* 20 ms more in reset (syna_spi_hw_reset reset_active_ms) */
	wait_ticks(counter_freq() / 50);
	/* step 3: release reset, then sample ATTN: 1 ms steps for 300 ms, then 10 ms steps up to 10
	 * s */
	uint64_t f = counter_freq(), t0;
	/* DAT of an output reads the pad: the first run (logs/cycle-20261119T075048Z.log) read 0
	 * right after writing 1, so the level is watched for 100 ms (an RC on the reset line would
	 * rise within that, guess). If it never reads high, something holds the line low: put the
	 * reset back to low (ABL's state) at once rather than drive against it, and stop. */
	tp_w(TP_GPP23 + 4u, 1u << 2, 1u << 2);
	t0 = now();
	uint32_t hi_ms = 0xffffffffu, rs = 0, rsamples = 0;
	uint64_t ms = 0;
	for (ms = 0; ms < 100u; ms = (now() - t0) * 1000u / f) {
		uint32_t d = 0;
		if (try_read32(TP_GPP23 + 4u, &d)) {
			rsamples++;
			if ((d & (1u << 2)) && hi_ms == 0xffffffffu)
				hi_ms = (uint32_t)ms;
			rs = d;
		}
		wait_ticks(f / 1000u);
	}
	con_hex2("TOUCHPINS reset", "first_high_ms=", hi_ms, "samples=", rsamples);
	con_hex2("TOUCHPINS reset", "last_dat=", rs, "bit2=", (rs >> 2) & 1u);
	if (hi_ms == 0xffffffffu) {
		tp_w(TP_GPP23 + 4u, 1u << 2, 0u);
		con_str("TOUCHPINS", "reset line never read high: put back to low, stop");
		tp_dump("after reset restore");
		con_str("TOUCHPINS", "done (reset held low)");
		return;
	}
	uint32_t prev = 1, edges = 0, lows = 0, samples = 0, first_low_ms = 0xffffffffu, last_ms = 0;
	ms = 0;
	for (; ms < 10000u; ms = (now() - t0) * 1000u / f) {
		uint32_t d = 0xffffffffu;
		if (try_read32(TP_GPA7 + 4u, &d)) {
			uint32_t b = d & 1u;
			samples++;
			if (!b) {
				lows++;
				if (first_low_ms == 0xffffffffu)
					first_low_ms = (uint32_t)ms;
			}
			if (b != prev) {
				edges++;
				if (edges <= 8)
					con_hex2("TOUCHPINS attn edge", "ms=", (uint32_t)ms, "level=", b);
			}
			prev = b;
		}
		if ((uint32_t)ms / 1000u != last_ms / 1000u)
			tp_pet();
		last_ms = (uint32_t)ms;
		wait_ticks(ms < 300u ? f / 1000u : f / 100u);
	}
	con_hex2("TOUCHPINS attn", "samples=", samples, "lows=", lows);
	con_hex2("TOUCHPINS attn", "edges=", edges, "first_low_ms=", first_low_ms);
	con_hex2("TOUCHPINS attn", "final=", prev, "reset_rel=", 1);
	tp_dump("end");
	con_str("TOUCHPINS", "done");
}
#endif

#if defined(SPI_STATE) && SOC_GS201
/* Touch step 4a, READ-ONLY: clock and controller state of the touch SPI (spi@10D10000 = USI0 of
 * PERIC1) as ABL leaves it. Clock chain, google-modules/soc/gs 057ab18a
 * drivers/soc/google/cal-if/gs201: CMU_PERIC1 0x10C00000 (cmucal-sfr.c:46);
 * PLL_CON0_MUX_CLKCMU_PERIC1_USI0_USI_USER +0x620 (bit 4 sel: 0 OSCCLK_PERIC1 26 MHz, 1
 * CLKCMU_PERIC1_IP; bit 16 busy; sfr.c:595,5744-5745, node.c:1163-1166,3580), PLL_CON1 +0x624;
 * DIV_CLK_PERIC1_USI0_USI +0x1808 (bits 3:0; sfr.c:980,6687); gates USI0 IPCLK +0x2030, PCLK
 * +0x2034, RSTNSYNC +0x2084 (CG_VAL 21, MANUAL 20, AUTO 28; sfr.c:2745-2752,11954-11977);
 * QCH_CON_USI0_USI_QCH +0x3038 (sfr.c:4066). USI mode: syscon 0x10C21000 + samsung,usi-offset 0
 * (captured DT l. 5367-5371, 16572-16586). SPI registers (s3c64xx, shim/touchprobe.h) are read
 * only when the PCLK gate is on or under automatic gating (a clock-stopped block can stall the
 * bus); TX/RX data (+0x18/+0x1C) are never read (a read pops the FIFO). */
#define SS_CMU	0x10C00000UL
#define SS_SPI	0x10D10000UL
#define SS_USIM	0x10C21000UL

static void spi_state(void)
{
	/* style-allow: assert report only, prints the SPI words */
	static const uint32_t cmu[] = { 0x620, 0x624, 0x1808, 0x2030, 0x2034, 0x2084, 0x3038 };
	uint32_t v, pclk = 0;

	for (uint32_t i = 0; i < sizeof cmu / sizeof cmu[0]; i++) {
		v = 0xdeadbeefu;
		con_hex2(try_read32(SS_CMU + cmu[i], &v) ? "SPISTATE cmu" : "SPISTATE cmu FAULT", "off=",
			cmu[i], "val=", v);
		if (cmu[i] == 0x2034)
			pclk = v;
	}
	v = 0xdeadbeefu;
	con_hex2(try_read32(SS_USIM, &v) ? "SPISTATE usi" : "SPISTATE usi FAULT", "mode@",
		(uint32_t)SS_USIM, "=", v);
	if (!(pclk & ((1u << 21) | (1u << 28))) || pclk == 0xdeadbeefu) {
		con_str("SPISTATE", "PCLK gate off and not automatic: SPI registers not read");
		con_str("SPISTATE", "done");
		return;
	}
	static const uint32_t spi[] = { 0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x20, 0x24, 0x28, 0x2c,
		0xc0, 0xc4, 0xc8, 0xdc };
	for (uint32_t i = 0; i < sizeof spi / sizeof spi[0]; i++) {
		v = 0xdeadbeefu;
		con_hex2(try_read32(SS_SPI + spi[i], &v) ? "SPISTATE spi" : "SPISTATE spi FAULT", "off=",
			spi[i], "val=", v);
	}
	con_str("SPISTATE", "done");
}
#endif

#if defined(I2C_STATE) && SOC_GS201
/* Battery step 2, READ-ONLY: state of the fuel-gauge / charger bus hsi2c@10D60000 (= USI13 of
 * PERIC1) as ABL leaves it, to learn whether the bus is already set up. Sources,
 * google-modules/soc/gs 057ab18a: controller register map
 * drivers/i2c/busses/i2c-exynos5.c:46-228; USI mode = syscon 0x10C21000 + samsung,usi-offset
 * 0x14 bits 2:0 (4 = I2C, i2c-exynos5.c:225-226,1175-1186; captured DT l. 5366-5370, 5569-5590);
 * CMU_PERIC1 0x10C00000 (cal-if/gs201/cmucal-sfr.c:46): USI13 user mux +0x660, DIV +0x1818,
 * IPCLK gate +0x2050, PCLK gate +0x2054, RSTNSYNC +0x2094, QCH +0x3048 (sfr.c:607,986,
 * 2750,2761-2762,4070); pins hsi2c13-bus = gpp25-0/1 function 2, bank gpp25 at pinctrl@10C40000
 * + 0xA0 (pinctrl-gs201.c:135, captured DT l. 10289-10294, 10411-10419). Controller registers
 * are read only when the PCLK gate is on or automatic; RX_DATA (+0x38, pops the FIFO) and
 * MANUAL_CMD (+0x4C) are never read. Nothing is written. */
#define IS_CMU	0x10C00000UL
#define IS_I2C	0x10D60000UL
#define IS_USIM	0x10C21014UL
#define IS_GPP25 0x10C400A0UL

static void i2c_state(void)
{
	/* style-allow: assert report only, prints the I2C words */
	static const uint32_t cmu[] = { 0x660, 0x664, 0x1818, 0x2050, 0x2054, 0x2094, 0x3048 };
	static const uint32_t pins[] = { 0x0, 0x4, 0x8, 0xC, 0x10, 0x14 };
	uint32_t v, pclk = 0;

	for (uint32_t i = 0; i < sizeof cmu / sizeof cmu[0]; i++) {
		v = 0xdeadbeefu;
		con_hex2(try_read32(IS_CMU + cmu[i], &v) ? "I2CSTATE cmu" : "I2CSTATE cmu FAULT", "off=",
			cmu[i], "val=", v);
		if (cmu[i] == 0x2054)
			pclk = v;
	}
	v = 0xdeadbeefu;
	con_hex2(try_read32(IS_USIM, &v) ? "I2CSTATE usi" : "I2CSTATE usi FAULT", "mode@",
		(uint32_t)IS_USIM, "=", v);
	for (uint32_t i = 0; i < sizeof pins / sizeof pins[0]; i++) {
		v = 0xdeadbeefu;
		con_hex2(try_read32(IS_GPP25 + pins[i], &v) ? "I2CSTATE gpp25" : "I2CSTATE gpp25 FAULT",
			"off=", pins[i], "val=", v);
	}
	if (!(pclk & ((1u << 21) | (1u << 28))) || pclk == 0xdeadbeefu) {
		con_str("I2CSTATE", "PCLK gate off and not automatic: controller registers not read");
		con_str("I2CSTATE", "done");
		return;
	}
	static const uint32_t reg[] = { 0x00, 0x04, 0x08, 0x0C, 0x10, 0x20, 0x24, 0x2C, 0x30, 0x40,
		0x44, 0x48, 0x50, 0x54, 0x58, 0x5C,
					0x60, 0x64, 0x68, 0x6C, 0x70, 0xC4, 0xC8 };
	for (uint32_t i = 0; i < sizeof reg / sizeof reg[0]; i++) {
		v = 0xdeadbeefu;
		con_hex2(try_read32(IS_I2C + reg[i], &v) ? "I2CSTATE i2c" : "I2CSTATE i2c FAULT", "off=",
			reg[i], "val=", v);
	}
	con_str("I2CSTATE", "done");
}
#endif

#if defined(WLBT_STATE) && SOC_GS201
/* Wi-Fi / Bluetooth step 1 (gs201, READ-ONLY): the state ABL leaves on the BCM4389 control lines,
	the BT UART and the Wi-Fi PCIe PHY
 * isolation word, before any write (device/google/cheetah/docs/WIFI-BT-RESEARCH-2026-11-19.md).
 * Addresses: from DTS
 * (device/google/cheetah/hardware/kernel-devicetree.dts) and pinctrl-gs201.c (soc/gs 057ab18a; bank
 * layout CON +0, DAT +4, PUD +8,
 * DRV +C, CONPDN +10, PUDPDN +14, :59-62):
 * gph2 0x14440000 (:148) PERST 0, CLKREQ 1, WLAN_EN 4, DEV_WAKE 5 (pcie@14520000 / wlan node, DTS
 * l.12585-12632)
 *   gpa6  0x180E0000 (:86)   WL HOST_WAKE 1, BT HOST_WAKE 6
 *   gpp16 0x10840200 (:122)  BT_REG_ON 2, BT DEV_WAKE 3 (btbcm node, DTS l.5827-5837)
 *   gpa3  0x180D0060 (:77)   UART18 pins 0..3 (DTS l.7273-7298)
 * USI18 sysreg 0x180204E0 (+usi-offset 4), PMU PCIe PHY isolation 0x18063EC4 (syscon 0x18060000 +
 * pmu-offset 0x3ec4), CMU_HSI2
 *   0x14400800 (TXCO/OSCCLK word, as bluejay's wlanprobe).
 * The UART18 registers come LAST (clock gate not yet resolved: an SError/hang there loses nothing
 * logged before). UERSTAT (0x14,
 * read-to-clear) and URXH (0x24, pops the RX FIFO) are never read. */
static void wlbt_one(const char *tag, uintptr_t base, const uint32_t *offs, uint32_t n)
{
	SHIM_ASSERT(tag != NULL);
	SHIM_ASSERT(offs != NULL);
	SHIM_ASSERT(n != 0u);
	for (uint32_t i = 0; i < n; i++) {
		uint32_t v = 0xdeadbeefu;
		int32_t ok = try_read32(base + offs[i], &v);

		con_hex2(tag, ok ? "off=" : "FAULT off=", offs[i], "val=", v);
	}
}

static void wlbt_state(void)
{
	/* style-allow: assert report only, prints the PCIe1/CMU words */
	static const uint32_t bank[] = { 0x0, 0x4, 0x8, 0xC, 0x10, 0x14 };
	static const uint32_t one[] = { 0x0 };
	static const uint32_t usi[] = { 0x0, 0x4, 0x8 };
	static const uint32_t uart[] = { 0x00, 0x04, 0x08, 0x0C, 0x10, 0x18, 0x28, 0x2C, 0x30, 0x34,
		0x38, 0xC4, 0xC8, 0xCC };

	wlbt_one("WLBT gph2", 0x14440000UL, bank, 6);
	wlbt_one("WLBT gpa6", 0x180E0000UL, bank, 6);
	wlbt_one("WLBT gpp16", 0x10840200UL, bank, 6);
	wlbt_one("WLBT gpa3", 0x180D0060UL, bank, 6);
	wlbt_one("WLBT usi18 sysreg", 0x180204E0UL, usi, 3);
	wlbt_one("WLBT cmu_hsi2 800", 0x14400800UL, one, 1);
	wlbt_one("WLBT pmu 3ec4", 0x18063EC4UL, one, 1);
	/* UART18 clocks = DT <0x74 0x0b> MUX_APM_FUNC and <0x74 0x0e> DOUT_CLK_APM_USI0_UART
	 * (gs201.h:15-20): CMU_APM 0x18000000 (cmucal-sfr.c:22) MUX APM_FUNC 0x1000 (parents
	 * OSCCLK_APM, FUNCSRC, PAD), FUNCSRC 0x1004 (PLL_ALV 787 MHz /2 /4 /16,
	 * cmucal-node.c:145-154, 3557), gate APM_FUNC 0x2084, DIV USI0_UART 0x180c, IPCLK 0x209c,
	 * PCLK 0x20a0, RSTNSYNC 0x20f8, QCH 0x3064 (cmucal-sfr.c:188-190, 642, 1076, 1103-1109,
	 * 2948) */
	{
		static const uint32_t apm[] = { 0x1000, 0x1004, 0x2084, 0x180c, 0x209c, 0x20a0, 0x20f8,
			0x3064 };
		wlbt_one("WLBT cmu_apm", 0x18000000UL, apm, sizeof apm / sizeof apm[0]);
	}
	con_str("WLBT", "uart18 next");
	wlbt_one("WLBT uart18", 0x181B0000UL, uart, sizeof uart / sizeof uart[0]);
	con_str("WLBT", "done");
}
#endif

#if defined(BT_HCI) && SOC_GS201
/* Bluetooth step 2 (gs201, WRITES pins, the USI18 mode,
	UART18 and the BT power GPIOs): power the BCM4389 BT core and ask it
 * "HCI_Reset" + "Read_Local_Version" over UART18 at 115200 8N1 with RTS/CTS, no firmware download.
 * Every write is recorded and
 * restored at the end (BT_REG_ON low first). Facts
 * (device/google/cheetah/docs/WIFI-BT-RESEARCH-2026-11-19.md):
 * state before (observed 2026-11-19, WLBT_STATE): gpa3 CON 0, gpp16 CON 0x33 (pins 2/3 input),
 * USI18 sysreg 0, UART18 in USI reset
 * UART18 clock = MUX_APM_FUNC (DT <0x74 0x0b>) -> DOUT_CLK_APM_USI1_UART (<0x74 0x0e>,
 * gs201.h:15-20): CMU_APM 0x18000000 MUX
 * 0x1000 [1:0] (OSCCLK_APM, FUNCSRC, PAD, OSCCLK_APM; cmucal-node.c:145-150), FUNCSRC 0x1004 [1:0]
 * (ALV/2, /4, /16, /8;
 * :151-156), DIV 0x1814 [6:0] (cmucal-sfr.c:644, :5847), gates IPCLK 0x20ac PCLK 0x20b0 RSTNSYNC
 * 0x2100 (:1104-1111). Rates
 *     cmucal-node.c:3531-3536 (OSCCLK_APM 26 MHz, ALV/2 394, /4 197, /16 50, /8 99 MHz).
 * USI mode: sysreg 0x180204E0 + usi-offset 4, [2:0] := USI_UART_SW_CONF 1 (exynos_tty.c:299-300,
 * :2655-2656; DT l.14660)
 * pins: uart18-bus gpa3-0..3 function 2, pud 0 (DT l.12377-12380); gpa3 = 0x180D0060
 * (pinctrl-gs201.c:77)
 * bt-reg-on gpp16-2 / bt-dev-wake gpp16-3: function 1 (output), pud 0 (DT l.17075-17080,
 * 17206-17211); gpp16 = 0x10840200 (:122)
 * power-up: REG_ON low, 30 ms, REG_ON high, DEV_WAKE high, 10-20 ms (bluetooth/broadcom 07ab6e37
 * nitrous.c:615-646); we wait 200 ms
 *   HCI: btbcm.c:274-332 (v6.12) via shim/btuart.h (host-tested). */
#include "btuart.h"
#define BT_UART	0x181B0000UL
#define BT_CMU	0x18000000UL
#define BT_SYSREG 0x180204E4UL
#define BT_GPA3	0x180D0060UL
#define BT_GPP16 0x10840200UL

static int32_t bt_rd(void *ctx, uint32_t off, uint32_t *v)
{
	SHIM_ASSERT(ctx != NULL);
	SHIM_ASSERT(v != NULL);
	(void)ctx;
	if (off & 3u || off > 0xFCu)
		return 0;
	return try_read32(BT_UART + off, v);
}

static int32_t bt_wr(void *ctx, uint32_t off, uint32_t v)
{
	/* style-allow: assert one store, offset is compile-time data */
	(void)ctx;
	if (!btuart_wr_ok(off))
		return 0;
	return try_write32(BT_UART + off, v);
}

static uint64_t bt_ticks(void *ctx)
{
	/* style-allow: assert reads the counter frequency from ctx */
	(void)ctx;
	return now();
}

static void bt_ms(uint32_t ms)
{
	/* style-allow: assert one bounded delay, ms is a literal */
	wait_ticks(counter_freq() / 1000u * ms);
}

/* read-modify-write of one field, logged; 1 = ok and read back as written */
static int32_t bt_rmw(const char *tag, uintptr_t pa, uint32_t mask, uint32_t val, uint32_t *old)
{
	SHIM_ASSERT(mask != 0u);
	SHIM_ASSERT((val & ~mask) == 0u);
	SHIM_ASSERT(tag != NULL);
	uint32_t v = 0, r = 0;

	if (!try_read32(pa, &v))
		goto bad;
	if (old)
		*old = v;
	if (!try_write32(pa, (v & ~mask) | (val & mask)) || !try_read32(pa, &r))
		goto bad;
	con_hex2(tag, "was=", v, "now=", r);
	return (r & mask) == (val & mask);
bad:
	con_hex2(tag, "FAULT pa=", (uint32_t)pa, "val=", v);
	return 0;
}

static void bt_hci(void)
{
	/* style-allow: assert linear BT UART probe, refusals logged */
	/* style-allow: func-len one linear BT UART probe whose restore: label consumes six saved
	 * pin/clock words; a split would move the restore out of the sequence it restores */
	static const uint32_t osc_or_src[4] = { 26000000u, 0u, 100000000u, 26000000u };
	static const uint32_t src[4] = { 394000000u, 197000000u, 50000000u, 99000000u };
	struct btuart_io io = { NULL, bt_rd, bt_wr, bt_ticks, counter_freq() };
	struct btuart_diag d;
	struct hci_local_version ver = { 0, 0, 0, 0, 0, 0 };
	uint32_t mux = 0, fsrc = 0, div = 0, gi = 0, gp = 0, gr = 0, clk;
	uint32_t old_sys = 0, old_a3con = 0, old_a3pud = 0, old_p16con = 0, old_p16dat = 0,
		old_p16pud = 0;
	int32_t e, powered = 0;
	uint8_t junk[64];

	if (!io.tick_hz) {
		con_str("BTHCI", "no counter: not run");
		return;
	}
	if (!try_read32(BT_CMU + 0x1000, &mux) || !try_read32(BT_CMU + 0x1004, &fsrc)
		|| !try_read32(BT_CMU + 0x1814, &div) ||
	    !try_read32(BT_CMU + 0x20ac, &gi) || !try_read32(BT_CMU + 0x20b0, &gp)
	    	|| !try_read32(BT_CMU + 0x2100, &gr)) {
		con_str("BTHCI", "CMU_APM read fault: not run");
		return;
	}
	con_hex2("BTHCI cmu", "mux=", mux, "funcsrc=", fsrc);
	con_hex2("BTHCI cmu", "div1814=", div, "ipclk=", gi);
	con_hex2("BTHCI cmu", "pclk=", gp, "rstnsync=", gr);
	clk = (mux & 3u) == 1u ? src[fsrc & 3u] : osc_or_src[mux & 3u];
	if ((mux & 3u) == 2u || !(gi & (1u << 21)) || !(gp & (1u << 21))) {
		con_str("BTHCI",
			"UART18 clock source PAD or gates off: not run (no clock writes in this step)");
		return;
	}
	clk /= (div & 0x7fu) + 1u;
	con_hex2("BTHCI", "uart_clk_hz=", clk, "baud=", 115200u);

	/* 1 USI mode, 2 pins, 3 UART */
	if (!bt_rmw("BTHCI usi18 mode", BT_SYSREG, 0x7u, 0x1u, &old_sys) ||
	    !bt_rmw("BTHCI gpa3 pud", BT_GPA3 + 0x8, 0xFFFFu, 0x0000u, &old_a3pud) ||
	    !bt_rmw("BTHCI gpa3 con", BT_GPA3 + 0x0, 0xFFFFu, 0x2222u, &old_a3con)) {
		con_str("BTHCI", "setup write failed");
		goto restore;
	}
	e = btuart_setup(&io, clk, 115200u, 1, &d);
	con_hex2("BTHCI uart setup", "err=", (uint32_t)e, "ucon=", d.ucon);
	con_hex2("BTHCI uart div", "ubrdiv=", d.ubrdiv, "ufracval=", d.ufracval);
	if (e)
		goto restore;

	/* 4 BT power: gpp16-2 REG_ON, gpp16-3 DEV_WAKE outputs, low; 30 ms; REG_ON high; DEV_WAKE
	 * high */
	if (!bt_rmw("BTHCI gpp16 dat low", BT_GPP16 + 0x4, 0xCu, 0x0u, &old_p16dat) ||
	    !bt_rmw("BTHCI gpp16 pud", BT_GPP16 + 0x8, 0xFF00u, 0x0000u, &old_p16pud) ||
	    !bt_rmw("BTHCI gpp16 con", BT_GPP16 + 0x0, 0xFF00u, 0x1100u, &old_p16con)) {
		con_str("BTHCI", "gpio setup failed");
		goto restore;
	}
	powered = 1;
	bt_ms(30);
	if (!bt_rmw("BTHCI REG_ON high", BT_GPP16 + 0x4, 0x4u, 0x4u, NULL) ||
	    !bt_rmw("BTHCI DEV_WAKE high", BT_GPP16 + 0x4, 0x8u, 0x8u, NULL))
		goto restore;
	bt_ms(200);
	{
		uint32_t hw = 0, ms = 0, fs = 0;
		(void)try_read32(0x180E0004UL, &hw);
		(void)bt_rd(NULL, BTUART_UMSTAT, &ms);
		(void)bt_rd(NULL, BTUART_UFSTAT, &fs);
		con_hex2("BTHCI after power", "gpa6dat=", hw, "umstat=", ms);
		con_hex2("BTHCI after power", "ufstat=", fs, "-", 0);
	}
	/* drain whatever arrived on power-up (bounded) */
	for (uint32_t k = 0; k < 4; k++) {
		e = btuart_read(&io, junk, 1, 20000u, &d);
		if (e)
			break;
		con_hex2("BTHCI rx before cmd", "byte=", junk[0], "-", 0);
	}

	/* 5 HCI */
	e = hci_reset(&io, 1000000u, &d);
	con_hex2("BTHCI HCI_Reset", "err=", (uint32_t)e, "evt=", d.evt);
	con_hex2("BTHCI HCI_Reset", "status=", d.status, "ufstat=", d.ufstat);
	if (e) {
		con_hex2("BTHCI HCI_Reset diag", "got=", d.got, "uerstat=", d.uerstat);
		goto restore;
	}
	bt_ms(100);	/* btbcm.c:288 */
	e = hci_read_local_version(&io, &ver, 1000000u, &d);
	con_hex2("BTHCI Read_Local_Version", "err=", (uint32_t)e, "status=", ver.status);
	if (!e) {
		con_hex2("BTHCI version", "hci_ver=", ver.hci_ver, "hci_rev=", ver.hci_rev);
		con_hex2("BTHCI version", "lmp_ver=", ver.lmp_ver, "lmp_subver=", ver.lmp_subver);
		con_hex2("BTHCI version", "manufacturer=", ver.manufacturer, "-", 0);
	}

restore:
	/* BT power off first, then UART, pins and USI mode back to what they were */
	if (powered) {
		(void)bt_rmw("BTHCI restore gpp16 dat", BT_GPP16 + 0x4, 0xCu, old_p16dat & 0xCu, NULL);
		bt_ms(5);
		(void)bt_rmw("BTHCI restore gpp16 con", BT_GPP16 + 0x0, 0xFF00u, old_p16con & 0xFF00u,
			NULL);
		(void)bt_rmw("BTHCI restore gpp16 pud", BT_GPP16 + 0x8, 0xFF00u, old_p16pud & 0xFF00u,
			NULL);
	}
	(void)btuart_teardown(&io);
	/* back into USI reset, as observed before */
	(void)try_write32(BT_UART + BTUART_USI_CON, 1u);
	(void)bt_rmw("BTHCI restore gpa3 con", BT_GPA3 + 0x0, 0xFFFFu, old_a3con & 0xFFFFu, NULL);
	(void)bt_rmw("BTHCI restore gpa3 pud", BT_GPA3 + 0x8, 0xFFFFu, old_a3pud & 0xFFFFu, NULL);
	(void)bt_rmw("BTHCI restore usi18 mode", BT_SYSREG, 0x7u, old_sys & 0x7u, NULL);
	con_str("BTHCI", "done");
}
#endif

#if defined(WLAN_DMA_STATE) && SOC_GS201
/* Wi-Fi DMA path, READ-ONLY (docs/research/44-cheetah-pcie-dma-and-msgbuf.md section 2): with
 * the PCIe1 link held up, read the PCIe SysMMU sysmmu@145C0000 (iommu-whi.h:94-139), the HSI2
 * S2MPU s2mpu_hsi2@145E0000 (kvm_s2mpu.h / s2mpu-regs.h; L1 attr of GB 34..38 = the XNU RAM, VID
 * 0..7), sysreg HSI2 +0x730, and the root port Command (DBI 0x14800000 +0x04) and +0x8E8.
 * Guarded reads only; flush / select / invalidation ranges are never touched. */
static void wlan_dma_state(void)
{
	/* style-allow: assert report only, prints the SysMMU words */
	static const uint32_t mmu[] = { 0x000, 0x004, 0x008, 0x030, 0x034, 0x038, 0x060, 0x070, 0x078,
		0x080, 0x088,
					0x8000, 0x8004, 0x800C, 0x9000, 0x9004, 0x900C };
	static const uint32_t s2[] = { 0x000, 0x004, 0x010, 0x060, 0x064, 0x068, 0x100, 0x104, 0x2000 };
	uint32_t v;

	for (uint32_t i = 0; i < sizeof mmu / sizeof mmu[0]; i++) {
		v = 0xdeadbeefu;
		con_hex2(try_read32(0x145C0000UL + mmu[i], &v) ? "DMA sysmmu" : "DMA sysmmu FAULT", "off=",
			mmu[i], "val=", v);
	}
	for (uint32_t i = 0; i < sizeof s2 / sizeof s2[0]; i++) {
		v = 0xdeadbeefu;
		con_hex2(try_read32(0x145E0000UL + s2[i], &v) ? "DMA s2mpu" : "DMA s2mpu FAULT", "off=",
			s2[i], "val=", v);
	}
	for (uint32_t vid = 0; vid < 8; vid++)
		for (uint32_t gb = 34; gb <= 38; gb++) {
			uint32_t off = 0x4004u + vid * 0x200u + gb * 8u;
			v = 0xdeadbeefu;
			(void)try_read32(0x145E0000UL + off, &v);
			con_hex2("DMA s2mpu l1attr", "vid/gb=", vid << 8 | gb, "val=", v);
		}
	v = 0xdeadbeefu;
	con_hex2(try_read32(0x14420730UL, &v) ? "DMA sysreg" : "DMA sysreg FAULT", "off=", 0x730u,
		"val=", v);
	v = 0xdeadbeefu;
	con_hex2(try_read32(0x14800004UL, &v) ? "DMA rc" : "DMA rc FAULT", "cmd@4=", 0x4u, "val=", v);
	v = 0xdeadbeefu;
	con_hex2(try_read32(0x148008E8UL, &v) ? "DMA rc" : "DMA rc FAULT", "off=", 0x8E8u, "val=", v);
	con_str("DMA", "done");
}
#endif

#if defined(BATT_READ) && SOC_GS201
/* Battery step 3 (gs201, WRITES the HSI2C controller only): register READS from the MAX77759 on
 * hsi2c@10D60000 through shim/hsi2c.h (the exynos5 polled sequence, host-tested). The controller
 * is used in the state ABL leaves (I2C_STATE, observed 2026-11-19) and never initialised or
 * reset; the only byte sent to a device is a register number. Devices and registers (read from
 * source, bms 0dc346205b6b / gs 057ab18a; see device/google/cheetah/docs/BATTERY-2026-11-19.md):
 * PMIC 0x66 reg 0x00 ID (0x3B = MAX77759, max77759.h:30); fuel gauge 0x36 16-bit LSB-first
 * words: DevName 0x21 (0x62xx/0x63xx = M5), Status 0x00, RepCap 0x05 (mAh), RepSOC 0x06 (1/256
 * %), Temp 0x08 (1/256 C), VCell 0x09 (78.125 uV), Current 0x0A (s16, 312.5 uA at 5 mOhm),
 * AvgCurrent 0x0B, TTE 0x11 / TTF 0x20 (5.625 s), FullCapRep 0x35 (mAh), TaskPeriod 0x3C (0x1680
 * = lsb x1); charger 0x69 bytes 0xB4..0xB8 (CHG_INT_OK, CHG_DETAILS_00..03). Never the
 * read-to-clear candidates CHG_INT 0xB0/0xB1. 10 rounds, 2 s apart. */
#include "hsi2c.h"
#define BR_I2C	0x10D60000UL

static int32_t br_rd(void *ctx, uint32_t off, uint32_t *v)
{
	SHIM_ASSERT(ctx != NULL);
	SHIM_ASSERT(v != NULL);
	(void)ctx;
	if (off & 3u || off > 0xFCu)
		return 0;
	return try_read32(BR_I2C + off, v);
}

static int32_t br_wr(void *ctx, uint32_t off, uint32_t v)
{
	/* style-allow: assert one store, offset is compile-time data */
	(void)ctx;
	switch (off) {	/* the controller registers exynos5_i2c_xfer_msg writes, nothing else */
	case HSI2C_TIMEOUT: case HSI2C_TRAILING_CTL: case HSI2C_FIFO_CTL:
	case HSI2C_INT_STATUS: case HSI2C_ADDR: case HSI2C_CTL:
	case HSI2C_INT_ENABLE: case HSI2C_AUTO_CONF: case HSI2C_TX_DATA:
		return try_write32(BR_I2C + off, v);
	default:
		return 0;
	}
}

static uint64_t br_ticks(void *ctx)
{
	/* style-allow: assert reads the counter frequency from ctx */
	(void)ctx;
	return now();
}

static int32_t br_word(const struct hsi2c_io *io, uint32_t reg, uint32_t *w)
{
	SHIM_ASSERT(io != NULL);
	SHIM_ASSERT(w != NULL);
	uint8_t b[2];
	struct hsi2c_diag d;
	int32_t e = hsi2c_read_reg(io, 0x36, reg, b, 2, &d);

	if (e) {
		con_hex2("BATT fg read failed", "reg=", reg, "err=", (uint32_t)e);
		con_hex2("BATT    diag", "int32_t=", d.int_status, "trans=", d.trans_status);
		return 0;
	}
	*w = (uint32_t)b[0] | ((uint32_t)b[1] << 8);
	return 1;
}

static void batt_read(void)
{
	/* style-allow: assert gauge reads over HSI2C, refusals logged */
	struct hsi2c_io io = { NULL, br_rd, br_wr, br_ticks, counter_freq(), 100000u };
	struct hsi2c_diag d;
	uint8_t b[5];
	uint32_t w, id;
	int32_t e;

	if (!io.tick_hz) {
		con_str("BATT", "no counter: not run");
		return;
	}
	e = hsi2c_read_reg(&io, 0x66, 0x00, b, 1, &d);
	con_hex2("BATT pmic 0x66 id", "err=", (uint32_t)e, "id=", e ? 0xffffffffu : b[0]);
	if (e) {
		con_hex2("BATT    diag", "int32_t=", d.int_status, "trans=", d.trans_status);
		con_hex2("BATT    diag", "step=", d.step, "fifo=", d.fifo_status);
		con_str("BATT", "stopped after the first failed transfer");
		return;
	}
	if (!br_word(&io, 0x21, &id))
		return;
	con_hex2("BATT fg devname", "raw=", id, "m5=", ((id >> 8) == 0x62
		|| (id >> 8) == 0x63) ? 1u : 0u);
	if (br_word(&io, 0x3C, &w))
		con_hex2("BATT fg taskperiod", "raw=", w, "lsb_x2=", w == 0x2D00u ? 1u : 0u);
	for (uint32_t round = 0; round < 10; round++) {
		uint32_t st, cap, soc, tmp, vc, cur, acur, full, tte, ttf;

		if (!br_word(&io, 0x00, &st) || !br_word(&io, 0x05, &cap) || !br_word(&io, 0x06, &soc)
			|| !br_word(&io, 0x08, &tmp) ||
		    !br_word(&io, 0x09, &vc) || !br_word(&io, 0x0A, &cur) || !br_word(&io, 0x0B, &acur)
		    	|| !br_word(&io, 0x35, &full) ||
		    !br_word(&io, 0x11, &tte) || !br_word(&io, 0x20, &ttf))
			return;
		e = hsi2c_read_reg(&io, 0x69, 0xB4, b, 5, &d);
		con_hex2("BATT round", "n=", round, "status=", st);
		con_hex2("BATT soc", "pct=", soc >> 8, "repcap_mah=", cap);
		con_hex2("BATT volt", "mv=", (uint32_t)((uint64_t)vc * 78125u / 1000000u), "fullcap_mah=",
			full);
		con_hex2("BATT curr", "raw=", cur, "avg_raw=", acur);
		con_hex2("BATT curr", "ma_abs=",
			(uint32_t)((((cur & 0x8000u) ? 0x10000u - cur : cur) * 3125u) / 10000u),
			 "charging=", (cur & 0x8000u) ? 0u : (cur ? 1u : 0u));
		con_hex2("BATT temp", "c=", (uint32_t)((int32_t)(int16_t)tmp / 256), "raw=", tmp);
		con_hex2("BATT tte/ttf", "tte_min=", tte * 5625u / 60000u, "ttf_min=",
			ttf * 5625u / 60000u);
		if (e)
			con_hex2("BATT chg read failed", "err=", (uint32_t)e, "int32_t=", d.int_status);
		else {
			con_hex2("BATT chg", "int_ok=", b[0], "dtls00=", b[1]);
			con_hex2("BATT chg", "dtls01=", b[2], "dtls02=", b[3]);
			con_hex2("BATT chg", "chg_dtls=", b[2] & 0xfu, "dtls03=", b[4]);
		}
		wait_ticks(io.tick_hz * 2u);
	}
	con_str("BATT", "done");
}
#endif

#if defined(TOUCH_SPI) && SOC_GS201 && defined(TOUCH_PINS) && defined(SPI_STATE)
/* Touch step 4 (gs201, WRITES): clock the touch SPI (USI0 of PERIC1,
	spi@10D10000) from OSCCLK_PERIC1, put the USI into SPI mode,
 * init the s3c64xx engine as Google's driver does, then (a) a self-loopback burst that never
 * selects the chip and (b) a READ of the
 * TouchComm report the IC holds since its reset (TX 0xFF, no command). Runs after touch_pins()
 * (pins + reset released) and
 * spi_state() (read-only dump). Sources, google-modules/soc/gs 057ab18a:
 * - CMU (cal-if/gs201/cmucal-sfr.c:595,980,5744-5745,6687-6688; node.c:1163-1166,3580): USI0 user
 * mux 0x10C00620 bit 4 := 0
 * (OSCCLK_PERIC1 26 MHz), busy bit 16; divider 0x10C01808 [3:0] := 5 -> ipclk 4.33 MHz, SCK = ipclk
 * / 4 (spi-s3c64xx.c:845-847)
 * = 1.08 MHz (touchscreen spi-max-frequency 10 MHz, DT l. 16600). The ABL uses oscclk + divider for
 * its own SPI buses
 *    (docs/research/21 section 1.2); the TOP source rate is unknown here.
 * - USI mode: syscon 0x10C21000 + usi-offset 0 (DT l. 5367-5371, 16584-16586), USI_SW_CONF_MASK 7
 * := USI_SPI_SW_CONF BIT(1)
 * (spi-s3c64xx.c:150-152, 1593-1594); USI_CON (+0xC4) := 0 = USI_RESET released (:141, :143,
 * :1439).
 * - hwinit (:1453-1480): CS_REG := SIG_INACT, INT_EN 0, MODE_CFG 0, PACKET_CNT 0, PENDING_CLR 0x1e
 * then 0, SWAP_CFG 0 (8-bit
 * transfers write SWAP 0 even in swap-mode, :832-835), MODE_CFG := TRAILCNT (0x3ff << 19); flush =
 * SW_RST pulse.
 * CH_CFG 0 = master, CPOL 0, CPHA 0 (synaptics,spi-mode 0). FB_CLK := fb_delay & 3 = 0 (:992; DT
 * samsung,spi-feedback-delay 0).
 * - CS: manual (samsung,spi-chip-select-mode 0): CS GPIO gpp20-3 low, cs-clock-delay 2 us, CS_REG
 * := 0 (:655-677); end reverse.
 * - Loopback: MODE_CFG bit 3 S3C64XX_SPI_MODE_SELF_LOOPBACK (:838-839), with the CS GPIO HIGH (chip
 * not selected).
 * - Read: TX 0xFF (syna_pal_mem_set(buf, 0xff), TOUCH-RESEARCH 1.1); v1 header
 * [A5][code][len_lo][len_hi] (TOUCH-RESEARCH 1.3).
 * Every write goes through ts_w() (address allowlist; CMU/USI-mode writes may change only their
 * field). Polls are bounded by time
 * AND count. Nothing is restored: the next reset returns the ABL state. */
#define TS_SPI		0x10D10000UL
#define TS_MUX		0x10C00620UL
#define TS_DIV		0x10C01808UL
#define TS_USIM		0x10C21000UL
#define TS_CH		0x00u
#define TS_MODE		0x08u
#define TS_CS		0x0cu
#define TS_INTEN	0x10u
#define TS_STAT		0x14u
#define TS_TX		0x18u
#define TS_RX		0x1cu
#define TS_PKT		0x20u
#define TS_PND		0x24u
#define TS_SWAP		0x28u
#define TS_FB		0x2cu
#define TS_USICON	0xc4u
#define TS_RXLVL(v)	(((v) >> 15) & 0x1ffu)
#define TS_TXLVL(v)	(((v) >> 6) & 0x1ffu)

static int32_t ts_w(uintptr_t pa, uint32_t v)
{
	/* style-allow: assert one store to a fixed controller register */
	uint32_t old = 0;
	int32_t ok = 0;

	if (pa == TS_MUX || pa == TS_DIV || pa == TS_USIM) {
		uint32_t field = pa == TS_MUX ? (1u << 4) : pa == TS_DIV ? 0xFu : 0x7u;
		if (!try_read32(pa, &old) || ((old ^ v) & ~field)) {
			con_hex2("TOUCHSPI REFUSED field", "pa=", (uint32_t)pa, "v=", v);
			return 0;
		}
		ok = 1;
	} else if (pa >= TS_SPI && pa < TS_SPI + 0x100u) {
		uint32_t o = (uint32_t)(pa - TS_SPI);
		ok = o == TS_CH || o == TS_MODE || o == TS_CS || o == TS_INTEN || o == TS_TX || o == TS_PKT
			|| o == TS_PND ||
		     o == TS_SWAP || o == TS_FB || o == TS_USICON;
	}
	if (!ok) {
		con_hex2("TOUCHSPI REFUSED", "pa=", (uint32_t)pa, "v=", v);
		return 0;
	}
	if (!try_write32(pa, v)) {
		con_hex2("TOUCHSPI write FAULT", "pa=", (uint32_t)pa, "v=", v);
		return 0;
	}
	return 1;
}

static uint32_t ts_r(uintptr_t pa)
{
	/* style-allow: assert one read of a fixed controller register */
	uint32_t v = 0xdeadbeefu;
	(void)try_read32(pa, &v);
	return v;
}

/* wait until (reg & mask) == 0, at most lim_us and 100000 reads; 1 = done */
static int32_t ts_wait_clear(uintptr_t pa, uint32_t mask, uint32_t lim_us)
{
	SHIM_ASSERT(mask != 0u);
	SHIM_ASSERT(lim_us != 0u);
	uint64_t f = counter_freq(), t0 = now();
	for (uint32_t n = 0; n < 100000u; n++) {
		if (!(ts_r(pa) & mask))
			return 1;
		if ((now() - t0) * 1000000u / f >= lim_us)
			break;
	}
	return 0;
}

static void ts_flush(void)
{
	/* style-allow: assert flushes one controller FIFO */
	ts_w(TS_SPI + TS_PKT, 0);
	ts_w(TS_SPI + TS_CH, ts_r(TS_SPI + TS_CH) & ~3u);
	ts_w(TS_SPI + TS_CH, ts_r(TS_SPI + TS_CH) | (1u << 5));		/* SW_RST */
	for (uint32_t n = 0; n < 200u && TS_RXLVL(ts_r(TS_SPI + TS_STAT)); n++)
		(void)ts_r(TS_SPI + TS_RX);
	ts_w(TS_SPI + TS_CH, ts_r(TS_SPI + TS_CH) & ~(1u << 5));
}

/* one burst of len (<= 64) bytes, CS handled by the caller; rx gets len bytes; 0 = ok, -1
 * timeout */
static int32_t ts_burst(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	SHIM_ASSERT(tx != NULL);
	SHIM_ASSERT(rx != NULL);
	/* no assert on len: 0 and >64 are refused just below (return -1), a reported path */
	uint64_t f = counter_freq(), t0;
	uint32_t n;

	if (len == 0 || len > 64u)
		return -1;
	ts_flush();
	ts_w(TS_SPI + TS_PKT, len | (1u << 16));
	for (uint32_t i = 0; i < len; i++)
		ts_w(TS_SPI + TS_TX, tx[i]);
	ts_w(TS_SPI + TS_CH, ts_r(TS_SPI + TS_CH) | 3u);			/* RX_CH_ON | TX_CH_ON */
	t0 = now();
	for (n = 0; n < 200000u; n++) {
		if (TS_RXLVL(ts_r(TS_SPI + TS_STAT)) >= len)
			break;
		if ((now() - t0) * 1000u / f >= 20u) {			/* 20 ms: 64 bytes at 1 MHz take 0.5 ms */
			n = 200000u;
			break;
		}
	}
	if (n >= 200000u) {
		uint32_t st = ts_r(TS_SPI + TS_STAT), ch = ts_r(TS_SPI + TS_CH);
		con_hex2("TOUCHSPI burst TIMEOUT", "status=", st, "ch=", ch);
		ts_w(TS_SPI + TS_CH, ch & ~3u);
		return -1;
	}
	for (uint32_t i = 0; i < len; i++)
		rx[i] = (uint8_t)ts_r(TS_SPI + TS_RX);
	ts_w(TS_SPI + TS_CH, ts_r(TS_SPI + TS_CH) & ~3u);
	ts_w(TS_SPI + TS_PKT, 0);
	return 0;
}

static void ts_print(const char *what, const uint8_t *b, uint32_t len)
{
	SHIM_ASSERT(what != NULL);
	SHIM_ASSERT(b != NULL);
	for (uint32_t i = 0; i < len; i += 8) {
		uint32_t lo = 0, hi = 0;
		for (uint32_t k = 0; k < 4; k++) {
			if (i + k < len)
				lo |= (uint32_t)b[i + k] << (24u - 8u * k);
			if (i + 4 + k < len)
				hi |= (uint32_t)b[i + 4 + k] << (24u - 8u * k);
		}
		con_hex2(what, "b0..3=", lo, "b4..7=", hi);
	}
}

static void ts_cs(int32_t active)
{
	/* style-allow: assert drives one CS line, level 0 or 1 by construction */
	if (active) {
		tp_w(TP_GPP20 + 4u, 1u << 3, 0u);				/* CS GPIO low */
		wait_ticks(counter_freq() / 500000u + 1u);			/* cs-clock-delay 2 us */
		ts_w(TS_SPI + TS_CS, 0);						/* "Start the signals" */
	} else {
		ts_w(TS_SPI + TS_CS, 1);						/* SIG_INACT */
		tp_w(TP_GPP20 + 4u, 1u << 3, 1u << 3);
	}
}

static void touch_spi(void)
{
	/* style-allow: assert linear SPI read, order is the safety property */
	/* style-allow: func-len one linear SPI state read (clock gate check, controller words,
	 * report) that must stop before a FIFO read; the order is the safety property */
	uint8_t tx[64], rx[64];
	uint32_t attn = 0;

	con_str("TOUCHSPI", "step 4 start");
	/* clock: OSCCLK, divider 5 */
	if (!ts_w(TS_MUX, ts_r(TS_MUX) & ~(1u << 4)) || !ts_wait_clear(TS_MUX, 1u << 16, 1000u) ||
	    !ts_w(TS_DIV, (ts_r(TS_DIV) & ~0xFu) | 5u) || !ts_wait_clear(TS_DIV, 1u << 16, 1000u)) {
		con_hex2("TOUCHSPI clock step failed", "mux=", ts_r(TS_MUX), "div=", ts_r(TS_DIV));
		return;
	}
	con_hex2("TOUCHSPI clock", "mux=", ts_r(TS_MUX), "div=", ts_r(TS_DIV));
	/* USI: SPI mode, reset released */
	if (!ts_w(TS_USIM, (ts_r(TS_USIM) & ~7u) | 2u) || !ts_w(TS_SPI + TS_USICON, 0)) {
		con_str("TOUCHSPI", "USI step failed");
		return;
	}
	wait_ticks(counter_freq() / 100000u + 1u);
	con_hex2("TOUCHSPI usi", "mode=", ts_r(TS_USIM), "usi_con=", ts_r(TS_SPI + TS_USICON));
	/* hwinit */
	ts_w(TS_SPI + TS_CS, 1);
	ts_w(TS_SPI + TS_INTEN, 0);
	ts_w(TS_SPI + TS_MODE, 0);
	ts_w(TS_SPI + TS_PKT, 0);
	ts_w(TS_SPI + TS_PND, 0x1e);
	ts_w(TS_SPI + TS_PND, 0);
	ts_w(TS_SPI + TS_SWAP, 0);
	ts_w(TS_SPI + TS_CH, 0);
	ts_w(TS_SPI + TS_FB, 0);
	ts_w(TS_SPI + TS_MODE, 0x3ffu << 19);
	ts_flush();
	con_hex2("TOUCHSPI init", "ch=", ts_r(TS_SPI + TS_CH), "mode=", ts_r(TS_SPI + TS_MODE));
	con_hex2("TOUCHSPI init", "cs=", ts_r(TS_SPI + TS_CS), "status=", ts_r(TS_SPI + TS_STAT));

	/* (a) self-loopback, chip NOT selected (GPIO CS stays high), internal NSSOUT active */
	static const uint8_t pat[4] = { 0x5A, 0xA5, 0x3C, 0xC3 };
	for (uint32_t i = 0; i < 4; i++) {
		tx[i] = pat[i];
		rx[i] = 0xEE;
	}
	ts_w(TS_SPI + TS_MODE, (0x3ffu << 19) | (1u << 3));
	ts_w(TS_SPI + TS_CS, 0);
	int32_t e = ts_burst(tx, rx, 4);
	ts_w(TS_SPI + TS_CS, 1);
	ts_w(TS_SPI + TS_MODE, 0x3ffu << 19);
	ts_print("TOUCHSPI loopback rx", rx, 4);
	int32_t lb = !e && rx[0] == 0x5A && rx[1] == 0xA5 && rx[2] == 0x3C && rx[3] == 0xC3;
	con_str("TOUCHSPI loopback", lb ? "PASS" : "FAIL");
	if (!lb) {
		con_str("TOUCHSPI", "done (loopback failed: no chip access)");
		return;
	}

	/* (b) read the pending report: 4-byte header with TX 0xFF */
	(void)try_read32(TP_GPA7 + 4u, &attn);
	con_hex2("TOUCHSPI attn before read", "gpa7dat=", attn, "bit0=", attn & 1u);
	for (uint32_t i = 0; i < 64; i++) {
		tx[i] = 0xFF;
		rx[i] = 0xEE;
	}
	ts_cs(1);
	e = ts_burst(tx, rx, 4);
	ts_cs(0);
	ts_print("TOUCHSPI hdr", rx, 4);
	if (e) {
		con_str("TOUCHSPI", "done (header read timed out)");
		return;
	}
	uint32_t len = (uint32_t)rx[2] | ((uint32_t)rx[3] << 8);
	con_hex2("TOUCHSPI hdr", "code=", rx[1], "len=", len);
	/* v1: the payload comes in a continued read that resends [A5][03], then payload, then 0x5A
	 * (TOUCH-RESEARCH 1.3) */
	if (rx[0] == 0xA5 && len > 0 && len + 3u <= 64u) {
		wait_ticks(counter_freq() / 1000u);
		for (uint32_t i = 0; i < 64; i++)
			rx[i] = 0xEE;
		ts_cs(1);
		e = ts_burst(tx, rx, len + 3u);
		ts_cs(0);
		ts_print("TOUCHSPI payload", rx, len + 3u);
		if (e)
			con_str("TOUCHSPI", "payload read timed out");
	}
	wait_ticks(counter_freq() / 100u);
	(void)try_read32(TP_GPA7 + 4u, &attn);
	con_hex2("TOUCHSPI attn after read", "gpa7dat=", attn, "bit0=", attn & 1u);
	con_str("TOUCHSPI", "done");
}
#endif

#if defined(TOUCH_REPORTS) && defined(TOUCH_SPI) && SOC_GS201
/* Touch step 5 (gs201): after touch_spi() (engine up,
	identify read): two READ-ONLY TouchComm v1 queries and a 30 s watch of the
 * reports while the user touches the screen. Command packet [cmd][len_lo][len_hi] with no payload
 * (syna_tcm_v1_write,
 * TOUCH-RESEARCH 1.3). ONLY GET_APPLICATION_INFO 0x20 and GET_TOUCH_REPORT_CONFIG 0x25 can be sent
 * (tr_cmd refuses anything else:
 * no reset, no config write, no firmware/flash command). Messages: header [A5][code][len16] read
 * with TX 0xFF, then a continued
 * read of len + 3 bytes ([A5][03] + payload + 0x5A), in 64-byte bursts with CS held (the FIFO is 64
 * bytes). */
#define TR_MAX	320u

static int32_t tr_read(uint8_t *buf, uint32_t *code, uint32_t *len)
{
	SHIM_ASSERT(buf != NULL);
	SHIM_ASSERT(code != NULL);
	SHIM_ASSERT(len != NULL);
	uint8_t tx[64], h[64];
	uint32_t n, got = 0;

	for (uint32_t i = 0; i < 64; i++)
		tx[i] = 0xFF;
	ts_cs(1);
	int32_t e = ts_burst(tx, h, 4);
	ts_cs(0);
	if (e)
		return -1;
	*code = h[1];
	*len = (uint32_t)h[2] | ((uint32_t)h[3] << 8);
	if (h[0] != 0xA5)
		return -2;
	if (*len == 0)
		return 0;
	n = *len + 3u;
	if (n > TR_MAX)
		n = TR_MAX;
	ts_cs(1);
	while (got < n) {
		uint32_t c = n - got > 64u ? 64u : n - got;
		if (ts_burst(tx, buf + got, c)) {
			ts_cs(0);
			return -3;
		}
		got += c;
	}
	ts_cs(0);
	return 0;
}

static int32_t tr_cmd(uint8_t cmd)
{
	/* style-allow: assert one byte command from a literal */
	uint8_t tx[3] = { cmd, 0, 0 }, rx[3];

	if (cmd != 0x20u && cmd != 0x25u) {
		con_hex2("TOUCHREP REFUSED cmd", "cmd=", cmd, "", 0);
		return -1;
	}
	ts_cs(1);
	int32_t e = ts_burst(tx, rx, 3);
	ts_cs(0);
	return e;
}

static int32_t tr_attn(void)
{
	/* style-allow: assert wait for ATTN, the deadline is bounded */
	uint32_t d = 1;
	(void)try_read32(TP_GPA7 + 4u, &d);
	return !(d & 1u);
}

static void tr_pet(void)
{
	/* style-allow: assert no argument; pets the ABL watchdog at its fixed register */
	tp_pet();
}

static void tr_query(uint8_t cmd, const char *name)
{
	/* style-allow: assert one query, the name is a string literal */
	uint8_t buf[TR_MAX];
	uint32_t code = 0, len = 0, skipped = 0;
	uint64_t f = counter_freq(), t0;

	if (tr_cmd(cmd)) {
		con_str("TOUCHREP cmd write failed", name);
		return;
	}
	/* wait for the response (a status code < 0x10), skipping reports, up to
	 * CMD_RESPONSE_TIMEOUT_MS 3000 (TOUCH-RESEARCH 1.8) */
	t0 = now();
	while ((now() - t0) * 1000u / f < 3000u) {
		if (!tr_attn()) {
			wait_ticks(f / 2000u + 1u);
			continue;
		}
		int32_t e = tr_read(buf, &code, &len);
		if (e) {
			con_hex2("TOUCHREP read error", "e=", (uint32_t)e, "code=", code);
			return;
		}
		if (code >= 0x10u) {
			skipped++;
			continue;
		}
		con_hex2("TOUCHREP resp", "status=", code, "len=", len);
		con_hex2("TOUCHREP resp", "skipped_reports=", skipped, "ms=",
			(uint32_t)((now() - t0) * 1000u / f));
		ts_print(name, buf + 2, len > 96u ? 96u : len);
		return;
	}
	con_hex2("TOUCHREP no response", "cmd=", cmd, "skipped=", skipped);
}

static void touch_reports(void)
{
	/* style-allow: assert linear touch report read, refusals logged */
	uint8_t buf[TR_MAX];
	uint32_t code, len, n11 = 0, nother = 0, printed = 0, errs = 0;
	uint64_t f = counter_freq(), t0, last_pet;

	tr_query(0x20u, "TOUCHREP appinfo");
	tr_query(0x25u, "TOUCHREP reportcfg");
	con_str("TOUCHREP", ">>> TOUCH THE SCREEN NOW (30 s) <<<");
	t0 = last_pet = now();
	while ((now() - t0) * 1000u / f < 30000u) {
		if (now() - last_pet > f) {
			tr_pet();
			last_pet = now();
		}
		if (!tr_attn()) {
			wait_ticks(f / 2000u + 1u);
			continue;
		}
		code = len = 0;
		if (tr_read(buf, &code, &len)) {
			if (++errs < 5)
				con_hex2("TOUCHREP read error", "code=", code, "len=", len);
			continue;
		}
		if (code == 0x11u) {
			n11++;
			if (printed < 40u) {
				printed++;
				con_hex2("TOUCHREP 0x11", "ms=", (uint32_t)((now() - t0) * 1000u / f), "len=", len);
				ts_print("TOUCHREP  ", buf + 2, len > 24u ? 24u : len);
			}
		} else {
			nother++;
			if (nother < 8u) {
				con_hex2("TOUCHREP other", "code=", code, "len=", len);
				if (code < 0x10u)
					ts_print("TOUCHREP other", buf + 2, len > 64u ? 64u : len);
			}
		}
	}
	con_hex2("TOUCHREP total", "touch=", n11, "other=", nother);
	con_hex2("TOUCHREP total", "errors=", errs, "", 0);
	con_str("TOUCHREP", "done");
}
#endif

static void __attribute__((noreturn)) bluejay_probe(uintptr_t dtb)
{
	/* style-allow: assert the boot probe sequence, stages log their refusals */
	stage = "bluejay probe";
#if SOC_GS201 && defined(PSTORE_BASE)
	/* gs201: first checkpoint before anything else is parsed or written: if a later
	 * step hangs (the ABL's watchdog then resets the phone) or faults, this log
	 * still reaches Android through the board's own ramoops zone. */
	pstore_init_fixed(PSTORE_BASE, PSTORE_SIZE, PSTORE_CONSOLE_SIZE);
	con_str("BOOT", "C entry (fixed pstore zone from board.json)");
	pstore_save();
#endif
#if SOC_GS201 && defined(USB_GADGET)
	/* gs201: arm the live log before anything else can hang: a watchdog reset then
	 * still leaves every line the host received. It refuses (and writes
	 * nothing) when the DWC3 event buffer is not inside the ABL's reserved
	 * window. */
	usb_gadget_start(dtb);
#endif
	struct wdt_state wdt_cl0 = {0}, wdt_cl1 = {0};
#if SOC_GS201
	measure_watchdog(WDT_CL0_BASE, &wdt_cl0);
	measure_watchdog(WDT_CL1_BASE, &wdt_cl1);
#endif
#ifdef WDT_ARMED
	/* Test builds (WDT_ARMED=1) leave the bootloader watchdogs running, so a hung
	 * payload returns the phone to Android on its own - the expected end state
	 * while the iOS root is missing and XNU stops at mountroot. The report below
	 * says so instead of claiming a disable that did not happen. */
	(void)disable_bluejay_watchdog;
	(void)report_bluejay_watchdog;
	wdt_cl0.read_ok = wdt_cl0.write_ok = 0;
	wdt_cl1.read_ok = wdt_cl1.write_ok = 0;
	con_str("WDT", "left armed (WDT_ARMED build): a hung payload resets the phone");
#else
	disable_bluejay_watchdog(WDT_CL0_BASE, &wdt_cl0);
	disable_bluejay_watchdog(WDT_CL1_BASE, &wdt_cl1);
#endif

	struct fdt_video video = { FB_BASE, FB_SIZE, FB_W, FB_H, FB_STRIDE };
	int32_t live_framebuffer = fdt_framebuffer(dtb, &video);
	if (live_framebuffer) {
		if (!video.width) video.width = FB_W;
		if (!video.height) video.height = FB_H;
		if (!video.stride) video.stride = FB_STRIDE;
		if (!video.size) video.size = FB_SIZE;
	} else {
		video = (struct fdt_video){ FB_BASE, FB_SIZE, FB_W, FB_H, FB_STRIDE };
	}
#if SOC_GS201 && FB_BASE
	/* gs201 hands over no video node, but the bootloader's DECON read channel still
	 * points at its splash buffer (board.json fb_base). Until window 0 is enabled
	 * nothing scans that RAM out, so arm the pipe first; if the register disagrees
	 * with the board data, keep the console off rather than paint into RAM nobody
	 * shows (soc/google/gs201/shim/disp.c). */
	if (!gs201_disp_enable())
		video.base = 0;
#endif
#ifdef PANEL_QUIET
	/* cheetah boot screen (user 2026-11-28): the bootloader's splash (Google logo) stays on
	 * the panel until iOS draws its own boot logo;
	 * the console keeps writing the RAM log, pstore and USB, never the panel (PANEL_QUIET build) */
	video.base = 0;
#endif
	con_set_video(video.base, video.width, video.height, video.stride);
	con_clear(0xff000000U);
	con_str("FB", live_framebuffer ? "from live FDT" : "board fallback");
#if SOC_GS201
	/* Always print where the console thinks the framebuffer is: on a board whose
	 * fb_base is still unmeasured (cheetah) this line is the record that the
	 * console stayed off instead of writing to physical address 0. */
	con_hex("FB base", video.base);
	con_hex2("FB geom", "w=", video.width, "h=", video.height);
	con_hex2("FB layout", "stride=", video.stride, "size=", (uint32_t)video.size);
	if (!video.base)
		con_str("FB",
			"NONE: no live video node, no measured fb_base; screen off, log via pstore/USB/UART");
#endif
	con_hex("ENTRY EL", probe_entry_el);
	pr3_marker_run();	/* style-allow: func-len legacy */ /* style-allow: sized-types legacy */
	/* Locate the ramoops console zone before anything can crash: from
	 * here on every checkpoint save (and the panic path) hands the log
	 * to Android through pstore. */
#if SOC_GS201
	if (!pstore_init(dtb)) {
		/* The FDT gates refused (or the walk failed): keep the board's cited
		 * zone so the log still lands, and say so in the log itself. */
		con_str("PSTORE", "FDT gates refused; using the board.json zone");
#ifdef PSTORE_BASE
		pstore_init_fixed(PSTORE_BASE, PSTORE_SIZE, PSTORE_CONSOLE_SIZE);
#endif
	}
#else
	pstore_init(dtb);
#endif
	pstore_save();			/* checkpoint 1: earliest log */
#if SOC_GS201
	report_watchdog_measure("WDT CL0", &wdt_cl0);
	report_watchdog_measure("WDT CL1", &wdt_cl1);
#endif
#if defined(KEY_PROBE) && SOC_GS201
	key_probe();
#endif
#if defined(PIN_PROBE) && SOC_GS201
	pin_probe();
#endif
#if defined(ACPM_PROBE) && SOC_GS201
	acpm_probe();
#endif
#if defined(ACPM_RAILS_READ) && SOC_GS201
	acpm_rails_read();
#endif
#if defined(PWRKEY_READ) && SOC_GS201
	pwrkey_read();
#endif
#if defined(I2C_STATE) && SOC_GS201
	i2c_state();
#endif
#if defined(WLBT_STATE) && SOC_GS201
	wlbt_state();
#endif
#if defined(BT_HCI) && SOC_GS201
	bt_hci();
#endif
#if defined(WLAN_LINK_RUN) && SOC_GS201 && !defined(WLAN_HOLD)
	/* cheetah: the boot-xnu path never reaches the bluejay probe sections; run the gs201 link
	 * table here (wlanlink.c). A --wlan-hold image runs it once, as wlan_link_hold() before
	 * loader_boot. */
	(void)wlan_link_run();
#endif
#if defined(BATT_READ) && SOC_GS201
	batt_read();
#endif
#if defined(TOUCH_PINS) && SOC_GS201
	touch_pins();
#endif
#if defined(SPI_STATE) && SOC_GS201
	spi_state();
#endif
#if defined(TOUCH_SPI) && SOC_GS201 && defined(TOUCH_PINS) && defined(SPI_STATE)
	touch_spi();
#endif
#if defined(TOUCH_REPORTS) && defined(TOUCH_SPI) && SOC_GS201
	touch_reports();
#endif
#if SOC_GS201
	/* Read-only PMU probe for a later reset into fastboot (nothing is written). PMU base
	 * 0x18060000 = system-controller@18060000 (samsung,gs101-pmu) and SYSIP_DAT0 = +0x810 =
	 * pixel-reboot reboot-cmd-offset, both from the captured cheetah DT
	 * (device/google/cheetah/hardware/kernel-devicetree.dts l. 5032-5035, 12635-12636).
	 * +0x3a00 (SYSTEM_CONFIGURATION) and +0x3b44 (RST_STAT) are the gs101 offsets
	 * (exynos-regs-pmu.h, docs/research/10) and UNVERIFIED on gs201: RST_STAT changing after
	 * a watchdog reset is the check. */
	{
		static const uint32_t off[] = { 0x810, 0x814, 0x3a00, 0x3b44 };
		for (uint32_t i = 0; i < sizeof off / sizeof off[0]; i++) {
			uint32_t v = 0xdeadbeef;
			int32_t ok = try_read32(0x18060000UL + off[i], &v);
			con_hex2("PMU gs201 probe", "off=", off[i], ok ? "val=" : "FAULT=", v);
		}
	}
#endif
/* armed builds wrote nothing: no disable result to report (it used to print "read fault") */
#ifndef WDT_ARMED
	report_bluejay_watchdog("WDT CL0", &wdt_cl0);
	report_bluejay_watchdog("WDT CL1", &wdt_cl1);
#endif
	decon_rearm_trigger();
	pstore_save();			/* checkpoint 2: watchdog + DECON */
#ifdef PMIC_SRC
	/* READ-ONLY (--pmic-src, pmicsrc.c, docs/research/139): the PMIC reset-source latches through
	 * the audited ACPM FUNC_READ allowlist, before any other PMIC use (the --boot-xnu rail steps
	 * below included), so a silent hardware reset of the previous run leaves a readable record.
	 * Nothing is cleared. */
	con_str("SECTION", "PMIC reset source");
	/* the tokens go to the XNU command line in loader.c (the console never reaches the host in a
	 * handover boot) */
	(void)pmic_src(pmic_src_tok, sizeof(pmic_src_tok));
	pstore_save();
#endif
#ifdef BOOT_XNU
	/* --boot-xnu: hand over to the SWEETXNU payload (found in the ABL
	 * ramdisk) right after the display/watchdog setup. loader_boot()
	 * returns only on error: print why and fall through to the normal
	 * probe (and the USB log, if built in), so a failure still yields
	 * data. The probe sections never run on the success path. */
	con_str("SECTION", "boot XNU");
#ifdef HOLD_BEFORE_XNU_SEC
	/* Dev builds: stay in the shim for N seconds so the panel/USB log can be read
	 * before the jump (HOLD_BEFORE_XNU_SEC=N). */
	con_hex("HOLD", HOLD_BEFORE_XNU_SEC);
	pstore_save();
	wait_ticks(counter_freq() * HOLD_BEFORE_XNU_SEC);
#endif
#if defined(DISP_PROBE) && SOC_GS201
	/* Survey the display blocks the bootloader left behind (read-only) before
	 * anything else runs; the log lines are the evidence in 09-gs201-display.md. */
	gs201_disp_survey();
	pstore_save();
#endif
#ifdef XNU_UFS
	/* ABL shut the UFS host down; XNU's sweet_ufs driver (patch 0080) expects HCE + link up. */
	con_hex("UFS cold init rc", (uint32_t)ufs_cold_init());
#endif
#if defined(TOUCH_PROBE) && defined(TOUCH_RAILS_WRITE)
	/* --boot-xnu --touch-probe=rails: switch the touch rails on (ACPM,
		volatile) BEFORE XNU starts: observed run touch1/rails2 that the FTM5 only
	 * answers with them on. Each step stops the next on a refusal; XNU boots either way. */
	{
		int32_t rails_e = touch_probe_rails(0);

		if (!rails_e)
			rails_e = touch_probe_rails(1);
		if (!rails_e)
			(void)touch_probe_rails(2);
		pstore_save();
	}
#endif
#if defined(TOUCH_PROBE) && defined(TOUCH_DVFS)
	/* --boot-xnu --touch-probe=dvfsr: read the CPU cluster rates (ACPM FREQ_GET) before XNU starts. --touch-probe=dvfs --dvfs K0,K1,K2 also asks the
	 * firmware for those rates (volatile, table rows below the ceilings, docs/research/25), so XNU
	 * boots at them. Any refusal or failure is logged and
	 * XNU boots anyway. */
	{
		int32_t dvfs_e = touch_probe_dvfs(0, dvfs_res_fresh());

		if (!dvfs_e)
			dvfs_e = touch_probe_dvfs(1, DVFS_RES);
#ifdef TOUCH_DVFS_WRITE
		if (!dvfs_e)
			(void)touch_probe_dvfs(2, DVFS_RES);
#endif
		pstore_save();
	}
#endif
#ifdef WLAN_HOLD
	int32_t wlan_hold_rc;
	struct wlan_hold wlan_held = {0, 0, 0};
#endif
#if defined(GPU_HANDOVER) && defined(GPU_RAIL_ON)
	/* --boot-xnu --gpu-handover: switch the shader rail BUCK2S on (audited ACPM writer,
		gpurailon.c: zero writes unless it reads exactly off with OUT1 in the
	 * window) and LEAVE it on for XNU, which has no ACPM client (docs/research/30; patch 0103
	 * powers the cores through the GPU registers, 0102 only reads).
	 * A refusal is logged and XNU boots anyway; an UNVERIFIED or MISMATCH result is put back
	 * (gpurailon.h, review M1); a verified rail stays on. */
	/* style-allow: sized-types legacy int32_t status codes of the whole probe flow */
	int32_t gpu_ho;

	con_str("SECTION", "GPU handover (rail on, left on)");	/* style-allow: func-len legacy */
	gpu_ho = gpu_rail_enable();	/* style-allow: assert a stop here leaves the rail on, unrestored */
	con_hex("GPU handover rail (0=on)", (uint32_t)gpu_ho);
	if (gpu_ho == RAIL_UNVERIFIED || gpu_ho == RAIL_MISMATCH)
		gpu_rail_restore(gpu_ho, RAIL_POWER_NONE);
	gpu_clk_handover(gpu_ho == RAIL_ON_OK);	/* --gpu-clk-level DVFS pair (gpuclk.c); saves pstore */
#endif
#ifdef WLAN_HOLD
	/* --boot-xnu --wlan-hold (docs/research/42 section 7): power PCIe1 + the BCM4389 up to the
	 * end of S30 with the audited table interpreter and LEAVE the link up for the XNU driver.
	 * wlan_link_hold() skips the teardown only when steps 0 to the hold step all ran ok; on any
	 * failure it tears down (restore=ok|FAILED) and XNU boots anyway. No new writer here. */
	con_str("SECTION", "WLAN link hold");
	wlan_hold_rc = wlan_link_hold(&wlan_held);
	wlan_h1_after_hold(wlan_hold_rc);	/* style-allow: assert stop path (STYLE-C.md) */
#endif
#if defined(WLAN_HOLD) && SOC_GS201
	/* gs201: the hold result reaches pstore before the DMA-state reads and the jump */
	pstore_save();
#endif
#if defined(WLAN_DMA_STATE) && SOC_GS201 && defined(WLAN_HOLD)
	if (wlan_hold_rc == 0)
		wlan_dma_state();	/* read-only, link held up */
#endif
	{
		const char *why = loader_boot(dtb);
		con_str("BOOT XNU failed", why ? why : "?");
		pstore_save();
#ifdef WLAN_HOLD
		/* loader_boot returned: XNU is not coming. A held link (hold returned 0, summary
		 * restore=held) is torn down with the same audited T rows (wlan_link_release, no new
		 * writer), like the GPU rail below. The `restore=held` / `LINK release` lines reach the
		 * screen and pstore (the USB log starts after this block). The fall-through only reads;
		 * the "WLAN link" section is compiled out of a hold image. */
		if (wlan_hold_rc == 0 && wlan_link_release(&wlan_held) != 0)
			con_str("WLAN",
				"BOOT XNU failed: the held PCIe1/BCM4389 link was NOT torn down; reset the phone");
		pstore_save();
#endif
#if defined(GPU_HANDOVER) && defined(GPU_RAIL_ON)
		if (gpu_ho == RAIL_ON_OK)	/* loader_boot returned: do not leave the rail on */
			gpu_rail_restore(gpu_ho, RAIL_POWER_NONE);
#endif
		delay_ms(3000);
	}
#endif
#ifdef USB_GADGET
/* gs201 arms the live log right after the first pstore checkpoint (top of bluejay_probe) */
#if !SOC_GS201
	usb_gadget_start(dtb);		/* live log from here on */
#endif
#endif
/* EL2_RESIDENT (SPEC 3.4 (b) design item 1 (ii)): the T1/T2 test reads are compiled out, there
 * is no trap page */ /* EL2_RESIDENT (SPEC 3.4 (b) design item 1 (ii)): the T1/T2 test reads are
 * compiled out, there is no trap page */
#if defined(EL2_TRAP) && !defined(EL2_RESIDENT)
	/* --el2-trap (
		SPEC 3.3.9): stage 2 is on since the first EL1 instruction. The two test reads are n=1 (T1,
			a dedicated page in .bss) and n=2 (T2 = GICD_TYPER, ipa GICD_BASE + 4);
	 * the existing GICD_TYPER / GICD_CTLR reads below are n=3 and n=4, so the predicted `EL2
	 * RESULT` is traps=00000004. No other access to a trapped page is on this path (SPEC 3.3.9,
	 * AP-159).
	 * Only if stage 2 is on (el2_t1_pa is 0 after a fallback). A discarded volatile load stays a
	 * single `ldr w` (ISV = 1); tools/el2_audit.py checks the disassembly. */
	if (el2_s2_on) {
		(void)rd32(el2_t1_pa);
		(void)rd32(GICD_BASE + 4);
	}
#endif

	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "boot CPU");
	report_cpu(0);
	con_hex("GICD_TYPER", rd32(GICD_BASE + 4));
	con_hex("GICD_CTLR", rd32(GICD_BASE));
#ifdef EL2_TRAP
	el2_print_report();		/* census, S2 readbacks, the ring, EL2 RESULT (SPEC 3.3.9) */
#endif
	uintptr_t redistributor = find_gicr();
	if (redistributor) con_hex("GICR_TYPER", rd64(redistributor + GICR_TYPER));
	else con_str("GICR", "not found");
	con_hex("PSCI_VERSION", smc(PSCI_VERSION, 0, 0, 0));
	con_hex2("PSCI CPU_ON", "fn=", smc(PSCI_FEATURES, PSCI_CPU_ON, 0, 0), "reset=",
		 smc(PSCI_FEATURES, PSCI_SYSTEM_RESET, 0, 0));
	pstore_save();			/* checkpoint 3: boot CPU section */

	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "secondary CPUs");
	for (uint32_t cpu = 1; cpu < NR_CPUS; cpu++) {
		con_clear(0xff000000U);
		con_hex("SECTION secondary CPU", cpu);
		int32_t ret = (int32_t)smc(PSCI_CPU_ON, board_mpidrs[cpu],
					   (uintptr_t)secondary_entry, cpu);
		/* Print the first return value before any decision is taken. */
		con_hex2("CPU_ON 1st", "cpu=", cpu, "ret=", (uint32_t)ret);
		int32_t retried = 0;
		if (ret == 0) {
			/* SUCCESS: a slow core is still powering up; never PMU-prep
			 * against it (clearing its BID state is the round-1 race). */
			con_str("CPU path", "PSCI CPU_ON success; wait");
		} else if (ret == -4 || ret == -5) {
			/* ALREADY_ON / ON_PENDING: the core is coming; just wait. */
			con_str("CPU path", "already on / on pending; wait");
		} else {
#if SOC_GS101
			con_str("CPU path", "error: PMU prep, then one retry");
			prepare_bluejay_cpu(cpu);
			ret = (int32_t)smc(PSCI_CPU_ON, board_mpidrs[cpu],
						   (uintptr_t)secondary_entry, cpu);
			con_hex2("CPU_ON 2nd", "cpu=", cpu, "ret=", (uint32_t)ret);
			retried = 1;
#else
			/* The retry above is a gs101 PMU sequence (PMU 0x1746_xxxx words
			 * and SMC 0x82000504). No gs201 equivalent has been read, so
			 * report the failure instead of poking unverified registers. */
			con_str("CPU path", "error: no SoC CPU prep derived; not retried");
#endif
		}
		/* 2 s: A76s can take ~300 ms to reach secondary_entry. */
		uint64_t deadline = now() + counter_freq() * 2;
		while (!cpu_report[cpu][6] && now() < deadline)
			;
		if (cpu_report[cpu][6]) {
			con_str("CPU status", retried ? "reported after retry" : "reported");
		} else if (ret == 0 || ret == -4 || ret == -5) {
			/* PSCI accepted the core; the report is just slow, not failed. */
			con_str("CPU status", "late: no report yet");
		} else {
			con_str("CPU status", "failed");
		}
		if (cpu_report[cpu][6]) {
			con_hex("CPU MPIDR", cpu_report[cpu][0]);
			con_hex("CPU MIDR", cpu_report[cpu][1]);
			con_hex("CPU MMFR0", cpu_report[cpu][2]);
			con_hex("CPU ISAR1", cpu_report[cpu][3]);
			con_hex2("PAC APA/API", "APA=", (cpu_report[cpu][3] >> 4) & 0xf,
				 "API=", (cpu_report[cpu][3] >> 8) & 0xf);
			con_hex2("PAC GPA/GPI", "GPA=", (cpu_report[cpu][3] >> 32) & 0xf,
				 "GPI=", (cpu_report[cpu][3] >> 36) & 0xf);
			con_hex("CPU CNTFRQ", cpu_report[cpu][4]);
			con_hex("CPU GICR_TYPER", cpu_report[cpu][5]);
		}
		pstore_save();		/* checkpoint: per-CPU secondary section */
	}
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "FDT memory and reserved");
	fdt_probe_report(dtb);
	pstore_save();			/* checkpoint: FDT memory map section */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "UFS");
	test_ufs_bluejay(dtb);
	pstore_save();			/* checkpoint: UFS section (review M1) */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "USB");
	/* Stage-1 read-only DWC3 probe (see usbprobe.c):
	 * ABL-handoff USB state, after the other probes and before the
	 * final pstore save/pager so it reaches screen and pstore alike. */
	usbprobe_report(dtb);
	pstore_save();			/* checkpoint: USB section */
#if defined(WLAN_HOLD) && !(defined(WLAN_LINK_RUN) && defined(BOOT_XNU))
#error "--wlan-hold needs --wlan-link=30 and --boot-xnu"
#endif
#if defined(WLAN_LINK_RUN) && \
	(defined(WLAN_ISO_RUN) || defined(WLAN_EN_RUN) || defined(WLAN_SMC_READ))
#error "--wlan-link has the SMC/GPIO steps: not with --wlan-iso/--wlan-en/--wlan-smc-read"
#endif
#if defined(WLAN_ISO_RUN) && defined(WLAN_EN_RUN)
#error "--wlan-iso and --wlan-en must not be combined: the WLAN_EN writer must never run on a PHY whose isolation may be left released (review 2 F2)"
#endif
#ifdef WLAN_PROBE
	/* Read-only BCM4389 Wi-Fi path probe (wlanprobe.c); l1 = PMU + pins, then l2 =
	 * PCIe wrapper (gated, see below), which may hang on a gated block, so checkpoints in between.
	 * */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "WLAN pmu+pins");
	wlan_probe_l1();
	pstore_save();
#ifdef WLAN_RAILS
	/* READ-ONLY rail / CMU_HSI2 / PMU words (wlanrails.c, docs/research/29 section 4): the
	 * S2MPG10 PCIe PHY LDOs through the audited ACPM client, the CMU words only once the UFS HCI
	 * inside HSI2 answers */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "WLAN rails/cmu");
	(void)wlan_rails();
	pstore_save();
#endif
#if defined(WLAN_LINK_RUN) && !defined(WLAN_HOLD)
	/* W3a (wlanlink.c, docs/research/29 section 14): the table-driven power-up chain S00..N with
	 * the teardown. Writes only through the table-checked w32; level 2 is compiled out of this
	 * image. */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "WLAN link");
	(void)wlan_link_run();
	pstore_save();
#endif
#ifdef WLAN_SMC_READ
	/* W2a (wlansmc.c, docs/research/29): two EL3 SMC_CMD_PRIV_REG READs of PMU 0x17463EC4 /
	 * 0x17463EC0, compared with the MMIO words; nothing is written */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "WLAN smc read");
	(void)wlan_smc_read();
	pstore_save();
#endif
#ifdef WLAN_ISO_RUN
	/* WRITER via EL3 (wlansmc.c, docs/research/29 W2c): release the PCIe1 PHY isolation with one
	 * RMW SMC and put it back; preconditions: isolation set, PERST and WLAN_EN low, the SMC READ
	 * accepted */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "WLAN iso");
	(void)wlan_iso_run();
	pstore_save();
#endif
#ifdef WLAN_EN_RUN
	/* WRITER (wlanen.c, docs/research/29 W2b): WLAN_EN gpp14-2 high for 200 ms, sampled, then
	 * ALWAYS restored and read back. Only the two GPP14 registers, only with preconditions met. */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "WLAN en");
	(void)wlan_en_run();
	pstore_save();
#endif
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "WLAN pcie");
#if defined(WLAN_ISO_RUN) || defined(WLAN_LINK_RUN)
	/* review 2 F2: a --wlan-iso / --wlan-link image never reads the PCIe wrapper (SYSREG/ELBI/DBI/PMA): a bit left set by a failed restore would open the level-2 gate on an unconfigured block, and
	 * wlan_probe_l2_group(4) reads DBI/ELBI too. Level 2 belongs to its own reviewed flag. */
	con_str("WLAN", "l2 skipped: --wlan-iso / --wlan-link image");
#else
	/* level 2 is gated (wlan_gate, docs/research/20 section 3 D1): the wrapper is read only if
	 * the PCIe1 PHY is not isolated and the CMU_HSI2 PCIe mux is selected; a pstore checkpoint
	 * after every group so the last line of a hang names the block (PMA last) */
	if (wlan_probe_l2_open())
		for (uint32_t g = 0; g < 4; g++) {
			wlan_probe_l2_group(g);
			pstore_save();
		}
	wlan_probe_l2_group(4);			/* SUMMARY, also when gated */
#endif	/* !(WLAN_ISO_RUN || WLAN_LINK_RUN) */
	pstore_save();
#endif
#ifdef GPU_PROBE
	/* Read-only Mali-G78 probe (gpuprobe.c): PMU/CMU state first; the GPU registers are
	 * read only if the PMU says the power domains are on (docs/research/17). */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "GPU");
	gpu_probe();
	pstore_save();
#ifdef GPU_S2MPU
	/* Opt-in READ-ONLY (--gpu-s2mpu, docs/research/28): the four G3D S2MPU register blocks; the
	 * granule of the shim image is shown for reference. */
	con_str("SECTION", "GPU s2mpu");
	gpu_s2mpu_dump((uintptr_t)&gpu_s2mpu_dump);
	pstore_save();
#endif
	{
	/* Every opt-in step below that talks to the ACPM can leave a request queued or refuse; if one did, the power cycle (which would start shader
	 * power-up while a request may still run in the APM, or without the rail) is skipped. The rail,
	 * if it was switched on, is restored afterwards. */
	int32_t skip_power = 0, rail_state = 0;

	(void)skip_power;
	(void)rail_state;
#ifdef GPU_RAILS
	/* Opt-in READ-ONLY (--gpu-rails, docs/research/27): the S2MPG11 registers of the GPU rails
	 * through the ACPM PMIC read path (gpurails.c); refuses with zero ACPM traffic unless the
	 * soc.json block is known and the ACPM gates are set. Runs before anything that writes. */
	con_str("SECTION", "GPU rails");
	gpu_rails();
	pstore_save();
#endif
#ifdef GPU_FW
	/* Opt-in gs201 WRITER (--gpu-fw FILE, device/google/cheetah/docs/GPU-G710-2026-11-21.md
	 * stage c): load the CSF firmware appended to the Image into the .bss scratch, map it for
	 * the MCU (AS0), boot the MCU, read the global interface, PING, halt and undo (gpufw.c). */
	con_str("SECTION", "GPU FW");
	gpu_fw_run();
	pstore_save();
#ifdef GPU_S2MPU
	/* read-only: did the run leave an S2MPU fault (MMU bus error, GPU-G710 doc stage c) */
	con_str("SECTION", "GPU s2mpu after FW");
	gpu_s2mpu_dump(gpu_fw_scratch());
	pstore_save();
#endif
#endif
#ifdef GPU_L2
	/* Opt-in gs201 WRITER (--gpu-l2, device/google/cheetah/docs/GPU-G710-2026-11-21.md stage b):
	 * Mali-G710 L2 on, report, off (gpul2.c); refuses with zero writes unless the GPU is in the
	 * observed post-ABL state. */
	con_str("SECTION", "GPU L2");
	gpu_l2_cycle();
	pstore_save();
#endif
#if defined(GPU_CLK) && !defined(GPU_CLK_LEVEL)	/* level images: gpu_clk_handover() */
	/* Opt-in (--gpu-clk, docs/research/27): ask the ACPM DVFS channel for the G3DL2 / G3D init
	 * rate (gpuclk.c), print the CMU words again; refuses with zero writes unless the ACPM gates
	 * are set. Runs before the power cycle. A failure (review M2) skips the power cycle. */
	con_str("SECTION", "GPU clk");
	if (gpu_clk())
		skip_power = 1;
	pstore_save();
#endif
#ifdef GPU_RAIL_ON
	/* Opt-in WRITER (--gpu-rail-on, docs/research/27): switch S2MPG11 BUCK2S (the shader rail,
		found OFF in run g1rails2) to mode on-normal through the audited
	 * ACPM update (gpurailon.c); zero writes unless it reads exactly "off" with OUT1 in the window.
	 * Anything but a verified "on" skips the power cycle. */
	con_str("SECTION", "GPU rail on");
	rail_state = gpu_rail_enable();
	if (rail_state != RAIL_ON_OK)
		skip_power = 1;
	pstore_save();
#endif
#ifdef GPU_POWER
	/* Opt-in (--gpu-power, docs/research/17 stage 1): after the read-only probe,
		power the tiler/L2 and shaders on, report,
	 * and power them off again (gpupower.c refuses with zero writes unless the probe's state is
	 * exactly as expected). */
	if (skip_power)
		con_str("GPU", "POWER skipped: an earlier ACPM step failed or was refused");
	else
		gpu_power_cycle();
	pstore_save();
#endif
#ifdef GPU_RAIL_ON
	/* ALWAYS, also after a timed-out power cycle: log the shader state (review L3), then put
	 * BUCK2S_CTRL back to off and say so loudly if that failed. */
	gpu_probe_shaders();
	gpu_rail_restore(rail_state,
#ifdef GPU_POWER
			 skip_power ? RAIL_POWER_SKIPPED : RAIL_POWER_RAN
#else
			 RAIL_POWER_NONE
#endif
			);
	pstore_save();
#endif
	}
#endif
#ifdef TOUCH_PROBE
	/* Touchscreen SPI11/USI11 bring-up probe (touchprobe.c): read-only dumps first and a checkpoint, then (only
	 * with --touch-probe=run) the writes of the XNU driver's sweettouchclk=3 sweettouchvar=1
	 * sequence. */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "TOUCH dump");
	touch_probe_dump();
	pstore_save();
#ifdef TOUCH_RAILS
	/* ACPM client (acpm.c, docs/research/23): describe the channel (reads only) and checkpoint
	 * BEFORE the first SRAM write, then read the two rail enable registers, then
	 * (--touch-probe=rails only) set bit 7 of both. Each step stops the next one on a refusal. */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "TOUCH rails (ACPM)");
	{
		int32_t rails_e = touch_probe_rails(0);

		pstore_save();
		if (!rails_e) {
			rails_e = touch_probe_rails(1);
			pstore_save();
		}
#ifdef TOUCH_RAILS_WRITE
		if (!rails_e) {
			(void)touch_probe_rails(2);
			pstore_save();
		}
#endif
	}
#endif
/* with --boot-xnu the same steps ran above, before the jump */
#if defined(TOUCH_DVFS) && !defined(BOOT_XNU)
	/* ACPM DVFS client (acpm.c, docs/research/25): describe channel 1 (reads only), FREQ_GET of
	 * the CPU clusters, then (dvfs only) FREQ_REQ. */
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "TOUCH dvfs (ACPM)");
	{
		int32_t dvfs_e = touch_probe_dvfs(0, dvfs_res_fresh());

		pstore_save();
		if (!dvfs_e) {
			dvfs_e = touch_probe_dvfs(1, DVFS_RES);
			pstore_save();
		}
#ifdef TOUCH_DVFS_WRITE
		if (!dvfs_e) {
			(void)touch_probe_dvfs(2, DVFS_RES);
			pstore_save();
		}
#endif
	}
#endif
#ifdef TOUCH_PROBE_RUN
	delay_ms(3000);
	con_clear(0xff000000U);
	con_str("SECTION", "TOUCH run");
	touch_probe_run(TOUCH_OPTS);
	pstore_save();
#endif
#endif
#ifdef UDUMP
	udump_dump();			/* framed userdata dump (read-only) */
	pstore_save();			/* checkpoint: dump result */
#endif
#ifdef USB_GADGET
#ifdef REBOOT_BL
	bluejay_bootloader_arm();	/* readback goes out over USB in the remaining gadget window */
#endif
	usb_gadget_finish();
	pstore_save();			/* checkpoint: gadget window over */
#endif
#ifdef PSTORE_FAST
	/* --pstore-fast: final checkpoint, then reset ~5 s later so the
	 * log can be pulled from Android right away; no pager loop. */
	con_str("PROBE", "complete; fast reset for pstore");
	pstore_save();
	wait_ticks(counter_freq() * 5);
	bluejay_reset_chain();
#else
	con_str("PROBE", "complete; replaying log");
	pstore_save();		/* final checkpoint: whole report */
	/* Brief live tail, then ~10 min of photographable pages, then reset. */
	delay_ms(8000);
	pager_replay();
	bluejay_reset_chain();
#endif
}
#endif

static uint64_t now(void)
{
	isb();
	return rsr("cntpct_el0");
}

static void delay_ms(uint32_t ms)
{
	/* style-allow: assert one bounded delay; ms is a compile-time constant */
	wait_ticks((counter_freq() / 1000) * ms);
}

#if defined(TOUCH_PROBE) || defined(GPU_POWER) || defined(GPU_CLK) || defined(GPU_RAILS) \
	|| defined(GPU_RAIL_ON) || defined(GPU_JOB) || defined(WLAN_RAILS) || defined(PMIC_SRC) \
	|| defined(WLAN_LINK_RUN) || defined(SWEET_PROBE) \
	|| defined(ACPM_RAILS_READ) || defined(PWRKEY_READ) || defined(GPU_L2) || defined(GPU_FW) \
	|| defined(DVFS201)
uint64_t touch_ticks(void)	/* touchprobe.c / gpupower.c: bounded waits (CNTPCT) */
{
	return now();
}
#endif

static void __attribute__((noreturn)) reset(uint32_t after_s)
{
	/* style-allow: assert on the stop path (STYLE-C rule 4) */
	(void)after_s;	/* unused under --pstore-fast */
#if SOC_GS101
#ifdef PSTORE_FAST
	con_str("RESET", "fast: system reset in ~5s");
	wait_ticks(counter_freq() * 5);
	bluejay_reset_chain();
#else
	con_str("RESET", "system reset; log replay");
	/* Keep the live panic screen up, then replay the log for photos. */
	wait_ticks(counter_freq() * after_s);
	pager_replay();
	bluejay_reset_chain();
#endif
#elif SOC_GS201
	con_skip();
#ifdef PSTORE_FAST
	/* No screen to photograph and no restart chain for this SoC: the log is in
	 * pstore already, so reset quickly instead of holding a blank screen. */
	con_str("RESET", "fast: system reset in ~5s");
	wait_ticks(counter_freq() * 5);
#else
	con_str("RESET", after_s > 20 ? "in 40s" : "in 20s");
	wait_ticks(counter_freq() * after_s);
#endif
	/* gs201: PSCI only. The sweet branch below writes IMEM_RESTART_REASON (0x146aa65c, a
	 * Qualcomm address) and PSHOLD 0x0c264000, neither of which exists on gs201, so they
	 * are not carried over. PSCI SYSTEM_RESET is the documented reset method for these cores
	 * (device/google/cheetah/hardware/kernel-devicetree.dts: enable-method "psci"). */
	con_str("RESET", "PSCI SYSTEM_RESET; no board-specific restart path");
	__asm__ volatile("dsb sy" ::: "memory");
	smc(PSCI_SYSTEM_RESET, 0, 0, 0);
	/* bounded: halt on purpose: the reset was requested, wait for it to take effect */
	for (;;)
		__asm__ volatile("wfe");
#else
	con_skip();
	con_str("RESET", after_s > 20 ? "in 40s" : "in 20s");
	wait_ticks(counter_freq() * after_s);
	wr32(IMEM_RESTART_REASON, RESTART_BOOTLOADER);
	__asm__ volatile("dsb sy" ::: "memory");
	smc(PSCI_SYSTEM_RESET, 0, 0, 0);
	wr32(PSHOLD, 0);
	/* bounded: halt on purpose: the reset was requested, wait for it to take effect */
	for (;;)
		__asm__ volatile("wfe");
#endif
}

/*
 * SHIM_ASSERT stop (shim_assert.h): the panic handler's tail, so an assertion ends exactly like
 * an unexpected exception: pstore checkpoint, then reset(40) (live screen, log replay, reset
 * chain).
 */
void __attribute__((noreturn)) shim_stop(void)
{
	/* style-allow: assert the stop path must not depend on an assertion */
	pstore_panic_save();
	reset(40);
}

/*
 * Terminal stop for an assertion that failed inside the stop's own logging (shim_assert.c depth 2):
 * the same reset writes as the end of reset(), with no console, ramlog or pstore call that could
 * assert again.
 */
void __attribute__((noreturn)) shim_halt(void)
{
	/* style-allow: assert the terminal stop must not depend on an assertion */
#if SOC_GS101
	(void)smc(PSCI_SYSTEM_RESET, 0, 0, 0);
	(void)smc(PSCI_SYSTEM_RESET2, 0x80000000UL, 0, 0);
	if (WDT_CL0_BASE) {
		(void)try_write32(WDT_CL0_BASE + 4, 1);
		(void)try_write32(WDT_CL0_BASE + 8, 1);
		(void)try_write32(WDT_CL0_BASE, (3U << 3) | (1U << 5) | 1U);
	}
#else
	wr32(IMEM_RESTART_REASON, RESTART_BOOTLOADER);
	__asm__ volatile("dsb sy" ::: "memory");
	(void)smc(PSCI_SYSTEM_RESET, 0, 0, 0);
	wr32(PSHOLD, 0);
#endif
	/* bounded: the reset did not happen, nothing is left to do but wait for it */
	for (;;)
		__asm__ volatile("wfi");
}

/* This CPU's SHIM_ASSERT depth slot: MPIDR Aff1 (cpu_report[] index); 0 when out of range. */
uint32_t shim_cpu_slot(void)
{
	/* style-allow: assert the slot lookup runs inside the assertion reporter */
	uint32_t aff1 = (uint32_t)((rsr("mpidr_el1") >> 8) & 0xffu);

	return aff1 < NR_CPUS ? aff1 : 0u;
}

/* ---- exceptions ---- */

static void irq_handler(void)
{
	uint64_t iar = rsr("icc_iar1_el1");
	uint32_t id = iar & 0xffffff;

	if (id >= 1020 && id <= 1023)
		return;	/* spurious */
	irq_last = id;
	if (id == (uint32_t)irq_src)
		irq_count++;
	else
		irq_other++;
	if (id == VTIMER_INTID)
		wsr("cntv_tval_el0", rsr("cntfrq_el0") / 100);	/* 10 ms */
	else if (id == PTIMER_INTID)
		wsr("cntp_tval_el0", rsr("cntfrq_el0") / 100);
	wsr("icc_eoir1_el1", iar);
	isb();
}

void exc_handler(uint64_t slot, uint64_t *regs)
{
	/* style-allow: assert on the stop path (STYLE-C rule 4) */
	if (slot == 5) {	/* IRQ from current EL */
		irq_handler();
		return;
	}
#if SHIM_PROBE
	if (probe_guard) {
		if (slot == 4) {
			uint64_t esr = rsr("esr_el1");
			if ((esr >> 26) == 0x25) {	/* Data Abort from current EL */
				probe_fault = 1;
				probe_fault_address = rsr("far_el1");
				probe_guard = 0;
				wsr("elr_el1", rsr("elr_el1") + 4);
				return;
			}
		} else if (slot == 7) {			/* SError from current EL */
			probe_fault = 1;
			probe_fault_address = 0;
			probe_guard = 0;
			wsr("spsr_el1", rsr("spsr_el1") | (1 << 8)); /* Keep PSTATE.A masked */
			return;
		}
	}
#endif
	con_clear(BLUE);
	switch (slot & 3) {
	case 0: con_str("PANIC", "SYNC"); break;
	case 1: con_str("PANIC", "IRQ"); break;
	case 2: con_str("PANIC", "FIQ"); break;
	default: con_str("PANIC", "SERROR"); break;
	}
	con_hex2("SLOT", "n=", slot, "cpu=", rsr("mpidr_el1"));
	con_str("STAGE", stage);
	con_hex("ESR", rsr("esr_el1"));
	con_hex("ELR", rsr("elr_el1"));
	con_hex("FAR", rsr("far_el1"));
	con_hex("SPSR", rsr("spsr_el1"));
	con_hex("X0", regs[0]);
	con_hex("X1", regs[1]);
	con_hex("X30", regs[31]);	/* vent stashed x29/x30 below the frame: regs[30]=x29, regs[31]=x30 */
	/* Save the log (pstore) BEFORE the panic-screen wait and pager so
	 * the pstore copy survives even if the rest never runs. The panic
	 * entry guards against recursion: a fault inside the save must not
	 * re-enter it on this CPU. */
	pstore_panic_save();
	reset(40);
}

/* ---- SMP ---- */

void secondary_main(uint64_t idx)
{
	sec_mpidr[idx] = rsr("mpidr_el1") | (1ULL << 63);
	if (idx < NR_CPUS) {
		__asm__ volatile("mrs %0, midr_el1" : "=r"(cpu_report[idx][1]));
		__asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(cpu_report[idx][2]));
		__asm__ volatile("mrs %0, id_aa64isar1_el1" : "=r"(cpu_report[idx][3]));
		cpu_report[idx][0] = rsr("mpidr_el1");
		cpu_report[idx][4] = rsr("cntfrq_el0");
		uintptr_t redist = find_gicr();
		if (redist) cpu_report[idx][5] = rd64(redist + GICR_TYPER);
		cpu_report[idx][6] = 1;
	}
	if (idx == 1) {
#if !SOC_GS101
		uintptr_t r = find_gicr();
		if (r) {
			sec_probe[0] = rd32(r + GICR_IGROUPR0);
			wr32(r + GICR_IGROUPR0, 0xffffffff);
			sec_probe[1] = rd32(r + GICR_IGROUPR0);
			wr8(r + GICR_IPRIORITYR + 19, 0xa0);
			sec_probe[2] = rd32(r + GICR_IPRIORITYR + 16);
		}
		sec_probe[3] = r ? 1 : 0xdead;
#endif
	}
	__asm__ volatile("dsb sy" ::: "memory");
	smc(PSCI_CPU_OFF, 0, 0, 0);
}

static void __attribute__((unused)) test_smp(void)
{
	/* style-allow: assert diagnostic: no argument, reads MPIDR/AP state */
	stage = "smp";
	uint64_t self = rsr("mpidr_el1") & 0xffffff;
	int64_t ret[NR_CPUS];

	for (int32_t i = 1; i < NR_CPUS; i++)
		/* x0 reinterpreted as int32_t (same bits); only (uint32_t)ret[i] is printed below */
		ret[i] = (int64_t)smc(PSCI_CPU_ON, (uint64_t)i << 8, (uintptr_t)secondary_entry, i);
	delay_ms(500);
	for (int32_t i = 1; i < NR_CPUS; i++) {
		char label[] = "CPU0";
		label[3] = '0' + i;
		if (((uint64_t)i << 8) == self)
			con_str(label, "is boot cpu");
		else
			con_hex2(label, "ret=", (uint32_t)ret[i], "mpidr=",
				 (uint32_t)sec_mpidr[i] | (sec_mpidr[i] ? 0 : 0xdead0000));
	}
}

/* ---- GIC + timer ---- */

static uintptr_t find_gicr(void)
{
	uint64_t aff = rsr("mpidr_el1");
	uint32_t want = (aff & 0xffffff) | ((aff >> 8) & 0xff000000);

	for (uintptr_t off = 0; off < GICR_SIZE; off += GICR_PE_SIZE) {
		uint64_t typer = rd64(GICR_BASE + off + GICR_TYPER);
		if ((uint32_t)(typer >> 32) == want)
			return GICR_BASE + off;
		if (typer & (1 << 4))	/* Last */
			break;
	}
	return 0;
}

static void gicd_wait_rwp(void)
{
	/* style-allow: assert no argument; polls the fixed RWP bit with a bounded counter */
	for (int32_t i = 0; i < 1000000 && (rd32(GICD_BASE) & (1U << 31)); i++)
		;
}

/* Run one interrupt source for ~300 ms and report what the GIC saw. */
static void irq_window(const char *label, uintptr_t r, int32_t src)
{
	/* style-allow: assert label is a string literal, r/src compile-time values */
	uint64_t f = rsr("cntfrq_el0");
	uint32_t pend = 0, act = 0, isr = 0, hppi = 0x3ff, ist = 0;

	irq_count = irq_other = 0;
	irq_last = 0x3ff;
	irq_src = src;
	if (src == VTIMER_INTID) {
		wsr("cntv_tval_el0", f / 100);
		wsr("cntv_ctl_el0", 1);
	} else if (src == PTIMER_INTID) {
		wsr("cntp_tval_el0", f / 100);
		wsr("cntp_ctl_el0", 1);
	}
	isb();
	/* sample state with IRQs still masked, after the first period */
	uint64_t t = now() + f / 50;
	while (now() < t)
		;
	if (src == SGI_INTID)
		wsr("icc_sgi1r_el1", sgi_self(SGI_INTID));
	isb();
	ist = src == PTIMER_INTID ? rsr("cntp_ctl_el0") : rsr("cntv_ctl_el0");
	pend = rd32(r + GICR_ISPENDR0);
	act = rd32(r + GICR_ISACTIVER0);
	isr = rsr("isr_el1");
	hppi = rsr("icc_hppir1_el1");

	__asm__ volatile("msr daifclr, #2" ::: "memory");
	t = now() + f * 3 / 10;
	/* SGI: one already sent above, send 9 more 10 ms apart -> expect 10 */
	uint64_t next = now() + f / 100;
	for (int32_t sent = 1; now() < t;)
		if (src == SGI_INTID && sent < 10 && now() >= next) {
			wsr("icc_sgi1r_el1", sgi_self(SGI_INTID));
			isb();
			sent++;
			next += f / 100;
		}
	__asm__ volatile("msr daifset, #2" ::: "memory");
	wsr("cntv_ctl_el0", 0);
	wsr("cntp_ctl_el0", 0);
	isb();

	con_hex2(label, "irqs=", irq_count, "other=", irq_other);
	con_hex2(" pre", "pend=", pend, "act=", act);
	con_hex2(" pre", "isr=", isr, "hppi=", hppi);
	con_hex2(" pre", "tctl=", ist, "last=", irq_last);
}

static void test_gic(void)
{
	/* style-allow: assert diagnostic: no argument, reads the GIC state */
	stage = "gic sre";
	uint64_t sre = rsr("icc_sre_el1");
	if (!(sre & 1)) {
		wsr("icc_sre_el1", sre | 1);
		isb();
	}
	if (!(rsr("icc_sre_el1") & 1)) {
		con_str("GIC", "no sysreg iface, skip");
		return;
	}

	stage = "gic dist";
	uint32_t dctlr = rd32(GICD_BASE);
	/* Non-secure view (DS=0): bit0 EnableGrp1, bit1 EnableGrp1A, bit4 ARE_NS; Linux writes 0x13 */
	wr32(GICD_BASE, dctlr | 0x13);
	gicd_wait_rwp();
	con_hex2("GICD", "was=", dctlr, "now=", rd32(GICD_BASE));

	stage = "gic redist";
	uintptr_t r = find_gicr();
	if (!r) {
		con_str("GICR", "not found");
		return;
	}
	uint32_t waker = rd32(r + GICR_WAKER);
	if (waker & 2) {
		wr32(r + GICR_WAKER, waker & ~2U);
		for (int32_t i = 0; i < 100000 && (rd32(r + GICR_WAKER) & 4); i++)
			;
	}
	con_hex2("GICR", "base=", r, "waker=", rd32(r + GICR_WAKER));

	stage = "gic config";
	uint32_t grp = rd32(r + GICR_IGROUPR0);
	wr32(r + GICR_IGROUPR0, 0xffffffff);	/* NS view: secure bits are WI */
	uint32_t en_before = rd32(r + GICR_ISENABLER0);
	uint32_t pri_before = rd32(r + GICR_IPRIORITYR + 16);	/* INTIDs 16..19 */
	for (int32_t id = 0; id < 32; id++)
		wr8(r + GICR_IPRIORITYR + id, 0xa0);
	wr32(r + GICR_ISENABLER0, (1U << VTIMER_INTID) | (1U << PTIMER_INTID) | (1U << SGI_INTID));
	con_hex2("ENABLE", "was=", en_before, "now=", rd32(r + GICR_ISENABLER0));
	(void)grp;
	(void)pri_before;

	uint64_t ctlr = rsr("icc_ctlr_el1");
	wsr("icc_ctlr_el1", ctlr & ~2ULL);	/* EOImode 0: EOIR also deactivates */
	wsr("icc_pmr_el1", 0xf0);
	wsr("icc_bpr1_el1", 0);
	wsr("icc_igrpen1_el1", 1);
	isb();
	con_hex2("ICC", "ctlr=", ctlr, "grpen1=", rsr("icc_igrpen1_el1"));

	stage = "gic vtimer";
	irq_window("VTIMER", r, VTIMER_INTID);
	stage = "gic sgi";
	irq_window("SGI1", r, SGI_INTID);
	wr32(r + GICR_ICENABLER0, 0xffffffff);
	isb();
}

/* ---- main ---- */

static void __attribute__((unused)) psci_line(const char *label, uint64_t fn)
{
	con_hex2(label, "feat=", smc(PSCI_FEATURES, fn, 0, 0), 0, 0);
}

#ifdef GPU_FW
/* gpufw.c: the MCU page tables + section backing (FW_SCRATCH_BYTES), zeroed with .bss, inside
 * image_size (_end) so ABL keeps it free. */
#ifdef GPU_CS
#include "gpucs.h"
#define GPUFW_MEM_BYTES	(FW_SCRATCH_BYTES + CS_BYTES)	/* + the --gpu-cs region (gpucs.h) */
#else
#define GPUFW_MEM_BYTES	FW_SCRATCH_BYTES
#endif
/* shim.ld: after the stacks, before _end */
static uint8_t gpufw_mem[GPUFW_MEM_BYTES + 4096] __attribute__((aligned(4096), section(".gpufw")));

uintptr_t gpu_fw_scratch(void)
{
	/* style-allow: assert returns the image scratch pointer, no argument */
	return ((uintptr_t)gpufw_mem + 4095u) & ~(uintptr_t)4095u;
}

/* build.sh --gpu-fw appends "PIXCSFFW" + u64 length + the blob right after _end (image_size
 * patched to cover it, as the gs201 payload). */
const uint8_t *gpu_fw_blob(uint32_t *len)
{
	/* style-allow: assert returns the image blob, caller checks the len */
	extern char _end[];
	uintptr_t p = (uintptr_t)_end;
	uint64_t n;

	if (*(volatile const uint64_t *)p != 0x5746465343584950ULL)	/* "PIXCSFFW" little-endian */
		return 0;
	n = *(volatile const uint64_t *)(p + 8);
	if (n == 0 || n > 0x100000u)
		return 0;
	*len = (uint32_t)n;
	return (const uint8_t *)(p + 16);
}

void gpu_fw_cache_clean(uintptr_t pa, uint32_t len)
{
	/* style-allow: assert cache clean over the image blob */
	uintptr_t a = pa & ~(uintptr_t)63, end = pa + len;

	for (; a < end; a += 64)
		__asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
	__asm__ volatile("dsb sy\n\tisb" ::: "memory");
}
#endif

#ifdef GPU_JOB
/* --gpu-job (docs/research/28): 5 pages of the shim image's own RAM for the GPU page tables, the job and the target word (6 pages reserved, the base is aligned up at
 * run time because the image load address is not known at link time). Used for nothing else. */
static uint8_t gpujob_pages[6 * 4096] __attribute__((aligned(4096)));


uintptr_t gpu_job_scratch(void)
{
	return ((uintptr_t)gpujob_pages + 4095u) & ~(uintptr_t)4095u;
}

/* clean + invalidate to the point of coherency, line by line (64-byte lines on the Cortex-A55/A76 cores); the shim runs MMU-off so VA == PA */
void gpu_job_cache_flush(uintptr_t pa, uint32_t len)
{
	/* style-allow: assert pa/len come from the job descriptor gpujob.c checked */
	uintptr_t a = pa & ~(uintptr_t)63, end = pa + len;

	for (; a < end; a += 64)
		__asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
	__asm__ volatile("dsb sy\n\tisb" ::: "memory");
}
#endif

static uint64_t scratch[8192];	/* 64KB, lives in our (later cacheable) image */

static uint64_t ticks_fill(uint32_t c)
{
	uint64_t t = now();
	con_clear(c);
	return now() - t;
}

static uint64_t ticks_mem(void)
{
	/* style-allow: assert no argument; reads the counter */
	uint64_t t = now();
	for (int32_t pass = 0; pass < 16; pass++)
		for (int32_t i = 0; i < 8192; i++)
			scratch[i] = scratch[i] * 3 + i;
	return now() - t;
}

static uint32_t to_us(uint64_t ticks)
{
	return ticks * 10 / 192;	/* 19.2 MHz */
}

void shim_main(uint64_t dtb)
{
	/* style-allow: assert boot orchestration, stages log their refusals */
	/* style-allow: func-len the one boot orchestration: the stage order is what gets reviewed */
	/* The probe is the port's main path on every SoC. It used to run only for
	 * SOC_GS101; a gs201 build fell through to the loader/UFS path below and sat
	 * in its 3-minute delay until the ABL's APC watchdog reset the phone, with no
	 * output anywhere. Its gs101-only register writes are compiled out by the
	 * SOC_GS101 guards inside it (DECON re-arm, PMU CPU prep). */
#if SHIM_PROBE
	bluejay_probe(dtb);
#endif
	struct mmu_info mi = { 0 };	/* mmu_enable can bail before n_l3/sctlr_* are set */

	/* An xnu payload in the ramdisk means: boot it (MMU stays off). */
	stage = "loader";
	con_clear(RED);
	con_str("SHIM", "sweet milestone 4: xnu loader");
	con_skip();
	const char *why = loader_boot(dtb);
	con_str("LOADER", why);
	con_skip();

	/* No payload: probe the internal UFS while the MMU is still off. */
	stage = "ufs";
	test_ufs();
	con_skip();
	/* Keep the probe results on screen (later tests clear it); reset after 3 min. */
	con_str("UFS", "probe done, reset in ~3 min");
	delay_ms(180000);
	reset(20);

	stage = "fill off";
	uint64_t fill_off = ticks_fill(RED);
	uint64_t mem_off = ticks_mem();

	stage = "mmu enable";
	int32_t rc = mmu_enable(&mi, dtb);

	stage = "fill on";
	uint64_t fill_on = rc ? 0 : ticks_fill(RED);
	uint64_t mem_on = rc ? 0 : ticks_mem();
	if (rc)
		con_clear(RED);

	con_str("SHIM", "sweet milestone 3");
	con_skip();
	con_hex2("DTB", "at=", dtb, "magic=", dtb ? __builtin_bswap32(rd32(dtb)) : 0);
	con_hex2("IMAGE", "lo=", mi.img_lo, "hi=", mi.img_hi);
	con_hex2("MMU", "rc=", rc, "l3=", mi.n_l3);
	con_hex("IMAGE in live FDT RAM", mi.img_fdt_confirmed);
	con_hex2("TTBR0", "pa=", mi.ttbr, "pa_hi=", mi.ttbr >> 32);
	con_hex("SCTLR0", mi.sctlr_before);
	con_hex("SCTLR1", mi.sctlr_after);
	con_hex("TCR", rsr("tcr_el1"));
	con_hex2("PARANGE", "mmfr0=", rsr("id_aa64mmfr0_el1") & 0xf, "tg16=", (rsr("id_aa64mmfr0_el1") >> 20) & 0xf);
	con_skip();
	con_hex("PAR img", mmu_probe((uintptr_t)shim_main));
	con_hex("PAR fb", mmu_probe(FB_BASE + 0x1000));
	con_hex("PAR gic", mmu_probe(GICD_BASE));
	con_hex("PAR 12G", mmu_probe(0x300000000UL));
	con_skip();
	con_hex2("FILL us", "off=", to_us(fill_off), "on=", to_us(fill_on));
	con_hex2("MEM us", "off=", to_us(mem_off), "on=", to_us(mem_on));
	con_skip();

	stage = "psci";
	con_hex2("PSCI", "ver=", smc(PSCI_VERSION, 0, 0, 0), "smccc=", smc(SMCCC_VERSION, 0, 0, 0));
	con_skip();
	test_gic();

	stage = "done";
	reset(40);
}
