/* wlanlink_gs201_host_test.c - host test of wlanlink.c (--wlan-link) against the gs201 (cheetah) table: soc/google/gs201/wlan_seq.json (S00 to S36) and the cheetah board header,
 * on a fake gs201 SoC. What differs from bluejay and is checked here: WLAN_EN is gph2-4, in the PERST bank (the allowlist must grow by exactly that pin: the GPS pins gph2-2/3 and
 * DEV_WAKE gph2-5 stay untouchable), there is no GPP14 bank, the PMU isolation word is WLAN_PMU_ALIVE + 0x3EC4 (0x18063EC4), the PHY config starts with the six PMA reset-value gates of
 * pcie-exynos-gs201-rc-cal.c, the S00 gates pin the pad fields that S07 changes and the teardown writes back. Built once per step bound N (-DGS201_N, build.sh), the board-independent part of
 * every build:
 *   gcc -O1 -Wall -Wextra -Werror -Wno-unused-function -DWLAN_LINK_RUN -DGS201_N=27 -Iout/gs201 -I. -include out/gs201/board_config.h -o out/wlanlink_gs201_host_test27 wlanlink_gs201_host_test.c
 * Checks: a clean run reaches S<N> with restore=ok and leaves every gph2 register and the isolation word as found; every write is a table row and changes only the fields of pins 0/1/4;
 * PERST never rises before S20; the isolation is set once and cleared after the PHY power-down and before the pins; refusals at S00 (pad state differs, WLAN_EN high, isolation released)
 * write nothing; a PMA reset-value mismatch stops at S10 before any pma_setting write and still tears down; a dropped GPIO write is a fault, never "ok".
 * S28 to S36 (carried over from the gs101 table, the chip side): a fake BCM4389 endpoint (BAR sizing, Command, the BAR0 window, the ChipCommon / EROM / PMU / wrapper / PCIe core / SYS_MEM pages, the
 * same FAKE values as wlanlink_host_test.c, chip id word and eromptr as observed on bluejay); checked: the exact sizing gates (a 32 KiB BAR0 stops S28), the srp skips (domain 1 already up = no
 * powerctl write; ROM banks = no bankidx write) and their non-skip paths, the EROM dump stops at the EOT, every BAR0 write is one of the S34-S36 tuples, and the teardown puts BARs, Command, the window
 * and ATU region 1 back. With -DGS201_HOLD_TEST (N = 30): wlan_link_hold keeps the link up only after a clean run up to the hold step (restore=held), tears down on any failure, wlan_link_release undoes a held link with the
 * table T rows and does nothing when nothing is held. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef GS201_N
#define GS201_N 19
#endif
#define WLAN_LINK_N GS201_N
#include "wlanlink.c"

#if !(SOC_GS201 && defined(WLAN_LINK_RUN) && defined(WLAN_GPH2_EN_PIN) && !defined(WLAN_GPP14))
#error "needs the cheetah board_config.h (out/gs201) and -DWLAN_LINK_RUN"
#endif
_Static_assert(WLAN_SEQ_LAST == 36u && WLAN_SEQ_DEFAULT_N == 19u, "the gs201 table is S00 to S36, default N 19");
/* the S34/S35 srp rows: main's wlanlink.c handles them for every table (no WLAN_SEQ_SRP macro); the N >= 34 cases below check the skips */
_Static_assert(WLAN_LINK_N <= WLAN_SEQ_LAST, "N");

#define EN_PIN	((unsigned)WLAN_GPH2_EN_PIN)
#define PE_PIN	((unsigned)WLAN_GPH2_PERST_PIN)
static const uint32_t gh2_start[6] = { 0x0u, 0x0u, 0x00111101u, 0x0u, 0xAAAu, 0x00111111u };	/* CON, (DAT latch), PUD, DRV, CONPDN, PUDPDN as observed (run cycle-20261119T193303Z) */

/* ---- fake gs201 SoC ---- */
static struct { uint32_t w[6], latch, ext; } gh2;		/* w[0] CON, w[2..5] pads; DAT reads the latch for output pins, ext for inputs */
static uint32_t pma[0x2000 / 4], pcs[0x1000 / 4], elbi[0x2000 / 4], ia[0x1000 / 4], dbi[0x1000 / 4], atu[0x1000 / 4], cfgspace[0x1000 / 4];
static uint32_t iso1, iso0;
static unsigned pll_cnt, cdr_cnt, oc_cnt, l0_cnt, nsave, nl, nev, cfg_unconf;
static uint64_t freq, tick;
static int drop_gpio, unreadable_pma;
/* the fake BCM4389 behind the CFG / MEM windows (S28 to S36; the FAKE values of wlanlink_host_test.c, the chip id word / eromptr / EOT index as observed on bluejay, runs w3a-n30 / n31 / n32) */
static uint32_t bar_sz[2], chipid, cp_powerctl, sm_io, sm_rc, sm_rs, arm_io, arm_rc, arm_rs, sm_coreinfo, sm_bankidx;
static unsigned srpwr_cnt, mem_unready, mem_bad_w, mem_w, erom_past_eot;
static int srp_mode;		/* 0 = bluejay's powerctl 0x00030300 (domain 1 already up, PowerDomain id 0: the request row must be skipped), 1 = id 0x3, domain 1 off: the request is written and the status follows */
static char lines[1600][RAMLOG_LINE_MAX + 8];
enum { EV_W, EV_ISO_SET, EV_ISO_CLR };
static struct { int t; uintptr_t pa; uint32_t old, v; } ev[800];

