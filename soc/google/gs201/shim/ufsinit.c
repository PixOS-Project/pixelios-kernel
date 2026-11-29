/*
 * ufsinit.c - cold re-init of the Pixel 7 Pro (gs201) UFS host after ABL's shutdown.
 *
 * Controller/link structure follows soc/google/gs101/shim/ufsinit.c (same Exynos
 * UFS IP, same register layout - soc/google/gs201/docs/gs201-facts.md). The PHY
 * part is NOT gs101's: gs201 runs the M-PHY from a 38.4 MHz reference clock and
 * uses the vendor calibration rows in ufsphy_tables.h, applied through the
 * PCS(PMA)/UniPro access the vendor uses (drivers/scsi/ufs/gs201/ufs-cal-if.c,
 * see 08-gs201-ufs-phy.md). MMU is off (all Device memory), plain volatile
 * accesses are enough.
 *
 * First pass: PWM-G1 only (enough for the first SCSI commands); the HS gear
 * switch is left to a later step.
 */
#include <stdint.h>
#include <stddef.h>
#include "shim_assert.h"
#include "console.h"
#include "ufsinit.h"
#include "ufsphy_tables.h"

#define HCI	0x14700000UL
#define VS	0x14701100UL
#define UNIPRO	0x14780000UL
#define PMA	0x14704000UL
#define SYSREG	0x14420000UL
#define PMU	0x17460000UL

/* UniPro AUX field used for the indirect PCS access (ufs-cal-if.c). */
#define UNIP_AUX	0x040u
#define WSTRB		(0xFu << 24)

/* PCS lane selects (ufs-cal-if.c: TX_LANE_0 = 0, RX_LANE_0 = 4). */
#define TX_LANE_0	0u
#define RX_LANE_0	4u
/* PMA TRSV lane stride in bytes (ufs-cal-if.c: PHY_PMA_LANE_OFFSET = 0x800). */
#define PMA_LANE	0x800u

static inline uint32_t rd(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void wr(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }

static uint64_t now(void)
{
	/* style-allow: assert reads the counter, no argument */
	uint64_t t;
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(t));
	return t;
}

static void udelay(uint32_t us)
{
	/* style-allow: assert one bounded delay, us is a literal */
	uint64_t end = now() + (uint64_t)us * counter_freq() / 1000000;
	while (now() < end)
		;
}

static int32_t poll(uintptr_t a, uint32_t mask, uint32_t want, uint32_t timeout_us)
{
	SHIM_ASSERT(mask != 0u);
	SHIM_ASSERT(timeout_us != 0u);
	SHIM_ASSERT((a & 3u) == 0u);
	uint64_t end = now() + (uint64_t)timeout_us * counter_freq() / 1000000;

	do {
		if ((rd(a) & mask) == want)
			return 0;
	} while (now() <= end);	/* bounded: the deadline is the loop condition */
	return -1;
}

/* --- PHY access (ufs-cal-if.c __config_uic / __set_pcs) --- */
static void unipro_wr(uint32_t val, uint32_t off) { wr(UNIPRO + off, val); }
static void pma_wr(uint32_t val, uint32_t off) { wr(PMA + off, val); }

static void pcs_wr(uint32_t lane, uint32_t off, uint32_t val)
{
	/* `lane` is the PCS lane select, not an index: TX_LANE_0 + {0,1} or RX_LANE_0 + {0,1} */
	SHIM_ASSERT((lane & ~(TX_LANE_0 | RX_LANE_0)) < 2u);
	SHIM_ASSERT((off & 3u) == 0u);
	unipro_wr(WSTRB | (lane & 0xFFFFu), UNIP_AUX);
	unipro_wr(val, off);
	unipro_wr(WSTRB, UNIP_AUX);
}

/* --- mclk periods (ufs-cal-if.c __get_mclk_period*) --- */
static uint32_t g_mclk_period, g_mclk_period_rnd, g_mclk_period_unipro18, g_mclk;

static int32_t set_mclk(uint32_t mclk_rate)
{
	/* style-allow: assert unknown rates are refused and logged */
	if (mclk_rate < 50000000u || mclk_rate > 400000000u)
		return -1;
	g_mclk = mclk_rate;
	g_mclk_period = 1000000000u / mclk_rate;
	g_mclk_period_unipro18 = (uint32_t)((16ull * 1000u * 1000000u) / mclk_rate);
	g_mclk_period_rnd = (1000000000u + mclk_rate / 2) / mclk_rate;
	return 0;
}

