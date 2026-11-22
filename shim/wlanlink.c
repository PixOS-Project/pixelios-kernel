/*
 * wlanlink.c - the table-driven BCM4389 + PCIe1 power-up interpreter (W3a), see wlanlink.h. Freestanding, no static state (the table is const).
 *
 * Every value it uses comes from out/wlan_seq.h = soc/<vendor>/<soc>/wlan_seq.json (gs101; gs201 =
 * cheetah, S00 to S27 only) (tools/gen_wlan_seq.py [--soc gs201], cites per row in the JSON).
 * This file adds an INDEPENDENT allowlist (w32_allowed: blocks, offsets, pin masks), so a corrupted
 * table or index cannot write anywhere else, and the runtime rules:
 *  - a block (PMA, PCS, ELBI, IA, DBI, ATU, CFG) is touched only after its probe row (a fault-guarded READ) succeeded in this run (docs/research/29 section 14: first unreadable => stop);
 *  - rows are executed in table order, the run stops at the first failing row, the teardown always runs for the steps that were started;
 *  - delays are bounded (<= 250 ms), polls are bounded by count AND by the counter.
 * Window sizes: GPP14/GPH2 banks = CON..PUDPDN (+0x00..+0x14, pinctrl-exynos-arm64.c:47-50), PMA 0x2000, PCS 0x1000, ELBI 0x2000, I/A 0x1000, DBI window 0x1000 (gs101-pcie.dtsi:57-63), ATU 0x1000 (DBI + 0x300000, pcie-designware.h:202, inside the 0x301000 DBI reg of gs101-pcie.dtsi:60), CFG 0x2000 (the 'config' reg, gs101-pcie.dtsi:62).
 */
#include <stdint.h>
#include "console.h"
#include "ramlog.h"
#include "pstore.h"
#include "wlansmc.h"
#include "wlanlink.h"

/* Where WLAN_EN lives (generated board_config.h, soc.json "wlan"): gs101 has its own bank gpp14
 * (WLAN_GPP14 / WLAN_GPP14_EN_PIN); gs201 has WLAN_EN in the PERST bank gph2 (WLAN_GPH2_EN_PIN = 4:
 * pcie,wlan-gpio = <&gph2 4 0x1>, gs201-common.dtsi:375), so its WLAN_EN rows are GPH2 rows and the
 * GPH2 pin set of the allowlist grows by that one pin. */
#if defined(WLAN_GPP14) && defined(WLAN_GPP14_EN_PIN) && !defined(WLAN_GPH2_EN_PIN)
#define WLAN_EN_OWN_BANK	1
#define WLAN_GPH2_EN_PINS	0u
#elif !defined(WLAN_GPP14) && !defined(WLAN_GPP14_EN_PIN) && defined(WLAN_GPH2_EN_PIN)
#define WLAN_EN_OWN_BANK	0
#define WLAN_GPH2_EN_PINS	(1u << (unsigned)WLAN_GPH2_EN_PIN)
#endif

#if (SOC_GS101 || SOC_GS201) && defined(WLAN_LINK_RUN) && defined(WLAN_EN_OWN_BANK) && \
	defined(WLAN_GPH2) && defined(WLAN_PMA) && defined(WLAN_PCS) && defined(WLAN_ELBI) && \
	defined(WLAN_IA) && defined(WLAN_DBI) && defined(WLAN_ATU) && defined(WLAN_CFG) && \
	defined(WLAN_MEM) && defined(WLAN_PMU_ALIVE) && defined(WLAN_GPH2_PERST_PIN)

#include "wlan_seq.h"

/* the new blocks: S26 ATU/CFG, S29 MEM: ATU is the DBI window's iATU part (pcie-designware.h:202 DEFAULT_DBI_ATU_OFFSET = 0x3 << 20), CFG is the pcie_1 'config' reg (gs101-pcie.dtsi:62), pinned apart from soc.json */
_Static_assert(WLAN_ATU == WLAN_DBI + 0x300000u, "WLAN_ATU must be WLAN_DBI + 0x300000");
_Static_assert(WLAN_CFG == 0x60FFE000UL, "WLAN_CFG must be the pcie_1 config window 0x60FFE000");
_Static_assert(WLAN_MEM == 0x60000000UL, "WLAN_MEM must be the pcie_1 MEM range start 0x60000000 (BAR0, read-only; the exact offsets per BAR0 window are in mem_ok)");

#ifndef WLAN_LINK_N
#define WLAN_LINK_N	WLAN_SEQ_DEFAULT_N
#endif
_Static_assert(WLAN_LINK_N <= WLAN_SEQ_LAST, "--wlan-link=N: N beyond the last step of the table");

#define DELAY_MAX_US	250000ull
#define POLL_CAP	20000u
#define ST_OK		0
#define ST_TIMEOUT	1
#define ST_FAULT	2
#define ST_REFUSED	3
/* kept in `probed` too: set by the S34 powerctl log row (a & 16) when ExtPwrStatus bit 17 and
 * PowerOnRequest bit 9 are both set (observed run w3a-n34: 0x00030300); the SRPWR request row (a
 * & 32) is then skipped, no write */
#define SRP_UP		(1u << 30)
/* kept in `probed` too: set by the S35 coreinfo log row (a & 64) when it is not a dead read and
 * shows ROM banks (DHD rev < 12 mask 0x3E0; observed run w3a-n35: 0x00000115); the bankidx write
 * and its read-back wait (MEM 0x10) are then skipped, no write: memw_ok refuses bankidx with nrb
 * != 0 anyway and S36 does not need a bank */
#define BANK_ROM	(1u << 29)
#define EOT_SEEN	(1u << 31)	/* kept in the run's `probed` word (bits 0..7 are block probes): set when an EROM dump row read the EOT dword 0xF */