#define EOT_IDX	217u		/* the EOT dword index observed on bluejay (run w3a-n32) */
uint64_t counter_freq(void) { return freq; }
void wait_ticks(uint64_t t) { tick += t; }
uint64_t touch_ticks(void) { return tick += 3; }
void pstore_save(void) { nsave++; }
void con_str(const char *l, const char *s)
{
	assert(nl < 1600 && strlen(s) < RAMLOG_LINE_MAX);
	snprintf(lines[nl++], sizeof(lines[0]), "%s %s", l, s);
}

static uint32_t dat_read(void)
{
	uint32_t v = 0;

	for (unsigned i = 0; i < 6; i++)
		v |= (((gh2.w[0] >> (4 * i)) & 0xfu) == 1u ? (gh2.latch >> i) & 1u : (gh2.ext >> i) & 1u) << i;
	return v;
}

static uint32_t *cell(uintptr_t pa)
{
	if (pa >= WLAN_PMA && pa < WLAN_PMA + 0x2000) return &pma[(pa - WLAN_PMA) / 4];
	if (pa >= WLAN_PCS && pa < WLAN_PCS + 0x1000) return &pcs[(pa - WLAN_PCS) / 4];
	if (pa >= WLAN_ELBI && pa < WLAN_ELBI + 0x2000) return &elbi[(pa - WLAN_ELBI) / 4];
	if (pa >= WLAN_IA && pa < WLAN_IA + 0x1000) return &ia[(pa - WLAN_IA) / 4];
	if (pa >= WLAN_DBI && pa < WLAN_DBI + 0x1000) return &dbi[(pa - WLAN_DBI) / 4];
	if (pa >= WLAN_ATU && pa < WLAN_ATU + 0x1000) return &atu[(pa - WLAN_ATU) / 4];
	return NULL;
}

static int region0_cfg(void)	/* the CFG window answers only through the enabled CFG0 region (Linux's values) */
{
	return atu[0] == 4u && atu[1] == 0x80000000u && atu[2] == (uint32_t)WLAN_CFG && atu[4] == (uint32_t)WLAN_CFG + 0x1FFFu && atu[5] == 0x01000000u;
}

static int known_win(uint32_t w)
{
	return w == 0x18000000u || w == 0x18105000u || w == 0x18012000u || w == 0x18120000u || w == 0x18126000u || w == 0x18001000u || w == 0x18026000u;
}

/* BAR0 is reachable only while region 1 is the enabled MEM window over BAR0, the EP decodes MEM, BAR0 holds the S28 address and the window points at a page the model knows */
static int mem_ready(void)
{
	return atu[0x200 / 4] == 0u && atu[0x204 / 4] == 0x80000000u && atu[0x208 / 4] == 0x60000000u && atu[0x20C / 4] == 0u && atu[0x210 / 4] == 0x6000FFFFu && atu[0x214 / 4] == 0x60000000u &&
	       atu[0x218 / 4] == 0u && (cfgspace[1] & 0xFFFFu) == 2u && cfgspace[4] == 0x60000004u && known_win(cfgspace[0x80 / 4]);
}

static uint32_t powerctl(void)
{
	if (srp_mode == 0)
		return 0x00030300u;		/* bluejay run w3a-n34 */
	return (cp_powerctl & 0xF00u) | ((cp_powerctl & 0x200u) && srpwr_cnt >= 2u ? 0x20000u : 0u) | 0x30000000u;
}

static uint32_t chip_rd(uint32_t win, uint32_t off)
{
	if (win == 0x18000000u)
		return off == 0u ? chipid : off == 0xFCu ? 0x18105000u : off == 0x1E0u ? 0x00050008u : off == 0xACu ? 0x40u : 0u;
	if (win == 0x18105000u) {
		erom_past_eot += off / 4u > EOT_IDX;
		return off / 4u == EOT_IDX ? 0xFu : off / 4u > EOT_IDX ? 0u : off == 0u ? 0x4BF80001u : 0x11000000u + off / 4u;
	}
	if (win == 0x18012000u)
		return off == 0x604u ? 0x20010028u : off == 0x600u ? 0x100u : off == 0x608u ? 0x2Cu : off == 0x618u ? 0xFFFFu : 0x00FFFFFFu;
	if (win == 0x18120000u)
		return off == 0x408u ? arm_io : off == 0x800u ? arm_rc : arm_rs;
	if (win == 0x18126000u)
		return off == 0x408u ? sm_io : off == 0x800u ? sm_rc : sm_rs;
	if (win == 0x18001000u) {
		if (cp_powerctl & 0x200u)
			srpwr_cnt++;
		return powerctl();
	}
	return off == 0u ? sm_coreinfo : off == 0x10u ? sm_bankidx : 0x7u;	/* SYS_MEM core: coreinfo, bankidx, bankinfo */
}

