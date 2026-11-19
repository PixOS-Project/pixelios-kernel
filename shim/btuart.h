/*
 * Exynos USI-v2 UART (gs201 UART18 @ 0x181B0000, BCM4389 Bluetooth H4 link on cheetah) polled driver, pure part: the register
 * sequence of google-modules/soc/gs 057ab18a9cc0 (android-gs-pantah-6.1-android16) drivers/tty/serial/exynos_tty.c ("x:")
 * for a port with samsung,usi-serial-v2, no "dmas" and no samsung,dbg-uart-ch (gs201-usi.dtsi:1080-1102 serial_18), plus
 * H4/HCI framing helpers. No kernel headers: register access goes through callbacks, so shim/btuart_host_test.c runs it against
 * a simulated UART and a fake BCM controller.
 *
 * Sources ("file:line"):
 *   x:     soc/gs 057ab18a9cc0 drivers/tty/serial/exynos_tty.c
 *   s3c:   Linux v6.1 include/linux/serial_s3c.h (the header x: includes, x:38; upstream copy, see OPEN 1)
 *   sc:    Linux v6.1 drivers/tty/serial/serial_core.c
 *   hci:   Linux v6.12 include/net/bluetooth/hci.h
 *   btbcm: Linux v6.12 drivers/bluetooth/btbcm.c
 *   dt:    gs201-usi.dtsi serial_18 node (:1080-1102), the tree shipped with the same soc/gs drop
 *
 * Not touched here (the caller's job): the USI mode select in sysreg_apm (+4 of 0x180204E0, x:2655-2657 does
 * regmap_update_bits(USI_SW_CONF_MASK, USI_UART_SW_CONF)), clocks (gate_uart_clk18 / ipclk_uart18, x:2436-2459), pins
 * (uart18_bus pinctrl) and BT_REG_ON / dev-wake GPIOs. Observed on cheetah 2026-11-19 (read-only probe): UART regs 0x00-0x38
 * all 0, USI_CON 1 (in reset), USI_OPTION 1.
 *
 * Setup write sequence (btuart_setup), in order; values for 8N1, polled, flow != 0, rts-trig-level 1:
 *   probe -> exynos_serial_init_port (x:2348-2478):
 *    1 USI_CON    = 1 (USI_SET_RESET)                 x:2278 (dbg_uart_ch == 0), udelay(1) x:2279
 *    2 USI_CON    = 0 (USI_RESET, release)            x:2282, udelay(1) x:2283
 *    3 USI_OPTION = 2 (HWACG CLKREQ_ON)               x:2288
 *    4 UINTM = 0xf, UINTP = 0xf, UINTSP = 0xf         x:2465-2467 (has_interrupt_mask: type PORT_S3C6400, x:652-655, x:3276)
 *   exynos_serial_resetport (x:2305-2341, called x:2475):
 *    5 UMCON = (UMCON & ~(7 << 5)) | (1 << 5)         x:2325-2329 (rts_trig_level << rts_trig_shift 5, x:70, x:3284)
 *    6 UINTM = 0xf                                    x:2332
 *    7 UFCON = 0x111 (S5PV210_UFCON_DEFAULT)          x:2335 (cfg->ufcon x:3292), s3c:244-246 (FIFOMODE | TXTRIG4 | RXTRIG4); udelay(1) x:2338
 *    8 UCON  = (UCON & clksel_mask 0) | 0x3c5         x:2340, x:3291 S5PV210_UCON_DEFAULT s3c:237-242, clksel_mask x:3287
 *   (uart_port_startup -> pm ON (x:1748-1755) repeats 1-3 and 5-8 with the same values: not repeated here)
 *   exynos_serial_startup (x:1665-1723):
 *    9 UINTM = 0xf                                    x:1675
 *   10 UFCON = (UFCON & ~RXTRIG256) | RESETRX | RXTRIG4 | RESETTX   x:1707-1713 (not a console port)
 *   11 UCON  = enable_rx_pio: clear TIMEOUT_MASK|EMPTYINT_EN|DMASUS_EN|TIMEOUT_EN|RXMODE_MASK, set 0xf << 12 | TIMEOUT_EN |
 *              RXMODE_CPU                             x:1115-1130 (called x:1715)
 *      (x:1720 unmasks the RX interrupt: NOT done, this driver polls; UINTM stays 0xf)
 *   exynos_serial_set_termios (x:1866-2064), called from sc:235:
 *   12 ULCON    = 3 (CS8, 1 stop, PNONE)              x:1956/2002, s3c:36, s3c:39 (usi_v2: no IRM bit, x:1979)
 *   13 UBRDIV   = quot                                x:2003 (btuart_divisor)
 *   14 UFRACVAL = div & 15 (0x2C, S3C2443_DIVSLOT)    x:2006, has_fracval x:3293, x:1930-1931, s3c:187
 *   15 UMCON    = flow ? UMCON | AFC : UMCON & ~AFC   x:2009-2021
 *   uart_port_startup -> uart_port_dtr_rts(1) (sc:241-242, sc:172-178) -> exynos_serial_set_mctrl(TIOCM_RTS) (x:1474-1491):
 *   16 UMCON    = UMCON | RTS_LOW (nRTS active)       x:1477-1490
 *   (TX PIO: enable_tx_pio x:792-815 rewrites UFCON unchanged and sets UCON TXMODE_CPU, which cfg->ucon already has
 *    (S3C2410_UCON_TXIRQMODE == S3C64XX_UCON_TXMODE_CPU == 1 << 2, s3c:82, s3c:113); then it unmasks TXD: NOT done)
 *
 * OPEN (not sourced exactly; nothing below is invented, but these must be checked before relying on it):
 *   1. s3c: values are from upstream torvalds v6.1 include/linux/serial_s3c.h; the Android common kernel copy actually used to
 *      build x: was not read. The gs201 IP manual was not read either: UFSTAT layout (RX count [7:0], RXFULL bit 8, TX count
 *      [23:16], TXFULL bit 24) is S5PV210_UFSTAT_* (s3c:225-230) as selected by x:3278-3283, for a 256-byte FIFO (dt:1082).
 *   2. UART18 source clock rate on cheetah (ipclk_uart18 = DOUT_CLK_APM_USI1_UART, dt:1096-1097) is not known: dt has no
 *      samsung,source-clock-rate, so x: would use clk_get_rate() (x:1793-1800; else DEFAULT_SOURCE_CLK 200 MHz, x:276, x:2425). The
 *      caller passes clk_hz; it must come from a CMU read, not a guess.
 *   3. The meaning of rts-trig-level 1 (UMCON[7:5]) for a 256-byte FIFO: s3c:146-153 documents it only for a 64-byte FIFO
 *      ("AFC_56"). The value is copied from dt:1083, the effect is unknown.
 *   4. Whether UFCON RESETRX/RESETTX self-clear, and how long the USI reset release needs beyond udelay(1): x: never waits
 *      for them (x:2338 is a fixed udelay(1)); this file copies that. The host test's self-clearing is a model, not a fact.
 *   5. Whether UINTP/UINTSP are write-1-to-clear: x:2466-2467 and x:1656 write 0xf "cleared", x:1342 writes one bit; taken as
 *      written, never read back here.
 *   6. The baud rate / flow control the Android BT HAL actually uses on ttySAC18 and the BCM4389's power-on baud are not
 *      sourced; the caller chooses them. hci_bcm.c (v6.12) only shows the generic init/oper speed scheme (hci_bcm.c:94-98).
 *   7. The divisor formula baud = clk / (16 * (UBRDIV + 1) + UFRACVAL) is implied by x:1808-1825 and x:1909-1931 (not read
 *      from an IP manual).
 *   8. x: also handles rts-alive-control (x:2577, 2597, 2921, 3016: suspend/SICD paths only) and USI CLKSTOP_ON in suspend
 *      (x:2297, called x:2936/2973). Neither is part of setup/teardown here.
 */
