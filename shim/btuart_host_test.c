/*
 * Host test of shim/btuart.h: the polled USI-v2 UART driver against a simulated UART (256-byte RX FIFO, UFSTAT count/full
 * bits, TX drained instantly into a fake BCM controller) starting from the register state observed on cheetah 2026-11-19
 * (UART regs 0, USI_CON 1, USI_OPTION 1). Checks the divisor, the setup write sequence and that only allowlisted registers are
 * written, HCI_Reset + Read_Local_Version round trips, a silent controller, a skipped unrelated event, malformed events and
 * argument checks. The fake controller's answers are test data, not captured from a BCM4389.
 */
#include <stdio.h>
#include <string.h>
#include "btuart.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint32_t r[0x100 / 4];
#define R(o) r[(o) / 4]

static uint8_t rxq[BTUART_FIFO_SIZE];
static uint32_t rxh, rxn;                       /* ring: head, count */
static uint8_t cmd[300];
static uint32_t ncmd;                           /* bytes of the H4 command being assembled by the fake controller */
static uint32_t log_off[64], log_val[64], nlog, refused, utxh_writes, urxh_empty_reads;
static int silent, inject_unrelated, inject_short, inject_badtype, inject_cs, inject_err;
static uint64_t now;

static void
reset_state(void)
{
	memset(r, 0, sizeof(r));
	R(BTUART_USI_CON) = 1;          /* observed: in reset */
	R(BTUART_USI_OPTION) = 1;
	R(0xCC) = 0x02010202;
	rxh = rxn = ncmd = nlog = refused = utxh_writes = urxh_empty_reads = 0;
	silent = inject_unrelated = inject_short = inject_badtype = inject_cs = inject_err = 0;
}

static void
rx_push(const uint8_t *b, uint32_t n)
{
	for (uint32_t i = 0; i < n && rxn < BTUART_FIFO_SIZE; i++) {
		rxq[(rxh + rxn++) % BTUART_FIFO_SIZE] = b[i];
	}
}

/* fake BCM controller: answers complete H4 commands */
static void
dev_cmd(void)
{
	uint32_t op = cmd[1] | (uint32_t)cmd[2] << 8;

	if (silent) {
		return;
	}
	if (inject_unrelated) {         /* e.g. a vendor event before the answer */
		static const uint8_t ev[] = { 0x04, 0xFF, 0x03, 0x01, 0x02, 0x03 };
		rx_push(ev, sizeof(ev));
	}
	if (inject_badtype) {
		static const uint8_t ev[] = { 0x02, 0x00, 0x00, 0x00, 0x00 };
		rx_push(ev, sizeof(ev));
		return;
	}
	if (inject_short) {             /* Command Complete with plen 2: no room for the opcode */
		static const uint8_t ev[] = { 0x04, 0x0E, 0x02, 0x01, 0x03 };
		rx_push(ev, sizeof(ev));
		return;
	}
	if (inject_cs) {                /* Command Status, unknown command */
		uint8_t ev[] = { 0x04, 0x0F, 0x04, 0x01, 0x01, (uint8_t)op, (uint8_t)(op >> 8) };
		rx_push(ev, sizeof(ev));
		return;
	}
	if (op == HCI_OP_RESET_) {
		static const uint8_t ev[] = { 0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00 };
		rx_push(ev, sizeof(ev));
	} else if (op == HCI_OP_READ_LOCAL_VER) {
		/* status 0, hci_ver 0x0b, hci_rev 0x1234, lmp_ver 0x0b, manufacturer 0x000F (Broadcom), lmp_subver 0x4321 */
		static const uint8_t ev[] = { 0x04, 0x0E, 0x0C, 0x01, 0x01, 0x10,
		                              0x00, 0x0b, 0x34, 0x12, 0x0b, 0x0F, 0x00, 0x21, 0x43 };
		rx_push(ev, sizeof(ev));
	}
}

static int
rd(void *ctx, uint32_t off, uint32_t *v)
{
	(void)ctx;
	if (off >= 0x100 || (off & 3)) {
		return 0;
	}
	if (off == BTUART_UFSTAT) {
		*v = rxn >= BTUART_FIFO_SIZE ? BTUART_UFSTAT_RXFULL : rxn;     /* TX count 0: drains instantly */
		return 1;
	}
	if (off == BTUART_URXH) {
		if (!rxn) {
			urxh_empty_reads++;
			*v = 0;
			return 1;
		}
		*v = rxq[rxh];
		rxh = (rxh + 1) % BTUART_FIFO_SIZE;
		rxn--;
		return 1;
	}
	if (off == BTUART_UERSTAT) {
		*v = (inject_err && rxn == 1) ? BTUART_UERSTAT_FRAME : 0;
		return 1;
	}
	*v = r[off / 4];
	return 1;
}

