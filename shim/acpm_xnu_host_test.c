/*
 * Host test of bsd/dev/sweet_acpm.h (xnu patch 0182, extracted by build.sh): the ACPM PMIC READ transaction of the XNU power-key
 * driver against a simulated APM, with the gs201 channel geometry observed on cheetah (soc.json gs201 acpm: initdata 0xA000,
 * table 0x9270, stride 0x48, channel 2, q_len 5, element 16 bytes). Checks the result, every write it makes, and the refusals.
 */
#include <stdio.h>
#include <string.h>
#include "sweet_acpm.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define SRAM_SIZE 0x48000u
#define TAB       0x9270u
#define STRIDE    0x48u
#define CH        2u
#define QLEN      5u
/* channel 2's queue words and buffers (SRAM offsets) */
#define RX_REAR   0x20000u
#define RX_FRONT  0x20004u
#define TX_REAR   0x20008u
#define TX_FRONT  0x2000cu
#define RX_BASE   0x20100u
#define TX_BASE   0x20200u

static uint32_t sram[SRAM_SIZE / 4], mbox[0x1000 / 4];
static struct { int sp; uint32_t off, v; } wlog[64];
static int nw;
/* APM behaviour on the doorbell: 0 silent (timeout), 1 answer, 2 answer with error code, 3 answer with a wrong seq */
static int apm_mode;
static uint32_t pmic_value;
static uint64_t now_ticks;

static uint32_t *w(uint32_t off) { return &sram[off / 4]; }

static void
apm_run(void)
{
	uint32_t rr = *w(RX_REAR), rf = *w(RX_FRONT), tf = *w(TX_FRONT);

	if (apm_mode == 0 || rr == rf) {
		return;
	}
	uint32_t w0 = *w(RX_BASE + 16 * rr), w1 = *w(RX_BASE + 16 * rr + 4);
	uint32_t seq = (w0 >> 16) & 0x3f;
	EXPECT(w1 == 0);                                /* FUNC_READ only */
	EXPECT((w0 & 0xff) == 0x0a);                    /* STATUS1 */
	EXPECT(((w0 >> 8) & 0xf) == 1);                 /* PM block */
	EXPECT(((w0 >> 12) & 0xf) == 0);                /* speedy 0 */
	*w(TX_BASE + 16 * tf) = (apm_mode == 3 ? (seq % 63 + 1) : seq) << 16;
	*w(TX_BASE + 16 * tf + 4) = (pmic_value << 8) | (apm_mode == 2 ? 0x1u << 24 : 0);
	*w(TX_FRONT) = (tf + 1) % QLEN;
	*w(RX_REAR) = (rr + 1) % QLEN;
}

static int
rd(void *ctx, int sp, uint32_t off, uint32_t *v)
{
	(void)ctx;
	if (sp == SACPM_SRAM && off < SRAM_SIZE) { *v = sram[off / 4]; return 1; }
	if (sp == SACPM_MBOX && off < 0x1000) { *v = mbox[off / 4]; return 1; }
	return 0;
}

static int
wr(void *ctx, int sp, uint32_t off, uint32_t v)
{
	(void)ctx;
	if (nw < 64) { wlog[nw].sp = sp; wlog[nw].off = off; wlog[nw].v = v; nw++; }
	if (sp == SACPM_SRAM && off < SRAM_SIZE) { sram[off / 4] = v; return 1; }
	if (sp == SACPM_MBOX && off < 0x1000) {
		mbox[off / 4] = v;
		if (off == 0x40) { apm_run(); }
		return 1;
	}
	return 0;
}

static uint64_t ticks(void *ctx) { (void)ctx; return now_ticks += 10; }

static void
setup(void)
{
	memset(sram, 0, sizeof(sram));
	memset(mbox, 0, sizeof(mbox));
	nw = 0;
	*w(0xA000 + 0x08) = TAB;
	*w(0xA000 + 0x18) = 15;                 /* ipc_ap_max observed */
	for (uint32_t i = 0; i < 15; i++) {
		*w(TAB + i * STRIDE) = i;       /* id = index */
	}
	uint32_t d = TAB + CH * STRIDE;
	*w(d + 4 * SACPM_D_TYPE) = 1;
	*w(d + 4 * SACPM_D_RX_REAR) = RX_REAR;
	*w(d + 4 * SACPM_D_RX_FRONT) = RX_FRONT;
	*w(d + 4 * SACPM_D_RX_BASE) = RX_BASE;
	*w(d + 4 * SACPM_D_TX_REAR) = TX_REAR;
	*w(d + 4 * SACPM_D_TX_FRONT) = TX_FRONT;
	*w(d + 4 * SACPM_D_TX_BASE) = TX_BASE;
	*w(d + 4 * SACPM_D_Q_LEN) = QLEN;
	*w(d + 4 * SACPM_D_Q_ELEM) = 16;
	*w(RX_REAR) = *w(RX_FRONT) = 3;         /* both queues empty at 3/3, as observed */
	*w(TX_REAR) = *w(TX_FRONT) = 3;
}

