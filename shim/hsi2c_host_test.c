/*
 * Host test of shim/hsi2c.h: the polled HSI2C register read against a simulated controller + device. Starts from the register
 * state observed on cheetah (logs/cycle-20261119T143138Z.log I2CSTATE). Checks the bytes read, that the only byte sent to the
 * device is the register number, the repeated start (no STOP after message 1), and the refusals / NACK / timeout paths.
 */
#include <stdio.h>
#include <string.h>
#include "hsi2c.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint32_t r[0x100 / 4];
static uint8_t dev_regs[256];
static uint32_t dev_addr = 0x36, ptr, tx_sent[8], ntx, rxq[32], nrx, rxh, stops_after_write, msgs;
static int silent;              /* controller never completes */
static uint64_t now;

#define R(o) r[(o) / 4]

static void
reset_state(void)
{
	memset(r, 0, sizeof(r));
	R(HSI2C_CTL) = 0x48;
	R(HSI2C_FIFO_CTL) = 0x00080083;
	R(HSI2C_TRAILING_CTL) = 0x00FFFFFF;
	R(HSI2C_INT_ENABLE) = 0x80;
	R(HSI2C_FIFO_STATUS) = 0x01000100;
	R(HSI2C_CONF) = 0x980110FF;
	R(HSI2C_AUTO_CONF) = 0x00030001;
	R(HSI2C_TIMEOUT) = 0xFF;
	R(HSI2C_TRANS_STATUS) = 0x00080001;
	R(HSI2C_ADDR) = 0x9400;
	R(HSI2C_USI_CON) = 0;
	ntx = nrx = rxh = stops_after_write = msgs = 0;
	silent = 0;
}

static void
run(void)
{
	uint32_t ac = R(HSI2C_AUTO_CONF), len = ac & 0xffff, a = (R(HSI2C_ADDR) >> 10) & 0x7f;

	msgs++;
	if (silent) {
		return;
	}
	if (a != dev_addr) {
		R(HSI2C_INT_STATUS) |= 1u << 10;        /* NODEV */
		return;
	}
	if (!(ac & HSI2C_READ_WRITE)) {
		if (ac & HSI2C_STOP_AFTER_TRANS) {
			stops_after_write++;
		}
		/* bytes were queued in TX before or after MASTER_RUN; done when written (see wr) */
		return;
	}
	for (uint32_t i = 0; i < len; i++) {
		rxq[nrx++] = dev_regs[(ptr + i) & 0xff];
	}
	R(HSI2C_FIFO_STATUS) &= ~HSI2C_RX_FIFO_EMPTY;
	R(HSI2C_INT_STATUS) |= HSI2C_INT_TRANSFER_DONE;
	R(HSI2C_TRANS_STATUS) = 0x00080001;
}

static int
rd(void *ctx, uint32_t off, uint32_t *v)
{
	(void)ctx;
	if (off >= 0x100) {
		return 0;
	}
	if (off == HSI2C_RX_DATA) {
		*v = rxh < nrx ? rxq[rxh++] : 0;
		if (rxh >= nrx) {
			R(HSI2C_FIFO_STATUS) |= HSI2C_RX_FIFO_EMPTY;
		}
		return 1;
	}
	*v = r[off / 4];
	return 1;
}

static int
wr(void *ctx, uint32_t off, uint32_t v)
{
	(void)ctx;
	if (off >= 0x100) {
		return 0;
	}
	if (off == HSI2C_INT_STATUS) {
		R(off) &= ~v;           /* write 1 to clear */
		return 1;
	}
	if (off == HSI2C_TX_DATA) {
		if (ntx < 8) {
			tx_sent[ntx++] = v;
		}
		if (!silent && ((R(HSI2C_ADDR) >> 10) & 0x7f) == dev_addr) {
			ptr = v & 0xff;
			R(HSI2C_INT_STATUS) |= HSI2C_INT_TRANSFER_DONE;
			R(HSI2C_FIFO_STATUS) |= HSI2C_TX_FIFO_EMPTY;
		}
		return 1;
	}
	r[off / 4] = v;
	if (off == HSI2C_AUTO_CONF && (v & HSI2C_MASTER_RUN)) {
		r[off / 4] = v & ~HSI2C_MASTER_RUN;
		run();
	}
	return 1;
}