/* a BAR0 write: only the S34-S36 tuples of the test's own list (independent of memw_ok) change the model; anything else is counted */
static void chip_wr(uint32_t win, uint32_t off, uint32_t v)
{
	mem_w++;
	if (win == 0x18001000u && off == 0x1E8u && srp_mode == 1 && v == (powerctl() | 0x200u))
		cp_powerctl = v & 0xF00u;
	else if (win == 0x18126000u && off == 0x800u && (v == 1u || (v == 0u && sm_io == 3u)))
		sm_rc = v;
	else if (win == 0x18126000u && off == 0x408u && ((v == 3u && sm_rc == 1u) || (v == 1u && sm_rc == 0u && sm_io == 3u)))
		sm_io = v;
	else if (win == 0x18120000u && off == 0x800u && (v == 1u || (v == 0u && arm_io == 0x23u)))
		arm_rc = v;
	else if (win == 0x18120000u && off == 0x408u && ((v == 0x23u && arm_rc == 1u) || (v == 0x21u && arm_rc == 0u && arm_io == 0x23u)))
		arm_io = v;
	else if (win == 0x18026000u && off == 0x10u && v == 0u && (sm_coreinfo & 0x3E0u) == 0u)
		sm_bankidx = v;
	else
		mem_bad_w++;
}

int try_read32(uintptr_t pa, uint32_t *v)
{
	uint32_t *c;

	if (unreadable_pma && pa >= WLAN_PMA && pa < WLAN_PMA + 0x2000)
		return 0;
	if (pa == WLAN_PMU_ALIVE + 0x3EC4) { *v = iso1; return 1; }
	if (pa == WLAN_PMU_ALIVE + 0x3EC0) { *v = iso0; return 1; }
	if (pa >= WLAN_GPH2 && pa < WLAN_GPH2 + 0x18) {
		unsigned o = (unsigned)(pa - WLAN_GPH2) / 4;

		*v = o == 1 ? dat_read() : gh2.w[o];
		return 1;
	}
	if (pa >= WLAN_CFG && pa < WLAN_CFG + 0x2000) {
		if (!region0_cfg()) { cfg_unconf++; return 0; }
		*v = cfgspace[(pa - WLAN_CFG) / 4 % 0x400];
		return 1;
	}
	if (pa >= WLAN_MEM && pa < WLAN_MEM + 0x1000) {
		if (!mem_ready()) { mem_unready++; return 0; }
		*v = chip_rd(cfgspace[0x80 / 4], (uint32_t)(pa - WLAN_MEM));
		return 1;
	}
	c = cell(pa);
	assert(c && "read outside every modelled gs201 block");
	*v = *c;
	if (pa == WLAN_ELBI + 0x2C8 && (elbi[0x54 / 4] & 1u))
		*v = (*v & ~0x3fu) | (++l0_cnt >= 3u ? 0x11u : 0u);
	if (pa == WLAN_PMA + 0x3F0) *v = ++pll_cnt >= 3u ? (*v | 8u) : (*v & ~8u);
	if (pa == WLAN_PMA + 0xE0C) *v = ++cdr_cnt >= 2u ? (*v | 4u) : (*v & ~4u);
	if (pa == WLAN_PMA + 0xDE8) *v = ++oc_cnt >= 4u ? (*v | 0xfu) : (*v & ~0xfu);
	return 1;
}