static int
wr_raw(void *ctx, uint32_t off, uint32_t v)
{
	(void)ctx;
	if (off >= 0x100 || (off & 3)) {
		return 0;
	}
	if (nlog < 64) {
		log_off[nlog] = off;
		log_val[nlog++] = v;
	}
	if (off == BTUART_UTXH) {
		utxh_writes++;
		if (ncmd < sizeof(cmd)) {
			cmd[ncmd++] = (uint8_t)v;
		}
		if (ncmd >= 4 && ncmd == 4u + cmd[3]) {
			dev_cmd();
			ncmd = 0;
		}
		return 1;
	}
	if (off == BTUART_UFCON) {
		if (v & BTUART_UFCON_RESETRX) {
			rxh = rxn = 0;
		}
		v &= ~(BTUART_UFCON_RESETRX | BTUART_UFCON_RESETTX);       /* model: self-clearing (OPEN 4) */
	}
	r[off / 4] = v;
	return 1;
}

/* the wr callback a caller installs: gate on the allowlist */
static int
wr(void *ctx, uint32_t off, uint32_t v)
{
	if (!btuart_wr_ok(off)) {
		refused++;
		return 0;
	}
	return wr_raw(ctx, off, v);
}

static uint64_t ticks(void *ctx) { (void)ctx; return now += 1; }

/* reference: the formula of btuart.h re-derived independently in floating point */
static void
ref_div(double clk, double baud, uint32_t *q, uint32_t *f)
{
	uint32_t div = (uint32_t)(clk / baud);
	if ((div & 15) != 15) {
		double erd = clk / div - baud, eru = clk / (div + 1) - baud;
		if ((erd < 0 ? -erd : erd) > (eru < 0 ? -eru : eru)) {
			div++;
		}
	}
	*q = (uint32_t)(clk / baud) / 16 - 1;
	*f = div & 15;
}