__attribute__((noipa)) static unsigned put_txt(char *dst, unsigned cap, unsigned pos, const char *s)
{
	while (*s && pos + 1 < cap)
		dst[pos++] = *s++;
	return pos;
}

__attribute__((noipa)) static unsigned put_dec(char *dst, unsigned cap, unsigned pos, uint32_t v)
{
	char t[10];
	unsigned n = 0;

	t[n++] = (char)('0' + v % 10u);
	v /= 10u;
	for (unsigned i = 1; i < sizeof(t) && v; i++) {
		t[n++] = (char)('0' + v % 10u);
		v /= 10u;
	}
	while (n && pos + 1 < cap)
		dst[pos++] = t[--n];
	return pos;
}

__attribute__((noipa)) static unsigned put_hex(char *dst, unsigned cap, unsigned pos, uint32_t v, unsigned digits)
{
	for (unsigned i = 0; i < digits && pos + 1 < cap; i++) {
		unsigned d = (v >> (4 * (digits - 1 - i))) & 0xfu;

		dst[pos++] = (char)(d < 10 ? '0' + d : 'A' + d - 10);
	}
	return pos;
}

static void emit(char *buf, uint32_t pos)
{
	/* style-allow: assert body pinned by the boot-safety audit */
	if (pos >= RAMLOG_LINE_MAX)
		pos = RAMLOG_LINE_MAX - 1;
	buf[pos] = 0;
	con_str("WLAN", buf);
#ifdef WLAN_LINK_SLOWLOG
	/* diagnostic: let the USB console drain before the next bus access */
	wait_ticks(counter_freq() / 5);
#endif
}

/* "LINK <pfx><nn> <what>" with an optional "row=<i>" and "rd=0x.." tail */
static void step_line(char pfx, uint32_t n, const char *what, int32_t have_row, uint32_t row,
	int32_t have_rd, uint32_t rd, int32_t have_rows, uint32_t rows)
{
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	char line[RAMLOG_LINE_MAX];
	uint32_t p = put_txt(line, sizeof(line), 0, "LINK ");

	line[p++] = pfx;
	p = put_dec(line, sizeof(line), p, n / 10u);
	p = put_dec(line, sizeof(line), p, n % 10u);
	if (what[0]) {
		p = put_txt(line, sizeof(line), p, " ");
		p = put_txt(line, sizeof(line), p, what);
	}
	if (have_rows) {
		p = put_txt(line, sizeof(line), p, " rows=");
		p = put_dec(line, sizeof(line), p, rows);
	}
	if (have_row) {
		p = put_txt(line, sizeof(line), p, " row=");
		p = put_dec(line, sizeof(line), p, row);
	}
	if (have_rd) {
		p = put_txt(line, sizeof(line), p, " rd=0x");
		p = put_hex(line, sizeof(line), p, rd, 8);
	}
	emit(line, p);
}

static const char *st_name(int32_t st)
{
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	if (st == ST_OK)
		return "ok";
	if (st == ST_TIMEOUT)
		return "timeout";
	if (st == ST_REFUSED)
		return "refused";
	return "fault";
}

/* ---- the table ---- */
static int32_t get_row(uint32_t idx, int32_t tear, struct wlan_row *o)
{
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	if (tear ? idx >= WLAN_SEQ_NTEAR : idx >= WLAN_SEQ_NROWS)
		return 0;
	o->step = tear ? wlan_tear[idx].step : wlan_rows[idx].step;
	o->kind = tear ? wlan_tear[idx].kind : wlan_rows[idx].kind;
	o->blk = tear ? wlan_tear[idx].blk : wlan_rows[idx].blk;
	o->off = tear ? wlan_tear[idx].off : wlan_rows[idx].off;
	o->mask = tear ? wlan_tear[idx].mask : wlan_rows[idx].mask;
	o->val = tear ? wlan_tear[idx].val : wlan_rows[idx].val;
	o->a = tear ? wlan_tear[idx].a : wlan_rows[idx].a;
	o->b = tear ? wlan_tear[idx].b : wlan_rows[idx].b;
	return 1;
}

/* ---- blocks ---- */
static uintptr_t base_of(uint32_t blk)
{
	/* style-allow: assert body pinned by the boot-safety audit */
#if WLAN_EN_OWN_BANK
	if (blk == WLB_GPP14)
		return WLAN_GPP14;
#endif
	if (blk == WLB_GPH2)
		return WLAN_GPH2;
	if (blk == WLB_PMA)
		return WLAN_PMA;
	if (blk == WLB_PCS)
		return WLAN_PCS;
	if (blk == WLB_ELBI)
		return WLAN_ELBI;
	if (blk == WLB_IA)
		return WLAN_IA;
	if (blk == WLB_DBI)
		return WLAN_DBI;
	if (blk == WLB_PMU)
		return WLAN_PMU_ALIVE;
	if (blk == WLB_ATU)
		return WLAN_ATU;
	if (blk == WLB_CFG)
		return WLAN_CFG;
	if (blk == WLB_MEM)
		return WLAN_MEM;
	return 0;
}

static uint32_t size_of(uint32_t blk)
{
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	if (blk == WLB_GPP14 || blk == WLB_GPH2)
		return 0x18u;
	if (blk == WLB_PMA || blk == WLB_ELBI || blk == WLB_CFG)
		return 0x2000u;
	if (blk == WLB_PCS || blk == WLB_IA || blk == WLB_DBI || blk == WLB_ATU || blk == WLB_MEM)
		return 0x1000u;
	if (blk == WLB_PMU)
		return 0x4000u;
	return 0u;
}

/* the blocks that may only be touched after their probe read worked */
static uint32_t need_probe(uint32_t blk)
{
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	return (blk == WLB_PMA || blk == WLB_PCS || blk == WLB_ELBI || blk == WLB_IA || blk == WLB_DBI || blk == WLB_ATU || blk == WLB_CFG || blk == WLB_MEM) ? 1u << blk : 0u;
}

