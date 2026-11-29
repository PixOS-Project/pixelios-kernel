/*
 * Exynos HSI2C (gs201 USI I2C) polled register read, pure part: "write the register byte, repeated start, read n bytes, stop" in
 * auto mode, exactly the register sequence of google-modules/soc/gs 057ab18a drivers/i2c/busses/i2c-exynos5.c
 * exynos5_i2c_xfer_msg() (:769-1000; polled paths :895-916 read, :958-990 write) for a 2-message transfer (:1036-1110: stop only
 * on the last message). No kernel headers: register access goes through callbacks, so shim/hsi2c_host_test.c runs it against a
 * simulated controller, and the same file is used by the shim probe and (copied verbatim, checked by the host test) by XNU.
 *
 * It never initialises or resets the controller: it requires the state the bootloader leaves (observed on cheetah 2026-11-19,
 * logs/cycle-20261119T143138Z.log: CTL.MASTER, CONF.AUTO_MODE, USI_CON 0, master state 1 / not busy) and refuses otherwise.
 * Controller writes: TIMEOUT (EN cleared), TRAILING_CTL, FIFO_CTL, INT_STATUS (write-1-to-clear of what is pending), ADDR, CTL,
 * INT_ENABLE, AUTO_CONF, TX_DATA. The only byte ever sent to the device is the register number: a device register is never written.
 */
#ifndef SWEET_HSI2C_H
#define SWEET_HSI2C_H

#include <stdint.h>

#define HSI2C_CTL           0x00u
#define HSI2C_FIFO_CTL      0x04u
#define HSI2C_TRAILING_CTL  0x08u
#define HSI2C_INT_ENABLE    0x20u
#define HSI2C_INT_STATUS    0x24u
#define HSI2C_FIFO_STATUS   0x30u
#define HSI2C_TX_DATA       0x34u
#define HSI2C_RX_DATA       0x38u
#define HSI2C_CONF          0x40u
#define HSI2C_AUTO_CONF     0x44u
#define HSI2C_TIMEOUT       0x48u
#define HSI2C_TRANS_STATUS  0x50u
#define HSI2C_ADDR          0x70u
#define HSI2C_USI_CON       0xC4u

#define HSI2C_MASTER        (1u << 3)
#define HSI2C_RXCHON        (1u << 6)
#define HSI2C_TXCHON        (1u << 7)
#define HSI2C_RXFIFO_EN     (1u << 0)
#define HSI2C_TXFIFO_EN     (1u << 1)
#define HSI2C_INT_TRANSFER_DONE (1u << 7)
#define HSI2C_INT_CHK_TRANS_STATE (0xfu << 8)
#define HSI2C_RX_FIFO_EMPTY (1u << 24)
#define HSI2C_TX_FIFO_EMPTY (1u << 8)
#define HSI2C_TX_FIFO_LVL   0x7fu
#define HSI2C_AUTO_MODE     (1u << 31)
#define HSI2C_READ_WRITE    (1u << 16)
#define HSI2C_STOP_AFTER_TRANS (1u << 17)
#define HSI2C_MASTER_RUN    (1u << 31)
#define HSI2C_TIMEOUT_EN    (1u << 31)
#define HSI2C_MASTER_BUSY   (1u << 17)
#define HSI2C_FIFO_SIZE     16u
#define HSI2C_TRIG_MAX      8u

#define HSI2C_OK            0
#define HSI2C_E_ARG         1
#define HSI2C_E_STATE       2   /* controller not in the bootloader's idle state: nothing written */
#define HSI2C_E_FAULT       3
#define HSI2C_E_TX_TIMEOUT  4
#define HSI2C_E_NACK        5   /* INT_STATUS 0xf00 group (NODEV etc.) during the transfer */
#define HSI2C_E_RX_TIMEOUT  6

struct hsi2c_io {
	void *ctx;
	int (*rd)(void *ctx, uint32_t off, uint32_t *v);        /* 1 = ok */
	int (*wr)(void *ctx, uint32_t off, uint32_t v);         /* 1 = ok */
	uint64_t (*ticks)(void *ctx);
	uint64_t tick_hz;
	uint32_t timeout_us;    /* per message; the driver uses max(100 ms, len*9*1000/freq*3) */
};

struct hsi2c_diag {
	uint32_t step, int_status, trans_status, fifo_status, got;
};