#ifndef SWEET_BTUART_H
#define SWEET_BTUART_H

#include <stdint.h>

/* registers (s3c:19-29, s3c:187, s3c:190-192; USI x:289-290) */
#define BTUART_ULCON        0x00u
#define BTUART_UCON         0x04u
#define BTUART_UFCON        0x08u
#define BTUART_UMCON        0x0Cu
#define BTUART_UTRSTAT      0x10u
#define BTUART_UERSTAT      0x14u
#define BTUART_UFSTAT       0x18u
#define BTUART_UMSTAT       0x1Cu
#define BTUART_UTXH         0x20u
#define BTUART_URXH         0x24u
#define BTUART_UBRDIV       0x28u
#define BTUART_UFRACVAL     0x2Cu       /* S3C2443_DIVSLOT, dumped as "UFRACVAL" x:319/329 */
#define BTUART_UINTP        0x30u
#define BTUART_UINTSP       0x34u
#define BTUART_UINTM        0x38u
#define BTUART_USI_CON      0xC4u
#define BTUART_USI_OPTION   0xC8u

/* USI (x:292-295) */
#define BTUART_USI_RESET            0u
#define BTUART_USI_SET_RESET        (1u << 0)
#define BTUART_USI_HWACG_CLKREQ_ON  (1u << 1)