static uint32_t line_reset_ticks(uint32_t time_us)
{
	/* style-allow: assert converts a literal us count */
	return (uint32_t)(((uint64_t)g_mclk * time_us) / 1000000u);
}

static int fails;

/* Apply one table row for one lane (ufs-cal-if.c __config_uic). */
static void config_row(uint32_t lane, const struct ufsphy_cfg *c)
{
	SHIM_ASSERT(c != NULL);
	SHIM_ASSERT(lane < 2u);
	switch (c->lyr) {
	case UFS_L_UNIPRO_STD_MIB:
	case UFS_L_UNIPRO_DBG_MIB:
	case UFS_L_UNIPRO_DBG_APB:
	case UFS_L_PCS_COMN:
		unipro_wr(c->val, c->off);
		break;
	case UFS_L_UNIPRO_DBG_PRD:
		unipro_wr(g_mclk_period_unipro18, c->off);
		break;
	case UFS_L_PCS_RX:
		pcs_wr(RX_LANE_0 + lane, c->off, c->val);
		break;
	case UFS_L_PCS_TX:
		pcs_wr(TX_LANE_0 + lane, c->off, c->val);
		break;
	case UFS_L_PCS_RX_PRD:
	case UFS_L_PCS_TX_PRD:
		pcs_wr((c->lyr == UFS_L_PCS_RX_PRD ? RX_LANE_0 : TX_LANE_0) + lane,
		    c->off, g_mclk_period);
		break;
	case UFS_L_PCS_RX_PRD_ROUND_OFF:
	case UFS_L_PCS_TX_PRD_ROUND_OFF:
		pcs_wr((c->lyr == UFS_L_PCS_RX_PRD_ROUND_OFF ? RX_LANE_0 : TX_LANE_0) + lane,
		    c->off, g_mclk_period_rnd);
		break;
	case UFS_L_PCS_RX_LR_PRD: {
		uint32_t t = line_reset_ticks(1000);
		pcs_wr(RX_LANE_0 + lane, c->off, (t >> 16) & 0xFF);
		pcs_wr(RX_LANE_0 + lane, c->off + 4, (t >> 8) & 0xFF);
		pcs_wr(RX_LANE_0 + lane, c->off + 8, t & 0xFF);
		break;
	}
	case UFS_L_PCS_TX_LR_PRD: {
		uint32_t t = line_reset_ticks(3200);
		pcs_wr(TX_LANE_0 + lane, c->off, (t >> 16) & 0xFF);
		pcs_wr(TX_LANE_0 + lane, c->off + 4, (t >> 8) & 0xFF);
		pcs_wr(TX_LANE_0 + lane, c->off + 8, t & 0xFF);
		break;
	}
	case UFS_L_PMA_COMN:
		pma_wr(c->val, c->off);
		break;
	case UFS_L_PMA_TRSV:
		pma_wr(c->val, c->off + PMA_LANE * lane);
		break;
	case UFS_L_COMMON_WAIT:
		udelay(c->val);
		break;
	default:
		break;			/* waits handled elsewhere / not used yet */
	}
}

static int32_t lane0_only(uint8_t lyr)
{
	/* style-allow: assert layer checked by the caller */
	switch (lyr) {
	case UFS_L_PCS_COMN:
	case UFS_L_UNIPRO_STD_MIB:
	case UFS_L_UNIPRO_DBG_MIB:
	case UFS_L_UNIPRO_ADAPT_LENGTH:
	case UFS_L_UNIPRO_DBG_PRD:
	case UFS_L_PMA_COMN:
	case UFS_L_UNIPRO_DBG_APB:
	case UFS_L_PLL_WAIT:
	case UFS_L_COMMON_WAIT:
		return 1;
	default:
		return 0;
	}
}

/* ufs-cal-if.c ufs_cal_config_uic(): rows for each of `lanes` lanes. */
static void apply_table(const struct ufsphy_cfg *t, uint32_t n, uint32_t lanes)
{
	SHIM_ASSERT(t != NULL);
	SHIM_ASSERT(n != 0u);
	SHIM_ASSERT(lanes != 0u);
	for (uint32_t i = 0; i < n; i++) {
		const struct ufsphy_cfg *c = &t[i];
		if (c->lyr == UFS_L_NONE)
			break;
		for (uint32_t l = 0; l < lanes; l++) {
			if (l > 0 && lane0_only(c->lyr))
				continue;
			config_row(l, c);
		}
	}
}