static uintptr_t pa_of(uint32_t blk, uint32_t off)
{
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	uintptr_t b = base_of(blk);

	if (!b || (off & 3u) || off >= size_of(blk))
		return 0;
	return b + off;
}

/* The BAR0 read allowlist per window (the LIVE cfg 0x80, read by r32 first), exact: 0x18000000 ChipCommon: S30 chip id, S31 eromptr 0xFC / clk_ctl_st 0x1E0 / capabilities_ext 0xAC (research 37); 0x18105000 the EROM page: dwords below
 * 0xE00 = ER_REMAPCONTROL (aidmp.h, review 13 M1); S33 (research 38 s.3): 0x18012000 the PMU core: pmucontrol 0x600, pmucapabilities 0x604, pmustatus 0x608, min_res_mask 0x618, max_res_mask 0x61C; 0x18120000 ARM CA7 wrapper and 0x18126000 SYS_MEM wrapper:
 * IOCTL 0x408, RESET_CTL 0x800, RESET_ST 0x804 (never 0x400/0x404 ioctrlset/clear, 0x500, 0x808/0x80C); S34-S36 (research 40 s.5): 0x18001000 the PCIe core page: powerctl 0x1E8; 0x18026000 SYS_MEM core: coreinfo 0x000, bankidx 0x010, bankinfo 0x040.
 * Any other window or offset refuses. noipa: the object audit evaluates the compiled function. */
__attribute__((noipa)) static int mem_ok(uint32_t win, uint32_t off)
{
	if (win == 0x18105000u)
		return off < 0xE00u;
	if (win == 0x18000000u)
		return off == 0u || off == 0xACu || off == 0xFCu || off == 0x1E0u;
	if (win == 0x18012000u)
		return off == 0x600u || off == 0x604u || off == 0x608u || off == 0x618u || off == 0x61Cu;
	if (win == 0x18120000u || win == 0x18126000u)
		return off == 0x408u || off == 0x800u || off == 0x804u;
	if (win == 0x18001000u)
		return off == 0x1E8u;
	if (win == 0x18026000u)
		return off == 0u || off == 0x10u || off == 0x40u;
	return 0;
}

/* The BAR0 WRITE allowlist (research 40 s.5): exact (window, offset, old -> new, predecessor) tuples, nothing else is writable behind BAR0. win = the live cfg 0x80, old = the live register, pred = the live companion register
 * memw_pred() names (IOCTL for RESET_CTL, RESET_CTL for IOCTL, coreinfo for bankidx). The reset sequence of Broadcom _ai_core_reset(bits, resetbits) (aiutils.c:1242-1325): RESET_CTL := 1, IOCTL := bits | resetbits | FGC 0x2 | CLK 0x1, RESET_CTL := 0,
 * IOCTL := bits | CLK; `want` is the IOCTL value of the middle step: SYS_MEM wrapper 0x3 (bits = resetbits = 0), ARM CA7 wrapper 0x23 (CPUHALT 0x20 twice, SICF_CPUHALT dhd_pcie.c:10125). noipa: the object audit evaluates the compiled function. */
__attribute__((noipa)) static int memw_ok(uint32_t win, uint32_t off, uint32_t old, uint32_t v, uint32_t pred)
{
	uint32_t want;

	if (win == 0x18001000u)		/* SRPWR domain 1 request: only bit 0x200 of powerctl (no-op if already set), nothing else, not on a dead read, only when PowerDomain id [31:28] != 0 (si_srpwr_cap; review 16 finding 2) */
		return off == 0x1E8u && old != 0xFFFFFFFFu && (old & 0xF0000000u) != 0u && v == (old | 0x200u);
	if (win == 0x18126000u || win == 0x18120000u) {
		want = win == 0x18126000u ? 0x3u : 0x23u;
		if (off == 0x800u)	/* pred = IOCTL: the assert is always fine, the release only after the IOCTL write of the sequence */
			return v == 1u || (v == 0u && (pred & 0x3FFFu) == want);
		if (off == 0x408u)	/* pred = RESET_CTL, old = IOCTL: FGC|CLK only while in reset, the final value only after the release */
			return (v == want && (pred & 1u) == 1u) || (v == (want & ~0x2u) && (pred & 1u) == 0u && (old & 0x3FFFu) == want);
		return 0;
	}
	if (win == 0x18026000u)		/* bankidx := 0 only with a live coreinfo that is not a dead read, has no ROM bank (nrb = 0) and at least one RAM bank */
		return off == 0x10u && v == 0u && pred != 0xFFFFFFFFu && (pred & 0x3E0u) == 0u && (pred & 0x1Fu) != 0u;
	return 0;
}

/* the companion register memw_ok needs for a BAR0 write at off (0xFFFFFFFF: none) */
__attribute__((noipa)) static uint32_t memw_pred(uint32_t off)
{
	if (off == 0x800u)
		return 0x408u;
	if (off == 0x408u)
		return 0x800u;
	if (off == 0x10u)
		return 0u;
	return 0xFFFFFFFFu;
}