int try_write32(uintptr_t pa, uint32_t v)
{
	uint32_t *c, old = 0;

	assert(nev < 800);
	if (!(pa >= WLAN_MEM && pa < WLAN_MEM + 0x1000))
		(void)try_read32(pa, &old);
	ev[nev].t = EV_W; ev[nev].pa = pa; ev[nev].old = old; ev[nev].v = v; nev++;
	if (pa >= WLAN_GPH2 && pa < WLAN_GPH2 + 0x18) {
		unsigned o = (unsigned)(pa - WLAN_GPH2) / 4;

		if (drop_gpio)
			return 1;		/* CR-07: accepted and dropped */
		if (o == 1) gh2.latch = v; else gh2.w[o] = v;
		return 1;
	}
	if (pa >= WLAN_CFG && pa < WLAN_CFG + 0x2000) {		/* the BARs model sizing (low: size mask | type 0x4, high: plain), Command low half, the BAR0 window; nothing else is written */
		unsigned o = (unsigned)(pa - WLAN_CFG);

		assert(region0_cfg() && WLAN_LINK_N >= 28 && ((o >= 0x10 && o < 0x20) || o == 0x04 || o == 0x80) && "a CFG write outside the BARs / Command / BAR0 window, or before S28");
		if (o == 0x04)
			cfgspace[1] = (v & 0xFFFFu) | (cfgspace[1] & 0xFFFF0000u);
		else if (o == 0x80)
			cfgspace[o / 4] = v;
		else
			cfgspace[o / 4] = (o & 4u) ? v : ((v & ~(bar_sz[o >= 0x18] - 1u) & 0xFFFFFFF0u) | 4u);
		return 1;
	}
	if (pa >= WLAN_MEM && pa < WLAN_MEM + 0x1000) {
		assert(WLAN_LINK_N >= 34 && "BAR0 is written only from S34");
		if (!mem_ready()) { mem_unready++; return 1; }
		chip_wr(cfgspace[0x80 / 4], (uint32_t)(pa - WLAN_MEM), v);
		return 1;
	}
	c = cell(pa);
	assert(c && "write outside every modelled gs201 block (e.g. the UDBG block)");
	*c = v;
	return 1;
}

int wlan_link_iso_set(uint32_t *rd)
{
	ev[nev].t = EV_ISO_SET; ev[nev].pa = 0; nev++;
	iso1 |= 1u;
	*rd = iso1;
	return 0;
}

int wlan_link_iso_clear(uint32_t *rd)
{
	ev[nev].t = EV_ISO_CLR; ev[nev].pa = 0; nev++;
	iso1 &= ~1u;
	*rd = iso1;
	return 0;
}

static void world(void)
{
	memset(pma, 0, sizeof(pma)); memset(pcs, 0, sizeof(pcs)); memset(elbi, 0, sizeof(elbi)); memset(ia, 0, sizeof(ia)); memset(dbi, 0, sizeof(dbi)); memset(atu, 0, sizeof(atu));
	memset(cfgspace, 0, sizeof(cfgspace));
	pma[0x10 / 4] = 0x55u; pma[0x14 / 4] = 0x51u; pma[0x40 / 4] = 0x50u; pma[0x44 / 4] = 0x0Cu; pma[0x1054 / 4] = 0x77u;	/* gs201-cal.c reset_table (0xD8 = 0x28 comes from S08) */
	atu[0x10 / 4] = 0xFFFu; atu[0x210 / 4] = 0xFFFu;		/* iATU LIMIT reset value (bluejay run w3a-n25; the S26 gates read it) */
	cfgspace[0] = 0x444114E4u; cfgspace[1] = 0x00100000u; cfgspace[2] = 0x02800003u;		/* the BCM4389 answer of cheetah run cycle-20261119T214112Z (R26 rows 327-329) */
	cfgspace[4] = 4u; cfgspace[6] = 4u; cfgspace[0x2C / 4] = 0x438914E4u; cfgspace[0x80 / 4] = 0x18001000u; cfgspace[0x88 / 4] = 0x00080080u; cfgspace[0xBC / 4] = 0x10110000u; cfgspace[0x100 / 4] = 0x13C10001u;	/* R27 */
	bar_sz[0] = 0x10000u; bar_sz[1] = 0x400000u;			/* BAR0 64 KiB, BAR2 4 MiB (bluejay run w3a-n28c; the gs201 S28 gates) */
	chipid = 0x10034389u; cp_powerctl = 0; sm_io = arm_io = 0; sm_rc = arm_rc = 1; sm_rs = arm_rs = 0; sm_coreinfo = 0x00000115u; sm_bankidx = 3u;	/* bluejay runs w3a-n30 / n33 / n35 */
	srpwr_cnt = mem_unready = mem_bad_w = mem_w = erom_past_eot = 0; srp_mode = 0;
	memcpy(gh2.w, gh2_start, sizeof(gh2.w)); gh2.latch = 0; gh2.ext = 0x2u;	/* CON 0, DAT 0x2 (CLKREQ high) */
	iso1 = iso0 = 0;
	pll_cnt = cdr_cnt = oc_cnt = l0_cnt = nsave = nl = nev = cfg_unconf = 0;
	freq = 24576000ull; tick = 1000;
	drop_gpio = unreadable_pma = 0;
}

static int has(const char *s)
{
	for (unsigned i = 0; i < nl; i++)
		if (strstr(lines[i], s))
			return 1;
	return 0;
}

static void fail(int line, const char *e)
{
	fprintf(stderr, "FAIL line %d (N=%d): %s\n", line, WLAN_LINK_N, e);
	for (unsigned i = 0; i < nl; i++)
		fprintf(stderr, "  %s\n", lines[i]);
	exit(1);
}
#define EXPECT(c) do { if (!(c)) fail(__LINE__, #c); } while (0)