/* ULCON (s3c:36, s3c:39, s3c:44) */
#define BTUART_LCON_CS8     0x3u
#define BTUART_LCON_PNONE   0x0u
#define BTUART_LCON_STOPB   (1u << 2)

/* UCON (s3c:104-117, s3c:237-242) */
#define BTUART_UCON_DEFAULT         0x3c5u      /* TXILEVEL|RXILEVEL|TXIRQMODE|RXIRQMODE|RXFIFO_TOI|RXERR_IRQEN */
#define BTUART_UCON_TIMEOUT_SHIFT   12u
#define BTUART_UCON_TIMEOUT_MASK    (0xfu << 12)
#define BTUART_UCON_EMPTYINT_EN     (1u << 11)
#define BTUART_UCON_DMASUS_EN       (1u << 10)
#define BTUART_UCON_TIMEOUT_EN      (1u << 7)
#define BTUART_UCON_RXMODE_MASK     (3u << 0)
#define BTUART_UCON_RXMODE_CPU      (1u << 0)
#define BTUART_UCON_TXMODE_MASK     (3u << 2)
#define BTUART_UCON_TXMODE_CPU      (1u << 2)

/* UFCON (s3c:119, s3c:135-137, s3c:208, s3c:217, s3c:223, s3c:244-246) */
#define BTUART_UFCON_FIFOMODE   (1u << 0)
#define BTUART_UFCON_RESETRX    (1u << 1)
#define BTUART_UFCON_RESETTX    (1u << 2)
#define BTUART_UFCON_RXTRIG4    (1u << 4)
#define BTUART_UFCON_RXTRIG256  (7u << 4)
#define BTUART_UFCON_TXTRIG4    (1u << 8)
#define BTUART_UFCON_DEFAULT    (BTUART_UFCON_FIFOMODE | BTUART_UFCON_TXTRIG4 | BTUART_UFCON_RXTRIG4)    /* 0x111 */

/* UMCON (s3c:143-153; rts_trig_shift x:70, x:3284) */
#define BTUART_UMCON_RTS_LOW    (1u << 0)
#define BTUART_UMCON_AFC        (1u << 4)
#define BTUART_UMCON_RTSTRIG_SHIFT 5u
#define BTUART_UMCON_RTSTRIG_MASK  (7u << 5)    /* S3C2412_UMCON_AFC_8, cleared by x:2325 */
#define BTUART_RTS_TRIG_LEVEL   1u              /* dt:1083 samsung,rts-trig-level (OPEN 3) */

/* UFSTAT for this port variant (x:3278-3283 -> s3c:225-230; OPEN 1) */
#define BTUART_UFSTAT_RXMASK    0xffu
#define BTUART_UFSTAT_RXFULL    (1u << 8)
#define BTUART_UFSTAT_TXMASK    (0xffu << 16)
#define BTUART_UFSTAT_TXSHIFT   16u
#define BTUART_UFSTAT_TXFULL    (1u << 24)
#define BTUART_FIFO_SIZE        256u            /* dt:1082 samsung,fifo-size */