__attribute__((noipa)) static int r32(unsigned blk, uint32_t off, uint32_t *v)
{
	uintptr_t pa = pa_of(blk, off);

	if (!pa)
		return 0;
	if (blk == WLB_CFG && off >= 0x1000u)	/* PCIe config space is 4 KiB (linux/pci_regs.h:30 PCI_CFG_SPACE_EXP_SIZE); the window is 8 KiB, bit 12 is not a config register */
		return 0;
	if (blk == WLB_PMU && off != 0x3EC0u && off != 0x3EC4u)	/* the only PMU words this file reads */
		return 0;
	if (blk == WLB_MEM) {		/* BAR0 reads, decided by the LIVE BAR0 window (cfg 0x80, read first): the exact offsets per window are in mem_ok (S30-S36); any other window or offset refuses. Only while region 1 reads enabled and the EP Command reads MEM-only (an unmapped window could stall the bus) */
		uint32_t cr2 = 0, cmd = 0, win = 0, r1[4] = { 1, 1, 1, 1 };

		if (!try_read32(WLAN_CFG + 0x80u, &win) || !mem_ok(win, off) || !try_read32(WLAN_ATU + 0x204u, &cr2) || cr2 != 0x80000000u || !try_read32(WLAN_CFG + 4u, &cmd) || (cmd & 0xFFFFu) != 0x0002u)
			return 0;
		/* review 10 L1: the window itself (RC-local reads, no TLP): type MEM, base, limit, target as programmed by S29 */
		if (!try_read32(WLAN_ATU + 0x200u, &r1[0]) || !try_read32(WLAN_ATU + 0x208u, &r1[1]) || !try_read32(WLAN_ATU + 0x210u, &r1[2]) || !try_read32(WLAN_ATU + 0x214u, &r1[3]) ||
		    r1[0] != 0u || r1[1] != 0x60000000u || r1[2] != 0x6000FFFFu || r1[3] != 0x60000000u)
			return 0;
	}
	return try_read32(pa, v);
}

/* review 10 M1: config space is 4 KiB; w32 refuses an offset above it BEFORE its old-value read. BAR0 (MEM) is written only from S34 (research 40) and only through memw_ok: w32 never reads a MEM old value with try_read32 (r32 guards it) */
static int32_t w32_blk_ok(uint32_t blk, uint32_t off)
{
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	return !(blk == WLB_CFG && off >= 0x1000u);
}

/* ---- the independent write allowlist ---- */
static uint32_t gpio_field_mask(uint32_t off, unsigned pins)
{
	uint32_t m = 0, w;

	if (off == 0x00u || off == 0x08u || off == 0x0cu || off == 0x14u)
		w = 4u;
	else if (off == 0x04u)
		w = 1u;
	else if (off == 0x10u)
		w = 2u;
	else
		return 0;
	for (unsigned pin = 0; pin < 8u; pin++)
		if (pins & (1u << pin))
			m |= ((1u << w) - 1u) << (pin * w);
	return m;
}

static int32_t elbi_ok(uint32_t off)
{
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	return off == 0x054u || off == 0x080u || off == 0x388u || off == 0x3a0u || off == 0x3a4u || off == 0x3a8u || off == 0x3bcu || off == 0x474u || off == 0x1078u ||
	       off == 0x1400u || off == 0x1404u || off == 0x1408u;
}

/* The live register state the stateful allowlist rules need (read by ctx_read, guarded; an unreadable word reads as "not ready" so only the restores pass): cmd = EP Command dword (CFG rows),
 * bar0 = EP BAR0 low dword (CFG rows), r1ok = ATU region 1 LOWER_BASE / LIMIT / LOWER_TARGET hold the S29 values (ATU rows). */
struct w32_ctx {
	uint32_t cmd, bar0;
	int r1ok;
	int tear;	/* the row is a teardown row (set by w32; forward rows keep the strict S29 / S32 rules) */
	uint32_t win, pred;	/* BAR0 (MEM) rows: the live window select cfg 0x80 and the live companion register (memw_pred), 0 otherwise (set by w32) */
};

/* ATU outbound regions (rc.h:286-300): region 0 = the seven registers of S26 (research 31 s.2.2; reset values observed in run w3a-n25), region 1 (S29, research 36 s.2) = exactly 0x204/0x208/0x210/0x214
 * with the S29 values or the reset values; the region 1 ENABLE only once base, limit and target hold the S29 values; never 0x200/0x20C/0x218, never above 0x218; a full-word write only */
static int32_t atu_ok(uint32_t off, uint32_t v, int32_t r1ok)
{
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	return (off == 0x000u && (v == 0x4u || v == 0u)) || (off == 0x004u && (v == 0x80000000u || v == 0u)) || (off == 0x008u && (v == (uint32_t)WLAN_CFG || v == 0u)) ||
	       (off == 0x00cu && v == 0u) || (off == 0x010u && (v == (uint32_t)WLAN_CFG + 0x1fffu || v == 0xfffu)) || (off == 0x014u && (v == 0x01000000u || v == 0u)) || (off == 0x018u && v == 0u) ||
	       (off == 0x204u && (v == 0u || (v == 0x80000000u && r1ok))) || (off == 0x208u && (v == 0x60000000u || v == 0u)) || (off == 0x210u && (v == 0x6000FFFFu || v == 0xfffu)) || (off == 0x214u && (v == 0x60000000u || v == 0u));
}

/* Endpoint config through the CFG window. S29 (research 36): Command 0x04 takes exactly 0 (from any state) or 0x2 = MEM only (never MASTER/IO, no status bits) and only from Command low half 0 with BAR0 low
 * at the S28 assignment; PCI_BAR0_WIN 0x80 takes 0x18001000 in a TEARDOWN row from any state (the restore of the observed original) and in a forward row only from 0x18126000 (S34, see below), 0x18000000 only from 0x18001000 (S29), or in a TEARDOWN row also from 0x18105000 / 0x18000000 (the S32 restore), or 0x18105000 (S32, research 37
 * s.9.1: the EROM page observed in run w3a-n31) only from 0x18000000 in a forward row while Command reads MEM-only and BAR0 low holds the S28 assignment; S33 (research 38): the chain 0x18105000 -> 0x18012000 (PMU) -> 0x18120000 (ARM CA7 wrapper) -> 0x18126000 (SYS_MEM wrapper)
 * -> 0x18026000 (SYS_MEM core), each only from its predecessor in a forward row (same Command / BAR0 state), and the teardown restore to 0x18000000 from any of them; S34-S36 (research 40 s.5): the chain after the S33 trim 0x18126000 -> 0x18001000 (PCIe core page, powerctl)
 * -> 0x18126000 -> 0x18026000 -> 0x18120000 (ARM CA7 wrapper), each only from its predecessor, in a forward row (0x18001000 is also the teardown's observed original, from any state); nothing else (never 0x88, never 0x20-0x24).
 * S28 (research 33): the BARs 0x10/0x14/0x18/0x1C, a full-word write, and only these transitions: the observed original (low 0x4, high 0)
 * from ANY state (the restore, even if Command is not 0); otherwise Command (cmd) must have MEM/IO decode off, and all ones only from the original, the assigned address only for the low half and only from
 * the original. Linux sizes with decode off too (probe.c:188-191). */