static uint32_t pins_mask(uint32_t off)		/* the gph2 fields of pins 0 (PERST), 1 (CLKREQ), 4 (WLAN_EN), computed here independently of wlanlink.c */
{
	uint32_t w = off == 0x4u ? 1u : off == 0x10u ? 2u : 4u, f = (1u << w) - 1u;

	return (f << (PE_PIN * w)) | (f << (1u * w)) | (f << (EN_PIN * w));
}

static unsigned n_writes(void)
{
	unsigned n = 0;

	for (unsigned i = 0; i < nev; i++)
		n += ev[i].t == EV_W;
	return n;
}

static unsigned last_w(uintptr_t lo, uintptr_t hi)	/* 1 + index of the last write into [lo, hi), 0 if none */
{
	unsigned k = 0;

	for (unsigned i = 0; i < nev; i++)
		if (ev[i].t == EV_W && ev[i].pa >= lo && ev[i].pa < hi)
			k = i + 1;
	return k;
}

static unsigned first_ev(int t)
{
	for (unsigned i = 0; i < nev; i++)
		if (ev[i].t == t)
			return i + 1;
	return 0;
}

static unsigned count_ev(int t)
{
	unsigned n = 0;

	for (unsigned i = 0; i < nev; i++)
		n += ev[i].t == t;
	return n;
}

static int wrote(uintptr_t pa, uint32_t mask, uint32_t val)
{
	for (unsigned i = 0; i < nev; i++)
		if (ev[i].t == EV_W && ev[i].pa == pa && (ev[i].v & mask) == val)
			return 1;
	return 0;
}

/* every gph2 write changes only the fields of pins 0/1/4; every write is the register of a table row (forward rows of steps <= N, or teardown rows) */
static void writes_are_rows_and_pins(void)
{
	for (unsigned i = 0; i < nev; i++) {
		int ok = 0;

		if (ev[i].t != EV_W)
			continue;
		if (ev[i].pa >= WLAN_GPH2 && ev[i].pa < WLAN_GPH2 + 0x18)
			EXPECT(((ev[i].old ^ ev[i].v) & ~pins_mask((uint32_t)(ev[i].pa - WLAN_GPH2))) == 0u);
		for (unsigned k = 0; k < WLAN_SEQ_NROWS + WLAN_SEQ_NTEAR && !ok; k++) {
			struct wlan_row r;
			int tear = k >= WLAN_SEQ_NROWS;

			EXPECT(get_row(tear ? k - WLAN_SEQ_NROWS : k, tear, &r));
			ok = (r.kind == WLK_GPIO_DAT || r.kind == WLK_GPIO_CON || r.kind == WLK_MMIO_RMW || r.kind == WLK_MMIO_WRITE) && pa_of(r.blk, r.off) == ev[i].pa && (tear || r.step <= WLAN_LINK_N);
		}
		EXPECT(ok);
	}
}

static void restored(void)	/* the gph2 bank and the isolation word as found; the endpoint BARs / Command / window and ATU region 1 as found (when the CFG window was ever opened) */
{
	EXPECT(gh2.w[0] == gh2_start[0] && (gh2.latch & ((1u << PE_PIN) | (1u << EN_PIN))) == 0u && iso1 == 0u);
	for (unsigned o = 2; o < 6; o++)
		EXPECT(gh2.w[o] == gh2_start[o]);
	EXPECT(cfgspace[4] == 4u && cfgspace[5] == 0u && cfgspace[6] == 4u && cfgspace[7] == 0u && (cfgspace[1] & 0xFFFFu) == 0u && cfgspace[0x80 / 4] == 0x18001000u);
	EXPECT(atu[0x204 / 4] == 0u && atu[0x208 / 4] == 0u && atu[0x210 / 4] == 0xFFFu && atu[0x214 / 4] == 0u && atu[1] == 0u);
}

static int mem_written(uint32_t off)	/* a BAR0 write at off happened */
{
	return last_w(WLAN_MEM + off, WLAN_MEM + off + 4u) != 0u;
}