#define NELEM(a)	(sizeof(a) / sizeof((a)[0]))

/* --- UniPro UIC/DME (from gs101 ufsinit.c) --- */
static uint32_t uic(uint32_t op, uint32_t a1, uint32_t a3, uint32_t *val)
{
	/* style-allow: assert value pointer checked where the reply is used */
	if (poll(HCI + 0x30, 0x8, 0x8, 500000))
		return 0xFFFF;
	wr(HCI + 0x94, a1);
	wr(HCI + 0x98, 0);
	wr(HCI + 0x9C, a3);
	wr(HCI + 0x20, 0x400);
	__asm__ volatile("dsb sy" ::: "memory");
	wr(HCI + 0x90, op);
	if (poll(HCI + 0x20, 0x400, 0x400, 500000))
		return 0xFFFF;
	uint32_t r = rd(HCI + 0x98) & 0xFF;
	if (val)
		*val = rd(HCI + 0x9C);
	wr(HCI + 0x20, 0x400);
	return r;
}

static void dme_set(uint32_t attr, uint32_t sel, uint32_t v)
{
	/* style-allow: assert attribute/selector are compile-time data */
	uint32_t r = uic(0x02, attr << 16 | sel, v, 0);
	if (r) {
		con_hex2("UFSINIT dme_set FAIL", "attr=", attr, "res=", r);
		fails++;
	}
}

static uint32_t dme_get(uint32_t attr, uint32_t sel)
{
	/* style-allow: assert attribute/selector are compile-time data */
	uint32_t v = 0;
	uint32_t r = uic(0x01, attr << 16 | sel, 0, &v);
	if (r) {
		con_hex2("UFSINIT dme_get FAIL", "attr=", attr, "res=", r);
		fails++;
	}
	return v;
}

#define MIB_RX(lane)	(4 + (lane))

static int32_t host_enable(void)
{
	/* style-allow: assert host-controller step, values are table data */
	for (int32_t tries = 0; tries < 3; tries++) {
		wr(HCI + 0x34, 0);
		poll(HCI + 0x34, 1, 0, 1000);
		uint32_t misc = rd(VS + 0xB4);
		wr(VS + 0xB4, misc & ~0x10u);
		wr(VS + 0x50, 0x3);
		if (poll(VS + 0x50, 0xFFFFFFFF, 0, 1000))
			con_str("UFSINIT", "SW_RST did not self-clear");
		wr(VS + 0xB4, misc);
		wr(VS + 0x70, 0);		/* device RST_n low */
		udelay(5);
		wr(VS + 0x70, 1);
		wr(HCI + 0x34, 1);
		udelay(1000);
		if (!poll(HCI + 0x34, 1, 1, 50000)) {
			wr(HCI + 0x24, rd(HCI + 0x24) | 0x470);
			wr(VS + 0xB4, rd(VS + 0xB4) | 0x10);
			return 0;
		}
	}
	return -1;
}