static uint64_t ticks(void *ctx) { (void)ctx; return now += 1; }

int
main(void)
{
	struct hsi2c_io io = { NULL, rd, wr, ticks, 1000000, 100000 };
	struct hsi2c_diag d;
	uint8_t b[16];

	for (int i = 0; i < 256; i++) {
		dev_regs[i] = (uint8_t)(i * 7 + 3);
	}
	dev_regs[0x21] = 0x20;  /* DevName 0x6220 LSB first */
	dev_regs[0x22] = 0x62;

	/* DevName word read */
	reset_state();
	memset(b, 0, sizeof(b));
	EXPECT(hsi2c_read_reg(&io, 0x36, 0x21, b, 2, &d) == HSI2C_OK);
	EXPECT(b[0] == 0x20 && b[1] == 0x62 && (b[1] << 8 | b[0]) >> 8 == 0x62);
	EXPECT(ntx == 1 && tx_sent[0] == 0x21);        /* only the register number went to the device */
	EXPECT(stops_after_write == 0);                 /* repeated start */
	EXPECT(msgs == 2);
	EXPECT((R(HSI2C_ADDR) >> 24) == 0x7 && ((R(HSI2C_ADDR) >> 10) & 0x7f) == 0x36);
	EXPECT((R(HSI2C_AUTO_CONF) & HSI2C_STOP_AFTER_TRANS) && (R(HSI2C_AUTO_CONF) & HSI2C_READ_WRITE));
	EXPECT(R(HSI2C_INT_STATUS) == 0);               /* nothing left pending */

	/* charger block, 5 bytes from 0xB4 */
	reset_state();
	dev_addr = 0x69;
	EXPECT(hsi2c_read_reg(&io, 0x69, 0xB4, b, 5, &d) == HSI2C_OK);
	for (int i = 0; i < 5; i++) {
		EXPECT(b[i] == dev_regs[0xB4 + i]);
	}
	EXPECT(ntx == 1 && tx_sent[0] == 0xB4);

	/* no device at the address: NACK, step 1 */
	reset_state();
	dev_addr = 0x36;
	EXPECT(hsi2c_read_reg(&io, 0x37, 0x00, b, 1, &d) == HSI2C_E_NACK && d.step == 1);

	/* controller not in the observed idle state: nothing written */
	reset_state();
	R(HSI2C_CONF) &= ~HSI2C_AUTO_MODE;
	{
		uint32_t snap[0x40];
		memcpy(snap, r, sizeof(snap));
		EXPECT(hsi2c_read_reg(&io, 0x36, 0x06, b, 2, &d) == HSI2C_E_STATE);
		EXPECT(memcmp(snap, r, sizeof(snap)) == 0 && ntx == 0);
	}
	reset_state();
	R(HSI2C_USI_CON) = 1;
	EXPECT(hsi2c_read_reg(&io, 0x36, 0x06, b, 2, &d) == HSI2C_E_STATE && ntx == 0);
	reset_state();
	R(HSI2C_TRANS_STATUS) = HSI2C_MASTER_BUSY | 0x9;
	EXPECT(hsi2c_read_reg(&io, 0x36, 0x06, b, 2, &d) == HSI2C_E_STATE && ntx == 0);

	/* silent controller: bounded timeout */
	reset_state();
	silent = 1;
	EXPECT(hsi2c_read_reg(&io, 0x36, 0x06, b, 2, &d) == HSI2C_E_TX_TIMEOUT);

	/* argument checks */
	reset_state();
	EXPECT(hsi2c_read_reg(&io, 0x80, 0x06, b, 2, &d) == HSI2C_E_ARG);
	EXPECT(hsi2c_read_reg(&io, 0x36, 0x100, b, 2, &d) == HSI2C_E_ARG);
	EXPECT(hsi2c_read_reg(&io, 0x36, 0x06, b, 0, &d) == HSI2C_E_ARG);
	EXPECT(hsi2c_read_reg(&io, 0x36, 0x06, b, 17, &d) == HSI2C_E_ARG);
	EXPECT(ntx == 0);

	if (fails) {
		printf("hsi2c_host_test: %d failure(s)\n", fails);
		return 1;
	}
	printf("hsi2c_host_test: ok\n");
	return 0;
}