static inline int
hsi2c_rd(const struct hsi2c_io *io, uint32_t off, uint32_t *v)
{
	return io->rd(io->ctx, off, v);
}

/* the idle state the bootloader leaves; 1 = usable */
static inline int
hsi2c_idle(const struct hsi2c_io *io, struct hsi2c_diag *d)
{
	uint32_t ctl, conf, usi, ts;

	if (!hsi2c_rd(io, HSI2C_CTL, &ctl) || !hsi2c_rd(io, HSI2C_CONF, &conf) || !hsi2c_rd(io, HSI2C_USI_CON, &usi) ||
	    !hsi2c_rd(io, HSI2C_TRANS_STATUS, &ts)) {
		return 0;
	}
	d->trans_status = ts;
	return (ctl & HSI2C_MASTER) && (conf & HSI2C_AUTO_MODE) && (usi & 1u) == 0 && !(ts & HSI2C_MASTER_BUSY) &&
	       ((ts & 0xfu) == 0u || (ts & 0xfu) == 1u);
}

/* one message (i2c-exynos5.c:769-892): set up and start; data handled by the caller */
static inline int
hsi2c_start(const struct hsi2c_io *io, uint32_t addr7, int rd, uint32_t len, int stop)
{
	uint32_t ctl, ac, to, st, a, trig;

	if (!hsi2c_rd(io, HSI2C_CTL, &ctl) || !hsi2c_rd(io, HSI2C_AUTO_CONF, &ac) || !hsi2c_rd(io, HSI2C_TIMEOUT, &to)) {
		return HSI2C_E_FAULT;
	}
	if (!io->wr(io->ctx, HSI2C_TIMEOUT, to & ~HSI2C_TIMEOUT_EN) || !io->wr(io->ctx, HSI2C_TRAILING_CTL, 0xffffffu)) {
		return HSI2C_E_FAULT;
	}
	trig = len >= HSI2C_TRIG_MAX ? HSI2C_TRIG_MAX : len;
	if (trig <= ((ctl >> 12) & 3u)) {
		trig = (ctl >> 12) & 3u;
	}
	if (!io->wr(io->ctx, HSI2C_FIFO_CTL, HSI2C_RXFIFO_EN | HSI2C_TXFIFO_EN | (trig << 4) | (trig << 16))) {
		return HSI2C_E_FAULT;
	}
	if (rd) {
		ctl = (ctl & ~HSI2C_TXCHON) | HSI2C_RXCHON;
		ac |= HSI2C_READ_WRITE;
	} else {
		ctl = (ctl & ~HSI2C_RXCHON) | HSI2C_TXCHON;
		ac &= ~HSI2C_READ_WRITE;
	}
	if (!hsi2c_rd(io, HSI2C_INT_STATUS, &st) || !io->wr(io->ctx, HSI2C_INT_STATUS, st)) {   /* clr_pend_irq :369-373 */
		return HSI2C_E_FAULT;
	}
	ac = stop ? (ac | HSI2C_STOP_AFTER_TRANS) : (ac & ~HSI2C_STOP_AFTER_TRANS);
	if (!hsi2c_rd(io, HSI2C_ADDR, &a)) {
		return HSI2C_E_FAULT;
	}
	a &= ~((0x3ffu << 10) | 0x3ffu | (0xffu << 24));
	a |= (0x7u << 24) | ((addr7 & 0x7fu) << 10);
	if (!io->wr(io->ctx, HSI2C_ADDR, a) || !io->wr(io->ctx, HSI2C_CTL, ctl) ||
	    !io->wr(io->ctx, HSI2C_INT_ENABLE, HSI2C_INT_TRANSFER_DONE)) {
		return HSI2C_E_FAULT;
	}
	ac = (ac & ~0xffffu) | len;
	if (!io->wr(io->ctx, HSI2C_AUTO_CONF, ac) || !hsi2c_rd(io, HSI2C_AUTO_CONF, &ac) ||
	    !io->wr(io->ctx, HSI2C_AUTO_CONF, ac | HSI2C_MASTER_RUN)) {
		return HSI2C_E_FAULT;
	}
	return HSI2C_OK;
}

/*
 * Read n (1..16) bytes from register reg of device addr7: message 1 = write [reg] without STOP, message 2 = read n with STOP
 * (repeated start; required by the MAX77759: "corrupt reads w/o Rs", max1720x_battery.c:5943-5967).
 */