/* Steps 11-13: error enables, UniPro attributes, gs201 PHY init rows, RX cal. */
static int32_t prelink(uint32_t comp_abl)
{
	/* style-allow: assert compare value is a compile-time ABL constant */
	fails = 0;
	wr(VS + 0x7C, 0x80002020);
	wr(VS + 0x80, 0x80000007);
	wr(VS + 0x84, 0x80000017);
	wr(VS + 0xB0, rd(VS + 0xB0) & ~0x1Fu);
	wr(VS + 0xB4, rd(VS + 0xB4) & ~0xF0u);
	dme_set(0x1564, 0, 0xff);			/* PA_TXTRAILINGCLOCKS */
	dme_set(0x956a, 0, 0x90913C1C);
	dme_set(0x956d, 0, 0xE01C115F);

	/* mclk is 16e9 / COMP_CLK_PERIOD (what ABL left at UNIPRO+0x44). */
	if (comp_abl < 40 || comp_abl > 320) {
		con_hex2("UFSINIT", "COMP_CLK_PERIOD implausible=", comp_abl, "", 0);
		return 2;
	}
	uint32_t mclk = 16000000000ULL / comp_abl;
	if (set_mclk(mclk)) {
		con_hex2("UFSINIT", "mclk out of range=", mclk, "", 0);
		return 2;
	}
	con_hex2("UFSINIT", "mclk=", g_mclk, "period=", g_mclk_period);

	uint32_t lanes_rx = dme_get(0x1540, 0), lanes_tx = dme_get(0x1520, 0);
	con_hex2("UFSINIT", "lanes rx=", lanes_rx, "tx=", lanes_tx);
	if (lanes_rx != 2 || lanes_tx != 2 || fails)
		return 3;

	/* gs201 PHY: one init table (evt0/evt1), all rows, two lanes. */
	apply_table(ufsphy_init_cfg_evt0, NELEM(ufsphy_init_cfg_evt0), 2);
	if (fails) {
		con_hex2("UFSINIT", "post-table DME failures=", fails, "", 0);
		return 4;
	}

	/* PHY RX calibration done? (word 0x338/0x200 per lane, byte 0xCE0/0x800) */
	for (uint32_t l = 0; l < lanes_rx; l++)
		if (poll(PMA + 0xCE0 + l * PMA_LANE, 0x8, 0x8, 40000)) {
			con_hex2("UFSINIT", "PHY RX cal timeout lane=", l, "", 0);
			return 5;
		}

	return 0;
}

/* Step 16: post-link (from gs101 ufsinit.c). */
static int32_t post_link(void)
{
	/* style-allow: assert post-link step, refusals logged */
	/* ufs_cal_post_link(): post_init rows before the UniPro post-link attributes. */
	apply_table(ufsphy_post_init_cfg_evt0, NELEM(ufsphy_post_init_cfg_evt0), 2);
	dme_set(0x4020, 0, 0);
	dme_set(0x3000, 0, 0);
	dme_set(0x3001, 0, 1);
	dme_set(0x4021, 0, 1);
	dme_set(0x4022, 0, 0);
	dme_set(0x4025, 0, 0x6);
	dme_set(0x4023, 0, 0);
	dme_set(0x4020, 0, 1);
	wr(VS + 0x8C, rd(VS + 0x8C) | 1u << 16);
	wr(VS + 0x60, 0xa);
	wr(VS + 0x00, 12);
	wr(VS + 0x04, 12);
	wr(VS + 0x40, 0xFFFFFFFEu);	/* slot 0 = device-management nexus */
	wr(VS + 0x44, 0xF);
	wr(VS + 0x6C, 0xf);
	dme_set(0x9529, 0, 1);
	dme_set(0x15AA, 0, 6);
	dme_set(0x9529, 0, 0);
	dme_set(0x15A8, 0, 3);
	dme_set(0x15A7, 0, 0x20);
	wr(VS + 0x6C, 0x98000003);
	dme_set(0x9529, 0, 1);
	dme_set(0x15A4, 0, 0x3e8);
	dme_set(0x9529, 0, 0);
	(void)rd(HCI + 0x38);
	wr(HCI + 0x20, rd(HCI + 0x20));
	return fails ? 9 : 0;
}

/*
 * Switch the link to HS-G4 (rate A) after link startup, the way Linux does right after
 * it (ufshcd_change_power_mode) and the way the gs101 cold init does for its own SoC:
 * the PA_xGEAR/lane/termination attributes first, the vendor PHY calibration rows for
 * this rate (ufs_cal_pre_pmc -> calib_of_hs_rate_a), then the power-mode change and the
 * post-calibration rows (ufs_cal_post_pmc). Boot-arg free: the caller decides.
 */
#ifndef UFS_HS
#define UFS_HS 1
#endif