/* UTRSTAT / UERSTAT (s3c:170-182) */
#define BTUART_UTRSTAT_TXE      (1u << 2)
#define BTUART_UERSTAT_OVERRUN  (1u << 0)
#define BTUART_UERSTAT_FRAME    (1u << 2)
#define BTUART_UERSTAT_BREAK    (1u << 3)
#define BTUART_UERSTAT_ANY      (BTUART_UERSTAT_OVERRUN | BTUART_UERSTAT_FRAME | BTUART_UERSTAT_BREAK)

#define BTUART_UINT_ALL         0xfu            /* x:1656, x:1675, x:2332, x:2465-2467 */
#define BTUART_MAX_BAUD         4000000u        /* x:273 */

/* H4 / HCI (hci:452-455, hci:1074, hci:1357-1365, hci:2260-2271, hci:2845-2853) */
#define HCI_H4_CMD              0x01u
#define HCI_H4_EVT              0x04u
#define HCI_OP_RESET_           0x0c03u
#define HCI_OP_READ_LOCAL_VER   0x1001u
#define HCI_EV_CMD_COMPLETE_    0x0eu
#define HCI_EV_CMD_STATUS_      0x0fu
#define HCI_MAX_SKIP            8u              /* unrelated events skipped by hci_wait_cc before giving up */

#define BTUART_OK           0
#define BTUART_E_ARG        1
#define BTUART_E_FAULT      2   /* a register callback failed or was refused */
#define BTUART_E_BAUD       3   /* divisor out of range or resulting baud error > 3 % */
#define BTUART_E_STATE      4   /* UCON[3:0] == 0: port not configured (x:3089-3093, x:3119-3121); nothing sent */
#define BTUART_E_TX_TIMEOUT 5
#define BTUART_E_RX_TIMEOUT 6
#define BTUART_E_RXERR      7   /* UERSTAT overrun / frame / break on a received byte */
#define BTUART_E_PROTO      8   /* malformed H4 / HCI packet */
#define BTUART_E_SKIP       9   /* more than HCI_MAX_SKIP unrelated events */
#define BTUART_E_CMD_STATUS 10  /* Command Status for our opcode instead of Command Complete; status in diag */
#define BTUART_E_SPACE      11  /* return parameters do not fit the caller's buffer */

struct btuart_io {
	void *ctx;
	int (*rd)(void *ctx, uint32_t off, uint32_t *v);        /* 1 = ok */
	int (*wr)(void *ctx, uint32_t off, uint32_t v);         /* 1 = ok; callers gate it with btuart_wr_ok() */
	uint64_t (*ticks)(void *ctx);
	uint64_t tick_hz;
};

struct btuart_diag {
	uint32_t step, ufstat, uerstat, ucon, got;
	uint32_t ubrdiv, ufracval, baud_actual;
	uint32_t evt, skipped, status;
};

/* the only registers btuart_setup / btuart_write / btuart_teardown write */
static inline int
btuart_wr_ok(uint32_t off)
{
	switch (off) {
	case BTUART_ULCON: case BTUART_UCON: case BTUART_UFCON: case BTUART_UMCON: case BTUART_UTXH: case BTUART_UBRDIV:
	case BTUART_UFRACVAL: case BTUART_UINTP: case BTUART_UINTSP: case BTUART_UINTM: case BTUART_USI_CON:
	case BTUART_USI_OPTION:
		return 1;
	default:
		return 0;
	}
}

static inline int
btuart_rd(const struct btuart_io *io, uint32_t off, uint32_t *v)
{
	return io->rd(io->ctx, off, v);
}

static inline int
btuart_wr(const struct btuart_io *io, uint32_t off, uint32_t v)
{
	return btuart_wr_ok(off) && io->wr(io->ctx, off, v);
}

static inline uint64_t
btuart_lim(const struct btuart_io *io, uint32_t us)
{
	return io->tick_hz * us / 1000000u;
}

/* udelay(us), bounded by ticks() */
static inline void
btuart_udelay(const struct btuart_io *io, uint32_t us)
{
	uint64_t t0 = io->ticks(io->ctx), lim = btuart_lim(io, us) + 1u;

	while (io->ticks(io->ctx) - t0 < lim) {
	}
}