static int cfg_ok(uint32_t off, uint32_t old, uint32_t v, const struct w32_ctx *c)
{
	int lo = (off == 0x10u || off == 0x18u), hi = (off == 0x14u || off == 0x1cu);

	if (off == 0x04u)
		return v == 0u || (v == 0x2u && (old & 0xFFFFu) == 0u && c->bar0 == 0x60000004u);
	if (off == 0x80u)
		return (v == 0x18001000u && (c->tear || (old == 0x18126000u && (c->cmd & 0xFFFFu) == 0x0002u && c->bar0 == 0x60000004u))) ||
		       (v == 0x18000000u && (old == 0x18001000u || (c->tear && (old == 0x18105000u || old == 0x18000000u || old == 0x18012000u || old == 0x18120000u || old == 0x18126000u || old == 0x18026000u)))) ||
		       (v == 0x18105000u && !c->tear && old == 0x18000000u && (c->cmd & 0xFFFFu) == 0x0002u && c->bar0 == 0x60000004u) ||
		       (!c->tear && (c->cmd & 0xFFFFu) == 0x0002u && c->bar0 == 0x60000004u &&
			((v == 0x18012000u && old == 0x18105000u) || (v == 0x18120000u && old == 0x18012000u) || (v == 0x18126000u && old == 0x18120000u) || (v == 0x18126000u && old == 0x18001000u) ||
			 (v == 0x18026000u && old == 0x18126000u) || (v == 0x18120000u && old == 0x18026000u)));
	if (!lo && !hi)
		return 0;
	if (v == (lo ? 0x4u : 0u))
		return 1;
	if ((c->cmd & 0xFFFFu) != 0u)
		return 0;
	if (v == 0xFFFFFFFFu)
		return old == (lo ? 0x4u : 0u);
	return lo && old == 0x4u && v == (off == 0x10u ? 0x60000004u : 0x60400004u);
}

/* v may differ from old only inside mask; pa must be inside one of the writable windows, with the per-block rules. c = the live state (ctx_read). */
static int32_t w32_allowed(uintptr_t pa, uint32_t mask, uint32_t old, uint32_t v,
	const struct w32_ctx *c)
{
	/* style-allow: assert body pinned by the boot-safety audit */
	if (((old ^ v) & ~mask) != 0u)
		return 0;
#if WLAN_EN_OWN_BANK
	if (pa >= WLAN_GPP14 && pa < WLAN_GPP14 + 0x18u)
		return (mask & ~gpio_field_mask((uint32_t)(pa - WLAN_GPP14),
			1u << (uint32_t)WLAN_GPP14_EN_PIN)) == 0u && mask != 0u;
#endif
	/* PERST, CLKREQ (pin 1) and, on gs201 only, WLAN_EN (WLAN_GPH2_EN_PINS; 0 on gs101) */
	if (pa >= WLAN_GPH2 && pa < WLAN_GPH2 + 0x18u)
		return (mask & ~gpio_field_mask((uint32_t)(pa - WLAN_GPH2),
			(1u << (uint32_t)WLAN_GPH2_PERST_PIN) | 2u | WLAN_GPH2_EN_PINS)) == 0u &&
			mask != 0u;
	if (pa >= WLAN_PMA && pa < WLAN_PMA + 0x2000u)
		return !(pa & 3u);
	if (pa >= WLAN_PCS && pa < WLAN_PCS + 0x1000u)
		return !(pa & 3u);
	if (pa >= WLAN_IA && pa < WLAN_IA + 0x180u)
		return !(pa & 3u);
	if (pa >= WLAN_ELBI && pa < WLAN_ELBI + 0x2000u)
		return elbi_ok((uint32_t)(pa - WLAN_ELBI));
	if (pa == WLAN_DBI + 0x890u)
		return 1;
	if (pa >= WLAN_ATU && pa < WLAN_ATU + 0x1000u)
		return mask == 0xFFFFFFFFu && atu_ok((uint32_t)(pa - WLAN_ATU), v, c->r1ok);
	if (pa >= WLAN_CFG && pa < WLAN_CFG + 0x1000u)
		return mask == 0xFFFFFFFFu && cfg_ok((uint32_t)(pa - WLAN_CFG), old, v, c);
	if (pa >= WLAN_MEM && pa < WLAN_MEM + 0x1000u)
		return !c->tear && memw_ok(c->win, (uint32_t)(pa - WLAN_MEM), old, v, c->pred);
	return 0;
}