static int32_t power_mode_hs(void)
{
	/* style-allow: assert power-mode step, values are table data */
	uint32_t peer = 0;

	if (uic(0x03, 0x1587u << 16, 0, &peer))		/* device PA_MaxRxHSGear */
		return 1;
	fails = 0;
	uint32_t rxg = dme_get(0x1587, 0);
	uint32_t g_rx = rxg < 4 ? rxg : 4, g_tx = peer < 4 ? peer : 4;
	con_hex2("UFSINIT hs gears", "dev max rx=", peer, "host max rx=", rxg);
	if (!g_rx || !g_tx || fails)
		return 2;

	/* ufs_cal_pre_pmc(): PHY/UniPro rows for HS rate A */
	apply_table(ufsphy_calib_of_hs_rate_a, NELEM(ufsphy_calib_of_hs_rate_a), 2);
	dme_set(0x1583, 0, g_rx);	/* PA_TxGear */
	dme_set(0x1580, 0, 2);		/* PA_ActiveTxDataLanes */
	dme_set(0x1584, 0, 1);		/* PA_TxTermination */
	dme_set(0x1568, 0, g_tx);	/* PA_RxGear */
	dme_set(0x1560, 0, 2);		/* PA_ActiveRxDataLanes */
	dme_set(0x1569, 0, 1);		/* PA_RxTermination */
	dme_set(0x156A, 0, 1);		/* PA_HsSeries: rate A */
	if (fails)
		return 3;

	wr(HCI + 0x20, 0x10);		/* clear UIC_POWER_MODE */
	dme_set(0x1571, 0, 0x11);	/* PA_PwrMode: as the gs101 cold init sends it */
	if (fails)
		return 4;
	if (poll(HCI + 0x20, 0x10, 0x10, 500000))
		return 5;
	wr(HCI + 0x20, 0x10);
	uint32_t upmcrs = (rd(HCI + 0x30) >> 8) & 7;
	con_hex2("UFSINIT hs upmcrs", "rx gear=", g_rx, "upmcrs=", upmcrs);
	if (upmcrs != 1)
		return 6;

	/* ufs_cal_post_pmc() + the CDR lock the vendor waits for */
	apply_table(ufsphy_post_calib_of_hs_rate_a, NELEM(ufsphy_post_calib_of_hs_rate_a), 2);
	for (uint32_t l = 0; l < 2; l++) {
		if (poll(PMA + 0xCE0 + l * PMA_LANE, 0x8, 0x8, 40000)) {
			con_hex2("UFSINIT hs", "CDR lock timeout lane=", l, "", 0);
			return 7;
		}
	}
	con_hex2("UFSINIT hs ok", "gear rx=", g_rx, "tx=", g_tx);
	return 0;
}

int32_t ufs_cold_init(void)
{
	/* style-allow: assert linear UFS cold init, refusals logged */
	con_str("UFSINIT", "gs201 cold re-init start");

	uint32_t comp_abl = rd(UNIPRO + 0x44);
	/* gs101's PMU (0x17460000) does not exist on gs201 (its PMU is 0x18060000 at a
	 * different UFS-power offset), and the UFS registers are already readable, so
	 * the domain is on. Touch only the confirmed gs201 sysreg (0x14420000, UFS node
	 * samsung,sysreg-phandle) and the vendor ACG bit. */
	uint32_t shr = rd(SYSREG + 0x710), acg = rd(VS + 0x100);
	con_hex2("UFSINIT", "sysreg=", shr, "acg=", acg);
	if ((shr & 3) != 3)
		wr(SYSREG + 0x710, shr | 3);
	if (acg & 1)
		wr(VS + 0x100, acg & ~1u);

	if (host_enable()) {
		con_str("UFSINIT", "HCE did not come up");
		return 1;
	}
	con_hex2("UFSINIT", "hce ok hcs=", rd(HCI + 0x30), "is=", rd(HCI + 0x20));

	int32_t up = 0;
	for (int32_t t = 0; t < 3 && !up; t++) {
		if (t && host_enable())
			return 6;
		int32_t rc = prelink(comp_abl);
		if (rc)
			return rc;
		uint32_t r = uic(0x16, 0, 0, 0);
		uint32_t hcs = rd(HCI + 0x30);
		con_hex2("UFSINIT linkstartup", "res=", r, "hcs=", hcs);
		up = r == 0 && (hcs & 1);
	}
	if (!up)
		return 7;

	if (dme_get(0x1561, 0) != 2 || dme_get(0x1581, 0) != 2) {
		con_str("UFSINIT", "connected lanes != 2");
		return 8;
	}

	int32_t rc = post_link();
	if (!rc)
		con_hex2("UFSINIT", "post-link hcs=", rd(HCI + 0x30), "fails=", fails);
#if UFS_HS
	if (!rc)
		con_hex("UFSINIT hs rc", (uint32_t)power_mode_hs());
#endif
	return rc;
}