/*
 * Divisor, x:1776-1840 (getclk, has_divslot) + x:1909-1932 (set_termios, has_fracval):
 *   div = clk / baud; quot = div / 16 - 1;
 *   if ((div & 15) != 15) round div up by one when clk/(div+1) is closer to baud than clk/div;
 *   UFRACVAL = div & 15; actual = clk / div.
 * The round-up never carries into quot because div & 15 == 15 is excluded (x:1914). div < 16 would make x: write
 * quot = 0 - 1: refused here. Error > 3 % is refused (our limit, not x:'s).
 */
static inline int
btuart_divisor(uint32_t clk_hz, uint32_t baud, uint32_t *ubrdiv, uint32_t *ufracval, uint32_t *actual)
{
	uint32_t div, quot, rd, ru, drd, dru, act;
	uint64_t err;

	if (!clk_hz || !baud || baud > BTUART_MAX_BAUD) {
		return BTUART_E_ARG;
	}
	div = clk_hz / baud;
	if (div < 16u) {
		return BTUART_E_BAUD;
	}
	quot = div / 16u - 1u;
	if ((div & 15u) != 15u) {
		rd = clk_hz / div;
		ru = clk_hz / (div + 1u);
		drd = rd > baud ? rd - baud : baud - rd;
		dru = ru > baud ? ru - baud : baud - ru;
		if (drd > dru) {
			div++;
		}
	}
	act = clk_hz / div;
	err = act > baud ? act - baud : baud - act;
	if (err * 100u > (uint64_t)baud * 3u) {
		return BTUART_E_BAUD;
	}
	*ubrdiv = quot;
	*ufracval = div & 15u;
	*actual = act;
	return BTUART_OK;
}