#ifdef GS201_HOLD_TEST
static int hold_main(void)
{
	struct wlan_hold H = { 1, 7, 7 };
	unsigned nw;

	if (WLAN_LINK_N == WLAN_HOLD_STEP) {		/* a runtime branch (CR-14): both halves are compiled in every hold build */
		/* a clean run up to the hold step: the link is left up (no teardown at all), the state is recorded */
		world();
		EXPECT(wlan_link_hold(&H) == 0 && has("LINK summary reached=S30 stopped=none restore=held") && !has("restore=ok") && !has("LINK T") && !has("!!!"));
		EXPECT(H.on == 1 && H.hi == 30u && iso1 == 1u && mem_ready() && atu[1] == 0x80000000u && cfgspace[0x80 / 4] == 0x18000000u && (gh2.latch & (1u << EN_PIN)) && (gh2.latch & (1u << PE_PIN)));
		writes_are_rows_and_pins();
		nw = n_writes();
		/* XNU did not come: the release runs the table T rows of the started steps and puts everything back */
		EXPECT(wlan_link_release(&H) == 0 && has("LINK release restore=ok") && H.on == 0 && n_writes() > nw);
		writes_are_rows_and_pins();
		restored();
		nw = n_writes();
		EXPECT(wlan_link_release(&H) == 2 && n_writes() == nw);					/* nothing held any more: nothing written */
		/* any failure tears down and holds nothing: a wrong chip id (the S30 gate), a link that never trains, a refused S00 */
		world(); chipid = 0x10034388u;
		EXPECT(wlan_link_hold(&H) == 1 && has("stopped=refused at=S30") && has("restore=ok") && !has("restore=held") && H.on == 0 && !mem_ready());
		restored();
		nw = n_writes();
		EXPECT(wlan_link_release(&H) == 2 && n_writes() == nw);
		world(); bar_sz[0] = 0x8000u;		/* a 32 KiB BAR0: the S28 sizing gate stops it */
		EXPECT(wlan_link_hold(&H) == 1 && has("stopped=refused at=S28") && has("restore=ok") && H.on == 0);
		restored();
		world(); gh2.ext |= 1u << EN_PIN;
		EXPECT(wlan_link_hold(&H) == 1 && has("LINK S00 refused") && n_writes() == 0u && H.on == 0);
		printf("PASS wlanlink_gs201_host_test N=30 HOLD: clean hold leaves the link up (restore=held), release restores, failures tear down and hold nothing\n");
		return 0;
	}
	/* N != S30: refused before anything runs (main's wlan_link_hold leaves the caller's state as it was: start from nothing held) */
	world();
	H.on = 0;
	EXPECT(wlan_link_hold(&H) == 2 && n_writes() == 0u && nev == 0u && has("hold refused") && !has("LINK table") && H.on == 0);
	nw = n_writes();
	EXPECT(wlan_link_release(&H) == 2 && n_writes() == nw);
	printf("PASS wlanlink_gs201_host_test N=%d HOLD: refused at N != 30, nothing written\n", WLAN_LINK_N);
	return 0;
}
#endif