int
main(void)
{
	struct btuart_io io = { NULL, rd, wr, ticks, 1000000 };
	struct btuart_diag d;
	struct hci_local_version ver;
	uint32_t q, f, a, rq, rf, n;
	uint8_t out[16], b[4];

	/* divisor */
	EXPECT(btuart_divisor(24576000, 115200, &q, &f, &a) == BTUART_OK);
	ref_div(24576000.0, 115200.0, &rq, &rf);
	EXPECT(q == rq && f == rf && q == 12 && f == 5 && a == 24576000u / 213u);
	EXPECT(btuart_divisor(49187500, 115200, &q, &f, &a) == BTUART_OK);
	ref_div(49187500.0, 115200.0, &rq, &rf);
	EXPECT(q == rq && f == rf && q == 25 && f == 11 && a == 49187500u / 427u);
	EXPECT(btuart_divisor(24576000, 3000000, &q, &f, &a) == BTUART_E_BAUD);   /* div 8 < 16 */
	EXPECT(btuart_divisor(0, 115200, &q, &f, &a) == BTUART_E_ARG);
	EXPECT(btuart_divisor(24576000, 0, &q, &f, &a) == BTUART_E_ARG);
	EXPECT(btuart_divisor(200000000, 4000001, &q, &f, &a) == BTUART_E_ARG);
	EXPECT(btuart_divisor(200000000, 3000000, &q, &f, &a) == BTUART_OK);      /* div 66.7 -> 67: q 3, f 3 */
	EXPECT(q == 3 && f == 3);
	/* div & 15 == 15 is never rounded (x:1914): div 31 at 3199000/100000 leaves 3.19 % error -> refused */
	EXPECT(btuart_divisor(3199000, 100000, &q, &f, &a) == BTUART_E_BAUD);
	EXPECT(btuart_divisor(3100000, 100000, &q, &f, &a) == BTUART_OK && q == 0 && f == 15);

	/* write to an unconfigured port (observed state): refused, nothing sent */
	reset_state();
	EXPECT(btuart_write(&io, (const uint8_t *)"\x01\x03\x0c\x00", 4, 1000, &d) == BTUART_E_STATE && utxh_writes == 0);

	/* setup: write sequence, allowlist */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	{
		static const uint32_t eo[] = {
			BTUART_USI_CON, BTUART_USI_CON, BTUART_USI_OPTION, BTUART_UINTM, BTUART_UINTP, BTUART_UINTSP,
			BTUART_UMCON, BTUART_UINTM, BTUART_UFCON, BTUART_UCON,
			BTUART_UINTM, BTUART_UFCON, BTUART_UCON,
			BTUART_ULCON, BTUART_UBRDIV, BTUART_UFRACVAL, BTUART_UMCON, BTUART_UMCON };
		static const uint32_t ev[] = {
			1, 0, 2, 0xf, 0xf, 0xf,
			0x20, 0xf, 0x111, 0x3c5,
			0xf, 0x117, 0xf3c5,
			3, 12, 5, 0x30, 0x31 };
		EXPECT(nlog == sizeof(eo) / sizeof(eo[0]));
		for (uint32_t i = 0; i < nlog && i < sizeof(eo) / sizeof(eo[0]); i++) {
			if (log_off[i] != eo[i] || log_val[i] != ev[i]) {
				printf("  write %u: off 0x%02x val 0x%x, want 0x%02x 0x%x\n", i, log_off[i], log_val[i], eo[i], ev[i]);
				fails++;
			}
		}
		for (uint32_t i = 0; i < nlog; i++) {
			EXPECT(btuart_wr_ok(log_off[i]));
		}
	}
	EXPECT(refused == 0 && d.ubrdiv == 12 && d.ufracval == 5 && d.ucon == 0xf3c5);
	EXPECT(R(BTUART_UINTM) == 0xf && R(BTUART_USI_CON) == 0 && R(BTUART_UFCON) == 0x111);
	EXPECT(!btuart_wr_ok(BTUART_UTRSTAT) && !btuart_wr_ok(BTUART_UFSTAT) && !btuart_wr_ok(BTUART_URXH) &&
	       !btuart_wr_ok(BTUART_UERSTAT) && !btuart_wr_ok(0xCC) && !btuart_wr_ok(BTUART_UMSTAT));

	/* setup without flow control: AFC clear, RTS still raised */
	reset_state();
	EXPECT(btuart_setup(&io, 49187500, 115200, 0, &d) == BTUART_OK);
	EXPECT(R(BTUART_UMCON) == 0x21 && R(BTUART_UBRDIV) == 25 && R(BTUART_UFRACVAL) == 11);
	/* bad divisor: nothing written */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 3000000, 1, &d) == BTUART_E_BAUD && nlog == 0);

	/* HCI_Reset + Read_Local_Version */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	EXPECT(hci_reset(&io, 100000, &d) == BTUART_OK && d.evt == 0x0E && d.status == 0 && d.skipped == 0);
	EXPECT(utxh_writes == 4);
	memset(&ver, 0xa5, sizeof(ver));
	EXPECT(hci_read_local_version(&io, &ver, 100000, &d) == BTUART_OK);
	EXPECT(ver.status == 0 && ver.hci_ver == 0x0b && ver.hci_rev == 0x1234 && ver.lmp_ver == 0x0b &&
	       ver.manufacturer == 0x000F && ver.lmp_subver == 0x4321);
	EXPECT(urxh_empty_reads == 0 && rxn == 0);

	/* the raw command bytes */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	nlog = 0;
	silent = 1;
	EXPECT(hci_send_cmd(&io, 0xfc18, (const uint8_t *)"\x00\xc2\x01\x00", 4, 1000, &d) == BTUART_OK);
	EXPECT(nlog == 8 && log_val[0] == 0x01 && log_val[1] == 0x18 && log_val[2] == 0xfc && log_val[3] == 4 &&
	       log_val[5] == 0xc2);

	/* silent controller: bounded timeout, URXH never read on an empty FIFO */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	silent = 1;
	{
		uint64_t t0 = now;
		EXPECT(hci_reset(&io, 5000, &d) == BTUART_E_RX_TIMEOUT && d.got == 0);
		EXPECT(now - t0 < 20000);
	}
	EXPECT(urxh_empty_reads == 0);
	EXPECT(btuart_read(&io, b, 1, 100, &d) == BTUART_E_RX_TIMEOUT);

	/* an unrelated event is skipped */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	inject_unrelated = 1;
	EXPECT(hci_reset(&io, 100000, &d) == BTUART_OK && d.skipped == 1);

	/* Command Complete for another opcode is skipped too, then times out */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	EXPECT(hci_send_cmd(&io, HCI_OP_RESET_, 0, 0, 1000, &d) == BTUART_OK);
	EXPECT(hci_wait_cc(&io, HCI_OP_READ_LOCAL_VER, out, sizeof(out), &n, 5000, &d) == BTUART_E_RX_TIMEOUT && d.skipped == 1);

	/* too many unrelated events */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	for (int i = 0; i < 10; i++) {
		static const uint8_t ev[] = { 0x04, 0xFF, 0x01, 0x00 };
		rx_push(ev, sizeof(ev));
	}
	EXPECT(hci_wait_cc(&io, HCI_OP_RESET_, out, sizeof(out), &n, 100000, &d) == BTUART_E_SKIP);

	/* malformed: short Command Complete, non-event packet type */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	inject_short = 1;
	EXPECT(hci_reset(&io, 100000, &d) == BTUART_E_PROTO);
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	inject_badtype = 1;
	EXPECT(hci_reset(&io, 100000, &d) == BTUART_E_PROTO);
	/* truncated event (plen promises more than arrives) times out */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	{
		static const uint8_t ev[] = { 0x04, 0x0E, 0x04, 0x01, 0x03 };
		rx_push(ev, sizeof(ev));
	}
	EXPECT(hci_wait_cc(&io, HCI_OP_RESET_, out, sizeof(out), &n, 5000, &d) == BTUART_E_RX_TIMEOUT && d.got == 5);
	/* Command Status for our opcode */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	inject_cs = 1;
	EXPECT(hci_reset(&io, 100000, &d) == BTUART_E_CMD_STATUS && d.status == 0x01);
	/* return parameters larger than the buffer */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	EXPECT(hci_send_cmd(&io, HCI_OP_READ_LOCAL_VER, 0, 0, 1000, &d) == BTUART_OK);
	EXPECT(hci_wait_cc(&io, HCI_OP_READ_LOCAL_VER, out, 4, &n, 100000, &d) == BTUART_E_SPACE);
	/* RX line error */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	inject_err = 1;
	EXPECT(hci_reset(&io, 100000, &d) == BTUART_E_RXERR && d.uerstat == BTUART_UERSTAT_FRAME);

	/* argument checks */
	reset_state();
	EXPECT(btuart_setup(&io, 24576000, 115200, 1, &d) == BTUART_OK);
	EXPECT(hci_send_cmd(&io, 0x10000, 0, 0, 1000, &d) == BTUART_E_ARG);
	EXPECT(hci_send_cmd(&io, 0x0c03, 0, 1, 1000, &d) == BTUART_E_ARG);
	EXPECT(hci_send_cmd(&io, 0x0c03, out, 256, 1000, &d) == BTUART_E_ARG);
	EXPECT(hci_send_cmd(&io, 0x0c03, 0, 0, 0, &d) == BTUART_E_ARG);
	EXPECT(hci_wait_cc(&io, 0x0c03, out, sizeof(out), 0, 1000, &d) == BTUART_E_ARG);
	EXPECT(hci_wait_cc(&io, 0x0c03, 0, 4, &n, 1000, &d) == BTUART_E_ARG);
	EXPECT(hci_read_local_version(&io, 0, 1000, &d) == BTUART_E_ARG);
	EXPECT(btuart_read(&io, 0, 1, 1000, &d) == BTUART_E_ARG);
	EXPECT(btuart_write(&io, 0, 1, 1000, &d) == BTUART_E_ARG);
	EXPECT(utxh_writes == 0);
	{
		struct btuart_io z = io;
		z.tick_hz = 0;
		EXPECT(btuart_setup(&z, 24576000, 115200, 1, &d) == BTUART_E_ARG);
	}

	/* teardown */
	nlog = 0;
	EXPECT(btuart_teardown(&io) == BTUART_OK);
	EXPECT(nlog == 3 && log_off[0] == BTUART_UINTP && log_val[0] == 0xf && log_off[1] == BTUART_UINTM && log_val[1] == 0xf &&
	       log_off[2] == BTUART_UMCON && log_val[2] == 0x20);
	EXPECT(refused == 0);

	/* the allowlist gate in the caller's wr really refuses */
	EXPECT(wr(NULL, BTUART_UTRSTAT, 0) == 0 && refused == 1);

	if (fails) {
		printf("btuart_host_test: %d failure(s)\n", fails);
		return 1;
	}
	printf("btuart_host_test: ok\n");
	return 0;
}