/* The guarded reads behind the stateful rules. CFG rows: Command (0xFFFF = unreadable: only the restores pass) and BAR0 low (0xFFFFFFFF = unreadable); ATU rows: region 1 base / limit / target. Other blocks read nothing. */
__attribute__((noipa)) static void ctx_read(unsigned blk, struct w32_ctx *c)
{
	uint32_t lb = 0, lim = 0, lt = 0, cr1 = 1, ub = 1, ut = 1;

	c->cmd = 0xFFFFu;
	c->bar0 = 0xFFFFFFFFu;
	c->r1ok = 0;
	if (blk == WLB_CFG) {
		if (!try_read32(WLAN_CFG + 4u, &c->cmd))
			c->cmd = 0xFFFFu;
		if (!try_read32(WLAN_CFG + 0x10u, &c->bar0))
			c->bar0 = 0xFFFFFFFFu;
	}
	if (blk == WLB_ATU)
		c->r1ok = try_read32(WLAN_ATU + 0x208u, &lb) && try_read32(WLAN_ATU + 0x210u, &lim) && try_read32(WLAN_ATU + 0x214u, &lt) && lb == 0x60000000u && lim == 0x6000FFFFu && lt == 0x60000000u &&
			  /* review 10 L2: CR1 (TYPE = MEM), UPPER_BASE and UPPER_TARGET must be 0 too (observed 0 at reset, n28c R27 rows 343/346/349) */
			  try_read32(WLAN_ATU + 0x200u, &cr1) && try_read32(WLAN_ATU + 0x20Cu, &ub) && try_read32(WLAN_ATU + 0x218u, &ut) && cr1 == 0u && ub == 0u && ut == 0u;
}

/* The ONLY writer: the row (kind, block, offset, mask, value) comes from the const table by index; GPIO / RMW rows read-modify-write the masked bits, full writes just write. noipa +
 * noinline-by-symbol: the one try_write32 call site lives here and the object audit checks the compiled compare constants. 0 = written, -1 = fault, -2 = refused (nothing written). */
__attribute__((noipa)) static int w32(unsigned idx, int tear)
{
	struct wlan_row r;
	uintptr_t pa;
	uint32_t old = 0, v;
	struct w32_ctx c;

	if (!get_row(idx, tear, &r))
		return -2;
	if (r.kind != WLK_GPIO_DAT && r.kind != WLK_GPIO_CON && r.kind != WLK_MMIO_RMW && r.kind != WLK_MMIO_WRITE)
		return -2;
	if (!tear && r.step > WLAN_LINK_N)
		return -2;
	if (r.kind == WLK_MMIO_WRITE && r.mask != 0xFFFFFFFFu)	/* a full write has no old value to check the mask rule against: only whole-word rows */
		return -2;
	if (!w32_blk_ok(r.blk, r.off))
		return -2;
	pa = pa_of(r.blk, r.off);
	if (!pa)
		return -2;
	if (r.blk == WLB_MEM || (r.kind == WLK_MMIO_WRITE && r.blk != WLB_CFG)) {	/* BAR0: the old value comes below, through r32 (guarded), never from a raw read */
		old = r.val;
	} else if (!try_read32(pa, &old)) {		/* CFG writes check the real old value (BAR transitions) */
		return -1;
	}
	ctx_read(r.blk, &c);
	c.tear = tear;				/* Command / BAR0 (CFG rows) or region 1 (ATU rows); unreadable = not ready, only the restores pass */
	c.win = c.pred = 0u;
	if (r.blk == WLB_MEM) {			/* research 40 s.5: the live window select, the live old value and the live companion register, all by r32 (region 1, Command and mem_ok guards); an unreadable or off-list word refuses, nothing written */
		uint32_t pr = memw_pred(r.off);

		if (tear || !try_read32(WLAN_CFG + 0x80u, &c.win) || !r32(WLB_MEM, r.off, &old) || (pr != 0xFFFFFFFFu && !r32(WLB_MEM, pr, &c.pred)))
			return -2;
	}
	v = (old & ~r.mask) | (r.val & r.mask);
	if (!w32_allowed(pa, r.mask, old, v, &c))
		return -2;
	return try_write32(pa, v) ? 0 : -1;
}

static void delay_us(uint32_t us)
{
	if (us)
		wait_ticks(((uint64_t)counter_freq() * us + 999999u) / 1000000u);	/* round up: delays are minimums (24.576 MHz counter is not a multiple of 1 MHz) */
}

/* poll a read-modify condition: wait_eq (v & mask) == val, wait_mask (v & mask) == mask; b polls (<= POLL_CAP) and the counter both bound it */
static int poll_row(const struct wlan_row *r, uint32_t *rd)
{
	uint64_t f = counter_freq() / 1000000u, t0 = touch_ticks();
	uint64_t lim = f * (uint64_t)r->b * (uint64_t)(r->a ? r->a : 1u) + f * 1000u;

	if (r->a > DELAY_MAX_US || (uint64_t)r->a * (r->b < POLL_CAP ? r->b : POLL_CAP) > 10u * DELAY_MAX_US)	/* total wait <= 2.5 s (watchdog is off) */
		return ST_REFUSED;
	for (unsigned i = 0; i < r->b && i < POLL_CAP; i++) {
		uint32_t v = 0;

		if (!r32(r->blk, r->off, &v))
			return ST_FAULT;
		*rd = v;
		if (r->kind == WLK_WAIT_MASK ? (v & r->mask) == r->mask : (v & r->mask) == r->val)
			return ST_OK;
		if (r->a)
			delay_us(r->a);
		if (touch_ticks() - t0 > lim)
			break;
	}
	return ST_TIMEOUT;
}