/* every write the transaction made is one of the allowed words */
static int
writes_allowed(void)
{
	for (int i = 0; i < nw; i++) {
		uint32_t o = wlog[i].off;
		if (wlog[i].sp == SACPM_MBOX) {
			if (!((o == 0x40 || o == 0x24) && wlog[i].v == (1u << CH))) { return 0; }
		} else if (!(o == RX_FRONT || o == TX_REAR || (o >= RX_BASE && o < RX_BASE + 16 * QLEN))) {
			return 0;
		}
	}
	return 1;
}

int
main(void)
{
	struct sacpm_cfg c = { SRAM_SIZE, 0xA000, CH, 0, 1, 0x40, 0x24, STRIDE, 50000 };
	struct sacpm_io io = { NULL, rd, wr, ticks, 1000000 };
	uint32_t seq = 0, v = 0;
	int pub = -1;

	/* ok: pressed / released values come back, queues drained, status bit cleared */
	setup();
	apm_mode = 1;
	pmic_value = 0x13;
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, &pub) == SACPM_OK);
	EXPECT(v == 0x13 && pub == 1 && seq == 1);
	EXPECT(*w(RX_FRONT) == 4 && *w(RX_REAR) == 4 && *w(TX_REAR) == 4 && *w(TX_FRONT) == 4);
	EXPECT(nw == 8);                        /* 4 slot words, front, doorbell, reply rear, INTCR0 */
	EXPECT(writes_allowed());
	EXPECT(mbox[0x24 / 4] == (1u << CH));
	pmic_value = 0x12;
	nw = 0;
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, &pub) == SACPM_OK && v == 0x12 && seq == 2);
	EXPECT(*w(RX_FRONT) == 0);              /* wraps at q_len */
	for (int i = 0; i < 70; i++) {          /* seq stays in 1..63 */
		EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, NULL) == SACPM_OK);
		EXPECT(seq >= 1 && seq <= 63);
	}
	EXPECT(writes_allowed());

	/* busy: a request someone else left (front != rear) -> nothing written */
	setup();
	*w(RX_FRONT) = 4;
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, &pub) == SACPM_E_BUSY && pub == 0 && nw == 0);
	setup();
	*w(TX_FRONT) = 4;                       /* an unread reply */
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, &pub) == SACPM_E_BUSY && nw == 0);

	/* silent APM: timeout after publishing, reply side untouched */
	setup();
	apm_mode = 0;
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, &pub) == SACPM_E_TIMEOUT && pub == 1);
	EXPECT(*w(TX_REAR) == 3 && mbox[0x24 / 4] == 0 && writes_allowed());

	/* error code / wrong seq in the reply */
	setup();
	apm_mode = 2;
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, &pub) == SACPM_E_RET);
	setup();
	apm_mode = 3;
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, &pub) == SACPM_E_REPLY);

	/* descriptor problems: nothing written */
	setup();
	*w(TAB + CH * STRIDE) = 7;              /* channel 2 not found at index 2 */
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, &pub) == SACPM_E_DESC && nw == 0);
	setup();
	*w(TAB + CH * STRIDE + 4 * SACPM_D_Q_ELEM) = 32;
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, &pub) == SACPM_E_DESC && nw == 0);
	setup();
	*w(TAB + CH * STRIDE + 4 * SACPM_D_TX_BASE) = RX_BASE + 16;     /* overlapping queues */
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, &pub) == SACPM_E_DESC && nw == 0);
	setup();
	*w(0xA000 + 0x18) = 0;
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x0a, &v, &pub) == SACPM_E_DESC && nw == 0);
	setup();
	EXPECT(sacpm_pmic_read(&c, &io, &seq, 0x100, &v, &pub) == SACPM_E_ARG && nw == 0);

	/* key edges: the observed 0x12 / 0x13 sequence */
	{
		struct sacpm_key k = { 0, 0 };
		EXPECT(sacpm_key_update(&k, 0x12, 0) == -1);    /* first read: state only */
		EXPECT(sacpm_key_update(&k, 0x12, 0) == -1);
		EXPECT(sacpm_key_update(&k, 0x13, 0) == 1);
		EXPECT(sacpm_key_update(&k, 0x13, 0) == -1);
		EXPECT(sacpm_key_update(&k, 0x12, 0) == 0);
		struct sacpm_key h = { 0, 0 };
		EXPECT(sacpm_key_update(&h, 0x13, 0) == -1 && h.down == 1);   /* held at boot: no event */
		EXPECT(sacpm_key_update(&h, 0x12, 0) == 0);
	}

	if (fails) {
		printf("acpm_xnu_host_test: %d failure(s)\n", fails);
		return 1;
	}
	printf("acpm_xnu_host_test: ok\n");
	return 0;
}