static inline int
hsi2c_read_reg(const struct hsi2c_io *io, uint32_t addr7, uint32_t reg, uint8_t *buf, uint32_t n, struct hsi2c_diag *d)
{
	uint32_t is = 0, fs = 0, v;
	uint64_t t0, lim;
	int e;

	d->step = d->int_status = d->trans_status = d->fifo_status = d->got = 0;
	if (addr7 > 0x7fu || reg > 0xffu || n < 1u || n > HSI2C_FIFO_SIZE || !io->tick_hz || !io->timeout_us) {
		return HSI2C_E_ARG;
	}
	if (!hsi2c_idle(io, d)) {
		return HSI2C_E_STATE;
	}
	lim = io->tick_hz * io->timeout_us / 1000000u;
	/* message 1: the register byte */
	d->step = 1;
	e = hsi2c_start(io, addr7, 0, 1, 0);
	if (e) {
		return e;
	}
	if (!hsi2c_rd(io, HSI2C_FIFO_STATUS, &fs)) {
		return HSI2C_E_FAULT;
	}
	if ((fs & HSI2C_TX_FIFO_LVL) >= HSI2C_FIFO_SIZE || !io->wr(io->ctx, HSI2C_TX_DATA, reg)) {
		return HSI2C_E_FAULT;
	}
	t0 = io->ticks(io->ctx);
	for (;;) {
		if (!hsi2c_rd(io, HSI2C_INT_STATUS, &is) || !hsi2c_rd(io, HSI2C_FIFO_STATUS, &fs)) {
			return HSI2C_E_FAULT;
		}
		d->int_status = is;
		d->fifo_status = fs;
		if (is & HSI2C_INT_CHK_TRANS_STATE) {
			(void)hsi2c_rd(io, HSI2C_TRANS_STATUS, &d->trans_status);
			return HSI2C_E_NACK;
		}
		if ((is & HSI2C_INT_TRANSFER_DONE) && (fs & HSI2C_TX_FIFO_EMPTY)) {
			if (!io->wr(io->ctx, HSI2C_INT_STATUS, is)) {
				return HSI2C_E_FAULT;
			}
			break;
		}
		if (io->ticks(io->ctx) - t0 > lim) {
			(void)hsi2c_rd(io, HSI2C_TRANS_STATUS, &d->trans_status);
			return HSI2C_E_TX_TIMEOUT;
		}
	}
	/* message 2: read n bytes, STOP */
	d->step = 2;
	e = hsi2c_start(io, addr7, 1, n, 1);
	if (e) {
		return e;
	}
	t0 = io->ticks(io->ctx);
	while (d->got < n) {
		if (!hsi2c_rd(io, HSI2C_FIFO_STATUS, &fs)) {
			return HSI2C_E_FAULT;
		}
		d->fifo_status = fs;
		if (!(fs & HSI2C_RX_FIFO_EMPTY)) {
			if (!hsi2c_rd(io, HSI2C_RX_DATA, &v)) {
				return HSI2C_E_FAULT;
			}
			buf[d->got++] = (uint8_t)v;
			continue;
		}
		if (!hsi2c_rd(io, HSI2C_INT_STATUS, &is)) {
			return HSI2C_E_FAULT;
		}
		d->int_status = is;
		if (is & HSI2C_INT_CHK_TRANS_STATE) {
			(void)hsi2c_rd(io, HSI2C_TRANS_STATUS, &d->trans_status);
			return HSI2C_E_NACK;
		}
		if (io->ticks(io->ctx) - t0 > lim) {
			(void)hsi2c_rd(io, HSI2C_TRANS_STATUS, &d->trans_status);
			return HSI2C_E_RX_TIMEOUT;
		}
	}
	/* scl-clk-stretching (DT samsung,scl-clk-stretching): wait for the master to settle back (:925-941), bounded */
	d->step = 3;
	t0 = io->ticks(io->ctx);
	for (;;) {
		if (!hsi2c_rd(io, HSI2C_TRANS_STATUS, &d->trans_status)) {
			return HSI2C_E_FAULT;
		}
		if ((d->trans_status & 0xfu) == 1u || io->ticks(io->ctx) - t0 > lim) {
			break;
		}
	}
	if (hsi2c_rd(io, HSI2C_INT_STATUS, &is) && is) {
		(void)io->wr(io->ctx, HSI2C_INT_STATUS, is);   /* leave nothing pending, as clr_pend_irq does */
	}
	return HSI2C_OK;
}

#endif /* SWEET_HSI2C_H */