/* one row; *probed is the set of blocks whose probe worked */
static int run_row(unsigned idx, int tear, unsigned *probed, uint32_t *rd)
{
	/* style-allow: sized-types audited text (boot-safety pin): a change needs a new review and a
	 * new pin */
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	struct wlan_row r;
	uint32_t v = 0;
	int e, st;

	if (!get_row(idx, tear, &r))
		return ST_REFUSED;
	if (r.blk != WLB_NONE && (need_probe(r.blk) & ~*probed) && !(r.kind == WLK_READ_ONLY && r.a == 1u))
		return ST_REFUSED;		/* a block is touched only after its probe read worked */
	if (r.kind == WLK_DELAY) {
		if (r.a > DELAY_MAX_US)
			return ST_REFUSED;
		delay_us(r.a);
		return ST_OK;
	}
	if (r.kind == WLK_READ_ONLY) {
		if (!r32(r.blk, r.off, &v))
			return ST_FAULT;
		*rd = v;
		if (r.a == 1u)
			*probed |= need_probe(r.blk);
		if (r.a & 2u)		/* log flag (a & 2: a non-probe row whose value is printed) */
			step_line('R', r.step, "", 1, idx, 1, v, 0, 0);
		if (r.a & 4u) {		/* EROM dump row (a & 4): the EOT dword 0xF (observed run w3a-n32: 0-based dword 217, offset 0x364, row 637) ends the dump, wlan_link_run skips the later dump rows; the last row (a & 8) must have seen it, else refused */
			if (v == 0xFu)
				*probed |= EOT_SEEN;
			else if (r.a & 8u)
				return ST_REFUSED;
		}
		/* SRPWR domain 1 already requested and up: not a dead read (all ones) */
		if ((r.a & 16u) && v != 0xFFFFFFFFu && (v & 0x20200u) == 0x20200u)
			*probed |= SRP_UP;
		if ((r.a & 64u) && v != 0xFFFFFFFFu && (v & 0x3E0u) != 0u)
			*probed |= BANK_ROM;
		return ST_OK;
	}
	if (r.kind == WLK_WAIT_EQ || r.kind == WLK_WAIT_MASK) {
		st = poll_row(&r, rd);
		return (st != ST_OK && r.b == 1u) ? (st == ST_TIMEOUT ? ST_REFUSED : st) : st;	/* a one-shot precondition that does not hold is a refusal */
	}
	if (r.kind == WLK_SMC_ISO) {
		if (r.blk != WLB_PMU || r.off != 0x3EC4u || r.mask != 1u)
			return ST_REFUSED;
		e = (r.val & 1u) ? wlan_link_iso_set(rd) : wlan_link_iso_clear(rd);
		return e == 0 ? ST_OK : (e == 1 ? ST_REFUSED : ST_FAULT);
	}
	e = w32(idx, tear);
	if (e == -2)
		return ST_REFUSED;
	if (e)
		return ST_FAULT;
	if (r.kind == WLK_GPIO_DAT || r.kind == WLK_GPIO_CON) {		/* the pin registers read back what was written (output DAT: the latch) */
		if (!r32(r.blk, r.off, &v))
			return ST_FAULT;
		*rd = v;
		if ((v & r.mask) != (r.val & r.mask))
			return ST_FAULT;
	}
	return ST_OK;
}

/* wlan_link_hold(): the hand-over flavor (--wlan-hold). Same chain, same interpreter; ONLY when
 * it ran every step 0..N ok AND N is the S30 step ("the first BAR0 read" in the table's steps:
 * link up, ATU regions 0/1, BAR0/BAR2, Command MEM, cfg 0x80 = 0x18000000) the teardown is
 * skipped and the link is left up for XNU. WLAN_HOLD_STEP is the only typed step number:
 * wlan_seq.json has no named-step constant (checked: out/wlan_seq.h carries only
 * SHA256/NROWS/NTEAR/LAST/DEFAULT_N); the audit pins the step text of 30. Any failure runs the
 * normal teardown. */
#define WLAN_HOLD_STEP	30u

/* the teardown rows of the steps 0..hi, in the table order; returns the number of failed rows.
 * Shared by link_run and wlan_link_release: no row is written that the table does not carry. */
static int link_teardown(unsigned hi, unsigned *probed, uint32_t *rd)
{
	/* style-allow: sized-types audited text (boot-safety pin): a change needs a new review and a
	 * new pin */
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	struct wlan_row r;
	unsigned i;
	int st, tear_bad = 0;

	for (i = 0; i < WLAN_SEQ_NTEAR; i++) {
		if (!get_row(i, 1, &r) || r.step > hi)
			continue;
		if (need_probe(r.blk) & ~*probed)
			/* a block that was never probed was never written (writes need the probe): nothing
			 * to undo there */
			continue;
		st = run_row(i, 1, probed, rd);
		if (st != ST_OK) {
			tear_bad++;
			step_line('T', i + 1u, st_name(st), 0, 0, 1, *rd, 0, 0);
		}
	}
	return tear_bad;
}