/* register sequence 1-16 of the header comment; flow != 0 enables RTS/CTS auto flow control */
static inline int
btuart_setup(const struct btuart_io *io, uint32_t clk_hz, uint32_t baud, int flow, struct btuart_diag *d)
{
	uint32_t v, quot, frac, act;
	int e;

	d->step = d->ufstat = d->uerstat = d->ucon = d->got = d->ubrdiv = d->ufracval = d->baud_actual = 0;
	d->evt = d->skipped = d->status = 0;
	if (!io->tick_hz) {
		return BTUART_E_ARG;
	}
	e = btuart_divisor(clk_hz, baud, &quot, &frac, &act);     /* before any write */
	if (e) {
		return e;
	}
	d->ubrdiv = quot;
	d->ufracval = frac;
	d->baud_actual = act;
	/* init_port: USI reset pulse + HWACG, mask/clear */
	d->step = 1;
	if (!btuart_wr(io, BTUART_USI_CON, BTUART_USI_SET_RESET)) {
		return BTUART_E_FAULT;
	}
	btuart_udelay(io, 1);
	if (!btuart_wr(io, BTUART_USI_CON, BTUART_USI_RESET)) {
		return BTUART_E_FAULT;
	}
	btuart_udelay(io, 1);
	if (!btuart_wr(io, BTUART_USI_OPTION, BTUART_USI_HWACG_CLKREQ_ON) || !btuart_wr(io, BTUART_UINTM, BTUART_UINT_ALL) ||
	    !btuart_wr(io, BTUART_UINTP, BTUART_UINT_ALL) || !btuart_wr(io, BTUART_UINTSP, BTUART_UINT_ALL)) {
		return BTUART_E_FAULT;
	}
	/* resetport */
	d->step = 2;
	if (!btuart_rd(io, BTUART_UMCON, &v)) {
		return BTUART_E_FAULT;
	}
	v = (v & ~BTUART_UMCON_RTSTRIG_MASK) | (BTUART_RTS_TRIG_LEVEL << BTUART_UMCON_RTSTRIG_SHIFT);
	if (!btuart_wr(io, BTUART_UMCON, v) || !btuart_wr(io, BTUART_UINTM, BTUART_UINT_ALL) ||
	    !btuart_wr(io, BTUART_UFCON, BTUART_UFCON_DEFAULT)) {
		return BTUART_E_FAULT;
	}
	btuart_udelay(io, 1);
	if (!btuart_wr(io, BTUART_UCON, BTUART_UCON_DEFAULT)) {       /* (ucon & clksel_mask 0) | cfg->ucon */
		return BTUART_E_FAULT;
	}
	/* startup */
	d->step = 3;
	if (!btuart_wr(io, BTUART_UINTM, BTUART_UINT_ALL) || !btuart_rd(io, BTUART_UFCON, &v)) {
		return BTUART_E_FAULT;
	}
	v = (v & ~BTUART_UFCON_RXTRIG256) | BTUART_UFCON_RESETRX | BTUART_UFCON_RXTRIG4 | BTUART_UFCON_RESETTX;
	if (!btuart_wr(io, BTUART_UFCON, v) || !btuart_rd(io, BTUART_UCON, &v)) {
		return BTUART_E_FAULT;
	}
	v &= ~(BTUART_UCON_TIMEOUT_MASK | BTUART_UCON_EMPTYINT_EN | BTUART_UCON_DMASUS_EN | BTUART_UCON_TIMEOUT_EN |
	       BTUART_UCON_RXMODE_MASK);
	v |= (0xfu << BTUART_UCON_TIMEOUT_SHIFT) | BTUART_UCON_TIMEOUT_EN | BTUART_UCON_RXMODE_CPU;
	if (!btuart_wr(io, BTUART_UCON, v)) {
		return BTUART_E_FAULT;
	}
	/* set_termios: 8N1, divisor, AFC */
	d->step = 4;
	if (!btuart_wr(io, BTUART_ULCON, BTUART_LCON_CS8 | BTUART_LCON_PNONE) || !btuart_wr(io, BTUART_UBRDIV, quot) ||
	    !btuart_wr(io, BTUART_UFRACVAL, frac) || !btuart_rd(io, BTUART_UMCON, &v)) {
		return BTUART_E_FAULT;
	}
	v = flow ? (v | BTUART_UMCON_AFC) : (v & ~BTUART_UMCON_AFC);
	if (!btuart_wr(io, BTUART_UMCON, v)) {
		return BTUART_E_FAULT;
	}
	/* serial core raises RTS after open: set_mctrl(TIOCM_RTS) */
	d->step = 5;
	if (!btuart_rd(io, BTUART_UMCON, &v) || !btuart_wr(io, BTUART_UMCON, v | BTUART_UMCON_RTS_LOW) ||
	    !btuart_rd(io, BTUART_UCON, &d->ucon)) {
		return BTUART_E_FAULT;
	}
	return BTUART_OK;
}

/* polled TX: one byte per UTXH write while UFSTAT.TXFULL is clear (x:1383-1385); refuses an unconfigured port (x:3119-3121) */
static inline int
btuart_write(const struct btuart_io *io, const uint8_t *buf, uint32_t n, uint32_t timeout_us, struct btuart_diag *d)
{
	uint32_t i = 0, fs, ucon;
	uint64_t t0, lim;

	d->got = 0;
	if ((!buf && n) || !io->tick_hz || !timeout_us) {
		return BTUART_E_ARG;
	}
	if (!btuart_rd(io, BTUART_UCON, &ucon)) {
		return BTUART_E_FAULT;
	}
	d->ucon = ucon;
	if ((ucon & 0xfu) == 0u) {
		return BTUART_E_STATE;
	}
	lim = btuart_lim(io, timeout_us);
	t0 = io->ticks(io->ctx);
	while (i < n) {
		if (!btuart_rd(io, BTUART_UFSTAT, &fs)) {
			return BTUART_E_FAULT;
		}
		d->ufstat = fs;
		if (!(fs & BTUART_UFSTAT_TXFULL)) {
			if (!btuart_wr(io, BTUART_UTXH, buf[i])) {
				return BTUART_E_FAULT;
			}
			d->got = ++i;
			continue;
		}
		if (io->ticks(io->ctx) - t0 > lim) {
			return BTUART_E_TX_TIMEOUT;
		}
	}
	return BTUART_OK;
}

/* RX count of UFSTAT (x:1010-1019) */
static inline uint32_t
btuart_rx_cnt(uint32_t ufstat)
{
	return (ufstat & BTUART_UFSTAT_RXFULL) ? BTUART_FIFO_SIZE : (ufstat & BTUART_UFSTAT_RXMASK);
}