int main(void)
{
	struct w32_ctx c0 = { 0xFFFFu, 0xFFFFFFFFu, 0, 0, 0, 0 };
	char want[96];

	/* the table and the allowlist, statically: no WLAN_EN bank of its own, BAR0 only from S30, BAR0 writes only in the three chip-write steps S34, S35, S36 */
	for (unsigned i = 0; i < WLAN_SEQ_NROWS; i++) {
		struct wlan_row r;

		EXPECT(get_row(i, 0, &r) && r.step <= 36u && r.blk != WLB_GPP14 && (r.blk != WLB_MEM || r.step >= 30u));
		EXPECT(!(r.blk == WLB_MEM && (r.kind == WLK_MMIO_WRITE || r.kind == WLK_MMIO_RMW)) || (r.step >= 34u && r.step <= 36u));
	}
#ifdef GS201_HOLD_TEST
	(void)c0;
	(void)want;
	return hold_main();
#else
	EXPECT(base_of(WLB_GPP14) == 0 && pa_of(WLB_GPP14, 4) == 0 && base_of(WLB_PMU) == WLAN_PMU_ALIVE && WLAN_PMU_PCIE1_ISO == WLAN_PMU_ALIVE + 0x3EC4u);
	EXPECT(w32_allowed(WLAN_GPH2 + 4, 1u << EN_PIN, 0, 1u << EN_PIN, &c0) && w32_allowed(WLAN_GPH2, 0xFu << (4 * EN_PIN), 0, 1u << (4 * EN_PIN), &c0));		/* WLAN_EN DAT / CON */
	EXPECT(w32_allowed(WLAN_GPH2 + 4, 1u << PE_PIN, 0, 1u << PE_PIN, &c0) && w32_allowed(WLAN_GPH2 + 8, 0xF0u, 0, 0x30u, &c0));					/* PERST DAT, CLKREQ PUD */
	for (unsigned pin = 2; pin < 8; pin++) {		/* the GPS pins 2/3 (nstandby, mcu-resp), DEV_WAKE 5 and 6/7: never */
		if (pin == EN_PIN)
			continue;
		EXPECT(!w32_allowed(WLAN_GPH2 + 4, 1u << pin, 0, 1u << pin, &c0) && !w32_allowed(WLAN_GPH2, 0xFu << (4 * pin), 0, 1u << (4 * pin), &c0) &&
		       !w32_allowed(WLAN_GPH2 + 8, 0xFu << (4 * pin), 0, 0, &c0) && !w32_allowed(WLAN_GPH2 + 0x10, 3u << (2 * pin), 0, 0, &c0));
	}
	EXPECT(!w32_allowed(WLAN_GPH2 + 0x18, 1u, 0, 1u, &c0) && !w32_allowed(WLAN_PMU_ALIVE + 0x3EC4, 0xFFFFFFFFu, 0, 1u, &c0) && !w32_allowed(WLAN_GPH2 + 4, 0u, 0, 0, &c0));

	/* 1. the clean run */
	world();
	EXPECT(wlan_link_run() == 0);
	snprintf(want, sizeof want, "LINK summary reached=S%02d stopped=none restore=ok", WLAN_LINK_N);
	EXPECT(has(want) && !has("!!!") && cfg_unconf == 0);
	writes_are_rows_and_pins();
	restored();
	EXPECT(nsave >= 2u * (WLAN_LINK_N + 1u));
	EXPECT(ev[0].t == EV_W && ev[0].pa == WLAN_GPH2 + 4 && ev[1].pa == WLAN_GPH2 && ev[2].pa == WLAN_GPH2 + 4 && ev[3].pa == WLAN_GPH2);	/* S01 PERST DAT, CON; S02 WLAN_EN DAT, CON */
	EXPECT((ev[0].v & (1u << PE_PIN)) == 0 && (ev[2].v & (1u << EN_PIN)) == 0 && ((ev[3].v >> (4 * EN_PIN)) & 0xFu) == 1u);
	EXPECT(wrote(WLAN_GPH2 + 4, 1u << EN_PIN, 1u << EN_PIN));					/* S03: WLAN_EN high */
	EXPECT(count_ev(EV_ISO_SET) == 1u && count_ev(EV_ISO_CLR) == 1u && first_ev(EV_ISO_SET) < first_ev(EV_ISO_CLR));
	EXPECT(first_ev(EV_ISO_CLR) > last_w(WLAN_PMA, WLAN_PMA + 0x2000) && first_ev(EV_ISO_CLR) > last_w(WLAN_PCS, WLAN_PCS + 0x1000));	/* the isolation after the PHY power-down ... */
	EXPECT(first_ev(EV_ISO_CLR) < last_w(WLAN_GPH2, WLAN_GPH2 + 4));					/* ... and before the pins go back to inputs */
#if WLAN_LINK_N < 20
	EXPECT(!wrote(WLAN_GPH2 + 4, 1u << PE_PIN, 1u << PE_PIN));					/* the default run NEVER raises PERST */
#else
	EXPECT(wrote(WLAN_GPH2 + 4, 1u << PE_PIN, 1u << PE_PIN));
#endif
#if WLAN_LINK_N >= 10
	EXPECT(wrote(WLAN_PMA + 0xD8, 0xFFFFFFFFu, 0x28u) && last_w(WLAN_PCS + 0x184, WLAN_PCS + 0x188) > 0);	/* S08 PMA + the gs201 PCS 0x184 */
#endif
#if WLAN_LINK_N >= 23
	EXPECT(wrote(WLAN_ELBI + 0x54, 0xFFFFFFFFu, 1u) && wrote(WLAN_ELBI + 0x54, 0xFFFFFFFFu, 0u));	/* LTSSM on, and off in the teardown */
#endif
#if WLAN_LINK_N >= 26
	EXPECT(has("LINK R26") && wrote(WLAN_ATU + 4, 0xFFFFFFFFu, 0x80000000u) && atu[1] == 0u && atu[0] == 0u && atu[4] == 0xFFFu);	/* region 0 used, then back to the reset values */
#endif
#if WLAN_LINK_N >= 27
	EXPECT(has("LINK R27"));
#endif
#if WLAN_LINK_N >= 28
	EXPECT(wrote(WLAN_CFG + 0x10, 0xFFFFFFFFu, 0xFFFFFFFFu) && wrote(WLAN_CFG + 0x18, 0xFFFFFFFFu, 0x60400004u) && has("rd=0xFFFF0004") && has("rd=0xFFC00004"));	/* sizing + assignment */
#endif
#if WLAN_LINK_N >= 29
	EXPECT(wrote(WLAN_ATU + 0x204, 0xFFFFFFFFu, 0x80000000u) && wrote(WLAN_CFG + 4, 0xFFFFFFFFu, 2u) && !wrote(WLAN_CFG + 4, 4u, 4u));	/* region 1 on, Command MEM, never MASTER */
#endif
#if WLAN_LINK_N >= 30
	EXPECT(has("rd=0x10034389") && mem_unready == 0u);
#endif
#if WLAN_LINK_N >= 32
	EXPECT(has("rd=0x0000000F") && erom_past_eot == 0u);			/* the dump stops at the EOT */
#endif
#if WLAN_LINK_N >= 34
	EXPECT(has("skip: SRPWR request, domain 1 already up (no write)") && !mem_written(0x1E8u));	/* bluejay's powerctl: the request is skipped, nothing written */
#endif
#if WLAN_LINK_N >= 35
	EXPECT(sm_io == 1u && sm_rc == 0u && has("skip: bankidx select, SYS_MEM has ROM banks (no write)") && !mem_written(0x10u));
#endif
#if WLAN_LINK_N >= 36
	EXPECT(arm_io == 0x21u && arm_rc == 0u && has("LINK S36 ok"));
#endif
	EXPECT(n_writes() > 0u && mem_bad_w == 0u);

	/* 2. refusals at S00 write nothing: a pad field differs, WLAN_EN reads high, the isolation is already released */
	world(); gh2.w[2] = 0x00111100u;
	EXPECT(wlan_link_run() != 0 && has("LINK S00 refused") && n_writes() == 0u && count_ev(EV_ISO_SET) == 0u && count_ev(EV_ISO_CLR) == 0u);
	world(); gh2.ext |= 1u << EN_PIN;
	EXPECT(wlan_link_run() != 0 && has("LINK S00 refused") && n_writes() == 0u);
	world(); iso1 = 1u;
	EXPECT(wlan_link_run() != 0 && has("LINK S00 refused") && n_writes() == 0u && count_ev(EV_ISO_SET) == 0u);

	/* 3. dropped GPIO writes (CR-07): a fault at S01, never "ok" */
	world(); drop_gpio = 1;
	EXPECT(wlan_link_run() != 0 && has("LINK S01 fault") && !has(want));

#if WLAN_LINK_N >= 8
	/* 4. the PMA does not answer: stop at S08 before any PMA write; the teardown still runs (the isolation clear) */
	world(); unreadable_pma = 1;
	EXPECT(wlan_link_run() != 0 && has("LINK S08 fault") && last_w(WLAN_PMA, WLAN_PMA + 0x2000) == 0u && count_ev(EV_ISO_CLR) == 1u);
	restored();
#endif
#if WLAN_LINK_N >= 10
	/* 5. a PMA reset value differs: the S10 gate refuses before the PHY config (no pma_setting write, e.g. PMA +0x18), full teardown */
	world(); pma[0x1054 / 4] = 0x76u;
	EXPECT(wlan_link_run() != 0 && has("LINK S10 refused") && !wrote(WLAN_PMA + 0x18, 0xFFFFFFFFu, 0x50u) && has("restore=ok"));
	writes_are_rows_and_pins();
	restored();
#endif
#if WLAN_LINK_N >= 25
	/* 6. iATU region 0 not at its reset value: the S25 gate refuses, S26 never starts, nothing is written to the ATU (not even by the teardown) */
	world(); atu[0x10 / 4] = 0x1FFFu;
	EXPECT(wlan_link_run() != 0 && has("LINK S25 refused") && !has("LINK S26 start") && last_w(WLAN_ATU, WLAN_ATU + 0x1000) == 0u && atu[0x10 / 4] == 0x1FFFu);
	restored();
#endif
#if WLAN_LINK_N >= 28
	/* 7. the S28 exact sizing gate: a 32 KiB BAR0 (sizing read-back 0xFFFF8004) stops S28; the BAR originals and region 0 are restored */
	world(); bar_sz[0] = 0x8000u;
	EXPECT(wlan_link_run() != 0 && has("LINK S28 refused") && !has("LINK S29 start") && has("restore=ok") && !wrote(WLAN_CFG + 0x10, 0xFFFFFFFFu, 0x60000004u));
	writes_are_rows_and_pins();
	restored();
	/* 8. a 2 MiB BAR2 (0xFFE00004): the same */
	world(); bar_sz[1] = 0x200000u;
	EXPECT(wlan_link_run() != 0 && has("LINK S28 refused") && has("restore=ok"));
	restored();
#endif
#if WLAN_LINK_N >= 30
	/* 9. another chip id word: S30 refuses before any later read; everything restored */
	world(); chipid = 0x00034388u;
	EXPECT(wlan_link_run() != 0 && has("LINK S30 refused") && has("restore=ok"));
	restored();
#endif
#if WLAN_LINK_N >= 34
	/* 10. the non-skip paths: domain 1 off with a PowerDomain id (the request IS written, the status follows) and a SYS_MEM without ROM banks (bankidx IS written) */
	world(); srp_mode = 1; sm_coreinfo = 0x00000005u;
	EXPECT(wlan_link_run() == 0 && !has("skip:") && mem_written(0x1E8u) && (powerctl() & 0x20200u) == 0x20200u && mem_bad_w == 0u);
#if WLAN_LINK_N >= 35
	EXPECT(mem_written(0x10u) && sm_bankidx == 0u);
#endif
	writes_are_rows_and_pins();
	restored();
#endif
	printf("PASS wlanlink_gs201_host_test N=%d: clean run reached S%02d restore=ok, gph2 writes only on pins 0/1/4, refusals write nothing\n", WLAN_LINK_N, WLAN_LINK_N);
	return 0;
#endif
}