static int link_run(int hold, struct wlan_hold *h)
{
	/* style-allow: sized-types audited text (boot-safety pin): a change needs a new review and a
	 * new pin */
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	/* style-allow: func-len one linear step loop, the hold/teardown order is audited */
	char line[RAMLOG_LINE_MAX];
	unsigned probed = 0, hi = 0, started = 0, bad_row = 0, fail_step = 0, nrows = 0, s, i, p;
	uint32_t rd = 0;
	int stopped = ST_OK, st, tear_bad = 0, held;
	struct wlan_row r;

	p = put_txt(line, sizeof(line), 0, "LINK table sha=");
	for (i = 0; i < 16u; i++)
		line[p++] = (WLAN_SEQ_SHA256)[i];
	p = put_txt(line, sizeof(line), p, " rows=");
	p = put_dec(line, sizeof(line), p, WLAN_SEQ_NROWS);
	p = put_txt(line, sizeof(line), p, " N=");
	p = put_dec(line, sizeof(line), p, WLAN_LINK_N);
	emit(line, p);
	if (!counter_freq()) {
		con_str("WLAN", "LINK refused: no timer, nothing written");
		return 2;
	}
	for (s = 0; s <= WLAN_LINK_N; s++) {		/* the plan: every step number 0..N must have rows, else nothing runs */
		nrows = 0;
		for (i = 0; i < WLAN_SEQ_NROWS; i++)
			if (get_row(i, 0, &r) && r.step == s)
				nrows++;
		if (!nrows) {
			step_line('S', s, "refused: UNKNOWN step (no cited rows), nothing written", 0, 0, 0, 0, 0, 0);
			return 2;
		}
	}
	for (s = 0; s <= WLAN_LINK_N && stopped == ST_OK; s++) {
		unsigned done = 0;

		hi = s;
		started = 1;
		step_line('S', s, "start", 0, 0, 0, 0, 0, 0);
		pstore_save();			/* the last line of a hang names the step */
		for (i = 0; i < WLAN_SEQ_NROWS; i++) {
			if (!get_row(i, 0, &r) || r.step != s)
				continue;
			if ((probed & EOT_SEEN) && r.kind == WLK_READ_ONLY && (r.a & 4u))
				continue;		/* after the EOT no further EROM dword is read (reads past it hanging the phone is a GUESS and unlikely: run w3a-n32 was most likely the host --timeout 600 expiring, last usb line at fboot+596 s; review 14 H1) */
			if ((probed & SRP_UP) && r.kind == WLK_MMIO_RMW && (r.a & 32u)) {
				step_line('S', s, "skip: SRPWR request, domain 1 already up (no write)", 1, i, 1,
					rd, 0, 0);
				continue;
			}
			if ((probed & BANK_ROM) && r.blk == WLB_MEM && r.off == 0x10u && (
				r.kind == WLK_MMIO_WRITE || r.kind == WLK_WAIT_EQ)) {
				step_line('S', s, "skip: bankidx select, SYS_MEM has ROM banks (no write)", 1, i,
					1, rd, 0, 0);
				continue;
			}
			st = run_row(i, 0, &probed, &rd);
			if (st != ST_OK) {
				stopped = st;
				bad_row = i;
				fail_step = s;
				break;
			}
			done++;
		}
		if (stopped == ST_OK)
			step_line('S', s, "ok", 0, 0, 1, rd, 1, done);
		else
			step_line('S', s, st_name(stopped), 1, bad_row, 1, rd, 0, 0);
		pstore_save();
	}
	/* the teardown, always, for the steps that were started; best effort, loud. Only a hold run
	 * that completed S30 skips it (held). */
	held = hold && WLAN_LINK_N == WLAN_HOLD_STEP && stopped == ST_OK && hi == WLAN_HOLD_STEP;
	if (held)
		/* the ONLY way the loop below does nothing: every step 0..S30 ran ok and the caller is
		 * wlan_link_hold */
		started = 0;
	if (started)
		tear_bad = link_teardown(hi, &probed, &rd);
	/* only a hold run that skipped the teardown leaves something to release; every hold run
	 * supersedes the previous state */
	if (h) {
		h->on = held;
		h->hi = hi;
		h->probed = probed;
	}
	p = put_txt(line, sizeof(line), 0, "LINK summary reached=S");
	p = put_dec(line, sizeof(line), p, hi / 10u);
	p = put_dec(line, sizeof(line), p, hi % 10u);
	p = put_txt(line, sizeof(line), p, " stopped=");
	p = put_txt(line, sizeof(line), p, stopped == ST_OK ? "none" : st_name(stopped));
	if (stopped != ST_OK) {
		p = put_txt(line, sizeof(line), p, " at=S");
		p = put_dec(line, sizeof(line), p, fail_step / 10u);
		p = put_dec(line, sizeof(line), p, fail_step % 10u);
		p = put_txt(line, sizeof(line), p, " row=");
		p = put_dec(line, sizeof(line), p, bad_row);
	}
	p = put_txt(line, sizeof(line), p,
		held ? " restore=held" : tear_bad ? " restore=FAILED" : " restore=ok");
	emit(line, p);
	if (tear_bad)
		con_str("WLAN", "LINK !!! RESTORE FAILED: module/PHY may be LEFT on; see the T lines, reset the phone");
	pstore_save();
	return (stopped == ST_OK && !tear_bad) ? 0 : 1;
}

int32_t wlan_link_run(void)
{
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	return link_run(0, 0);
}

int wlan_link_hold(struct wlan_hold *h)
{
	/* style-allow: sized-types audited text (boot-safety pin): a change needs a new review and a
	 * new pin */
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	if (WLAN_LINK_N != WLAN_HOLD_STEP) {
		con_str("WLAN", "LINK hold refused: N is not the S30 step, nothing written");
		return 2;
	}
	return link_run(1, h);
}

/* wlan_link_release(): the teardown of a held link (XNU is not coming). Nothing held: returns 2,
 * writes nothing. Else the same T rows as a failed run, then `LINK release restore=ok|FAILED`;
 * returns 0 / 1. */
int wlan_link_release(struct wlan_hold *h)
{
	/* style-allow: sized-types audited text (boot-safety pin): a change needs a new review and a
	 * new pin */
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	char line[RAMLOG_LINE_MAX];
	unsigned p, probed = h->probed;
	uint32_t rd = 0;
	int bad;

	if (!h->on)
		return 2;
	h->on = 0;
	bad = link_teardown(h->hi, &probed, &rd);
	p = put_txt(line, sizeof(line), 0, "LINK release");
	p = put_txt(line, sizeof(line), p, bad ? " restore=FAILED" : " restore=ok");
	emit(line, p);
	pstore_save();
	return bad ? 1 : 0;
}

#else
/* not gs101/gs201 / --wlan-link not built: refuse, nothing written (the strings stay the gs101
 * ones: bluejay objects are byte-identical) */

int32_t wlan_link_run(void)
{
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	con_str("WLAN", "LINK refused: --wlan-link not built or not gs101, nothing written");
	return 2;
}

int wlan_link_hold(struct wlan_hold *h)
{
	/* style-allow: sized-types audited text (boot-safety pin): a change needs a new review and a
	 * new pin */
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	(void)h;
	con_str("WLAN", "LINK hold refused: --wlan-link not built or not gs101, nothing written");
	return 2;
}

int wlan_link_release(struct wlan_hold *h)
{
	/* style-allow: sized-types audited text (boot-safety pin): a change needs a new review and a
	 * new pin */
	/* style-allow: assert audited table interpreter, body pinned by the boot-safety audit */
	(void)h;
	return 2;
}

#endif