/* n bytes by the absolute deadline t0 + lim: UERSTAT then URXH per byte, only while the FIFO count says so (x:1195-1209) */
static inline int
btuart_read_by(const struct btuart_io *io, uint8_t *buf, uint32_t n, uint64_t t0, uint64_t lim, struct btuart_diag *d)
{
	uint32_t i = 0, fs, cnt = 0, es, ch;

	while (i < n) {
		if (cnt == 0u) {
			if (!btuart_rd(io, BTUART_UFSTAT, &fs)) {
				return BTUART_E_FAULT;
			}
			d->ufstat = fs;
			cnt = btuart_rx_cnt(fs);
			if (cnt == 0u) {
				if (io->ticks(io->ctx) - t0 > lim) {
					return BTUART_E_RX_TIMEOUT;
				}
				continue;
			}
		}
		cnt--;
		if (!btuart_rd(io, BTUART_UERSTAT, &es) || !btuart_rd(io, BTUART_URXH, &ch)) {
			return BTUART_E_FAULT;
		}
		if (es & BTUART_UERSTAT_ANY) {
			d->uerstat = es;
			return BTUART_E_RXERR;
		}
		buf[i++] = (uint8_t)ch;
		d->got++;
	}
	return BTUART_OK;
}

static inline int
btuart_read(const struct btuart_io *io, uint8_t *buf, uint32_t n, uint32_t timeout_us, struct btuart_diag *d)
{
	d->got = 0;
	d->uerstat = 0;
	if ((!buf && n) || !io->tick_hz || !timeout_us) {
		return BTUART_E_ARG;
	}
	return btuart_read_by(io, buf, n, io->ticks(io->ctx), btuart_lim(io, timeout_us), d);
}

/*
 * Shutdown: clear + mask all UART interrupts (x:1652-1656), then pm OFF without in-band wakeup (dt has no
 * samsung,in-band-wakeup): AFC off and nRTS inactive (x:1734-1741). Clocks / USI reset are left to the caller.
 */
static inline int
btuart_teardown(const struct btuart_io *io)
{
	uint32_t v;

	if (!btuart_wr(io, BTUART_UINTP, BTUART_UINT_ALL) || !btuart_wr(io, BTUART_UINTM, BTUART_UINT_ALL) ||
	    !btuart_rd(io, BTUART_UMCON, &v) || !btuart_wr(io, BTUART_UMCON, v & ~(BTUART_UMCON_AFC | BTUART_UMCON_RTS_LOW))) {
		return BTUART_E_FAULT;
	}
	return BTUART_OK;
}

/* H4 command: 0x01, opcode LE, plen, params (hci:452, hci:2845-2848) */
static inline int
hci_send_cmd(const struct btuart_io *io, uint32_t opcode, const uint8_t *params, uint32_t plen, uint32_t timeout_us,
             struct btuart_diag *d)
{
	uint8_t pkt[4 + 255];

	if (opcode > 0xffffu || plen > 255u || (plen && !params)) {
		return BTUART_E_ARG;
	}
	pkt[0] = HCI_H4_CMD;
	pkt[1] = (uint8_t)opcode;
	pkt[2] = (uint8_t)(opcode >> 8);
	pkt[3] = (uint8_t)plen;
	for (uint32_t i = 0; i < plen; i++) {
		pkt[4 + i] = params[i];
	}
	return btuart_write(io, pkt, 4u + plen, timeout_us, d);
}

/*
 * Wait for Command Complete for opcode (hci:2260-2264: evt 0x0e, plen, ncmd, opcode LE, return parameters with status first)
 * within timeout_us overall. Other events are skipped (at most HCI_MAX_SKIP); a Command Status (hci:2266-2271) for our
 * opcode ends the wait with BTUART_E_CMD_STATUS. Anything not an H4 event packet is BTUART_E_PROTO (no resync attempted).
 */
