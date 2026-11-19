/* wlanlink_gs201_host_test.c - host test of wlanlink.c (--wlan-link) against the gs201 (cheetah) table: soc/google/gs201/wlan_seq.json (S00 to S27) and the cheetah board header,
 * on a fake gs201 SoC. What differs from bluejay and is checked here: WLAN_EN is gph2-4, in the PERST bank (the allowlist must grow by exactly that pin: the GPS pins gph2-2/3 and
 * DEV_WAKE gph2-5 stay untouchable), there is no GPP14 bank, the PMU isolation word is WLAN_PMU_ALIVE + 0x3EC4 (0x18063EC4), the PHY config starts with the six PMA reset-value gates of
 * pcie-exynos-gs201-rc-cal.c, the S00 gates pin the pad fields that S07 changes and the teardown writes back. Built once per step bound N (-DGS201_N, build.sh), the board-independent part of
 * every build:
 *   gcc -O1 -Wall -Wextra -Werror -Wno-unused-function -DWLAN_LINK_RUN -DGS201_N=27 -Iout/gs201 -I. -include out/gs201/board_config.h -o out/wlanlink_gs201_host_test27 wlanlink_gs201_host_test.c
 * Checks: a clean run reaches S<N> with restore=ok and leaves every gph2 register and the isolation word as found; every write is a table row and changes only the fields of pins 0/1/4;
 * PERST never rises before S20; the isolation is set once and cleared after the PHY power-down and before the pins; refusals at S00 (pad state differs, WLAN_EN high, isolation released)
 * write nothing; a PMA reset-value mismatch stops at S10 before any pma_setting write and still tears down; a dropped GPIO write is a fault, never "ok". */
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
_Static_assert(WLAN_SEQ_LAST == 27u && WLAN_SEQ_DEFAULT_N == 19u, "the gs201 table is S00 to S27, default N 19");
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
static char lines[1200][RAMLOG_LINE_MAX + 8];
enum { EV_W, EV_ISO_SET, EV_ISO_CLR };
static struct { int t; uintptr_t pa; uint32_t old, v; } ev[600];

uint64_t counter_freq(void) { return freq; }
void wait_ticks(uint64_t t) { tick += t; }
uint64_t touch_ticks(void) { return tick += 3; }
void pstore_save(void) { nsave++; }
void con_str(const char *l, const char *s)
{
	assert(nl < 1200 && strlen(s) < RAMLOG_LINE_MAX);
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

	assert(nev < 600);
	(void)try_read32(pa, &old);
	ev[nev].t = EV_W; ev[nev].pa = pa; ev[nev].old = old; ev[nev].v = v; nev++;
	if (pa >= WLAN_GPH2 && pa < WLAN_GPH2 + 0x18) {
		unsigned o = (unsigned)(pa - WLAN_GPH2) / 4;

		if (drop_gpio)
			return 1;		/* CR-07: accepted and dropped */
		if (o == 1) gh2.latch = v; else gh2.w[o] = v;
		return 1;
	}
	assert(!(pa >= WLAN_CFG && pa < WLAN_CFG + 0x2000) && "S00 to S27 never write the endpoint config space");
	assert(!(pa >= WLAN_MEM && pa < WLAN_MEM + 0x1000) && "S00 to S27 never write BAR0");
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
	cfgspace[0] = 0x444114E4u; cfgspace[2] = 0x02800000u;		/* a BCM4389 answer (bluejay run w3a-n26) */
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

static void restored(void)	/* the gph2 bank and the isolation word as found */
{
	EXPECT(gh2.w[0] == gh2_start[0] && (gh2.latch & ((1u << PE_PIN) | (1u << EN_PIN))) == 0u && iso1 == 0u);
	for (unsigned o = 2; o < 6; o++)
		EXPECT(gh2.w[o] == gh2_start[o]);
}

int main(void)
{
	struct w32_ctx c0 = { 0xFFFFu, 0xFFFFFFFFu, 0, 0, 0, 0 };
	char want[96];

	/* the table and the allowlist, statically */
	for (unsigned i = 0; i < WLAN_SEQ_NROWS; i++) {
		struct wlan_row r;

		EXPECT(get_row(i, 0, &r) && r.step <= 27u && r.blk != WLB_GPP14 && r.blk != WLB_MEM);
	}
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
	EXPECT(n_writes() > 0u);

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
	printf("PASS wlanlink_gs201_host_test N=%d: clean run reached S%02d restore=ok, gph2 writes only on pins 0/1/4, refusals write nothing\n", WLAN_LINK_N, WLAN_LINK_N);
	return 0;
}