static inline int
hci_wait_cc(const struct btuart_io *io, uint32_t opcode, uint8_t *out, uint32_t outmax, uint32_t *outlen,
            uint32_t timeout_us, struct btuart_diag *d)
{
	uint8_t hdr[3], p[255];
	uint32_t plen, op;
	uint64_t t0, lim;
	int e;

	d->got = d->uerstat = d->evt = d->skipped = d->status = 0;
	if (opcode > 0xffffu || !outlen || (outmax && !out) || !io->tick_hz || !timeout_us) {
		return BTUART_E_ARG;
	}
	*outlen = 0;
	t0 = io->ticks(io->ctx);
	lim = btuart_lim(io, timeout_us);
	for (;;) {
		e = btuart_read_by(io, hdr, 3, t0, lim, d);
		if (e) {
			return e;
		}
		if (hdr[0] != HCI_H4_EVT) {
			return BTUART_E_PROTO;
		}
		d->evt = hdr[1];
		plen = hdr[2];
		e = btuart_read_by(io, p, plen, t0, lim, d);
		if (e) {
			return e;
		}
		if (hdr[1] == HCI_EV_CMD_COMPLETE_) {
			if (plen < 3u) {
				return BTUART_E_PROTO;
			}
			op = p[1] | (uint32_t)p[2] << 8;
			if (op == opcode) {
				if (plen - 3u > outmax) {
					return BTUART_E_SPACE;
				}
				for (uint32_t i = 0; i < plen - 3u; i++) {
					out[i] = p[3 + i];
				}
				*outlen = plen - 3u;
				d->status = plen > 3u ? p[3] : 0u;
				return BTUART_OK;
			}
		} else if (hdr[1] == HCI_EV_CMD_STATUS_) {
			if (plen < 4u) {
				return BTUART_E_PROTO;
			}
			op = p[2] | (uint32_t)p[3] << 8;
			if (op == opcode) {
				d->status = p[0];
				return BTUART_E_CMD_STATUS;
			}
		}
		if (++d->skipped > HCI_MAX_SKIP) {
			return BTUART_E_SKIP;
		}
	}
}

/* struct hci_rp_read_local_version (hci:1358-1365), checked for length as btbcm.c:326 does */
struct hci_local_version {
	uint8_t status, hci_ver, lmp_ver;
	uint16_t hci_rev, manufacturer, lmp_subver;
};

/* HCI_Reset as btbcm_reset (btbcm.c:274-290); the 100 ms settle (btbcm.c:288) is the caller's */
static inline int
hci_reset(const struct btuart_io *io, uint32_t timeout_us, struct btuart_diag *d)
{
	uint8_t r[8];
	uint32_t n;
	int e = hci_send_cmd(io, HCI_OP_RESET_, 0, 0, timeout_us, d);

	if (e) {
		return e;
	}
	e = hci_wait_cc(io, HCI_OP_RESET_, r, sizeof(r), &n, timeout_us, d);
	if (e) {
		return e;
	}
	return (n == 1u && r[0] == 0u) ? BTUART_OK : BTUART_E_PROTO;
}

/* Read_Local_Version as btbcm_read_local_version (btbcm.c:314-332) */
static inline int
hci_read_local_version(const struct btuart_io *io, struct hci_local_version *v, uint32_t timeout_us, struct btuart_diag *d)
{
	uint8_t r[16];
	uint32_t n;
	int e;

	if (!v) {
		return BTUART_E_ARG;
	}
	e = hci_send_cmd(io, HCI_OP_READ_LOCAL_VER, 0, 0, timeout_us, d);
	if (e) {
		return e;
	}
	e = hci_wait_cc(io, HCI_OP_READ_LOCAL_VER, r, sizeof(r), &n, timeout_us, d);
	if (e) {
		return e;
	}
	if (n != 9u) {
		return BTUART_E_PROTO;
	}
	v->status = r[0];
	v->hci_ver = r[1];
	v->hci_rev = (uint16_t)(r[2] | r[3] << 8);
	v->lmp_ver = r[4];
	v->manufacturer = (uint16_t)(r[5] | r[6] << 8);
	v->lmp_subver = (uint16_t)(r[7] | r[8] << 8);
	return v->status ? BTUART_E_PROTO : BTUART_OK;
}

#endif /* SWEET_BTUART_H */
