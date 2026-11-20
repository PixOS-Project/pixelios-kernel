/*
 * Host test of bsd/dev/sweet_wlan_alive.h (xnu patch 0185, extracted by build.sh): the READ-ONLY part of sweetwlan=7 after the CA7 release,
 * against a fake chip RAM shaped like the cheetah run (RAM 0x200000..0x4a0000, token 0xe8b4174b at 0x49fffc, observed run
 * cycle-20261120T000159Z). Cases (CR-27, one flipped signal each): alive after some polls, timeout, dead link, garbage shared / console /
 * trap pointers refused before any read through them (CR-20), console wrap-around, printable filter and line cut, print budget, a failed
 * precondition and a failed read. The fake bus fails the test on any read outside [base, end) or unaligned, and counts every read.
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "sweet_wlan_alive.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define BASE    0x200000u
#define END     0x4a0000u
#define TOKEN   0xe8b4174bu
#define SHADDR  0x3f1000u
#define CONS    0x3f2000u
#define RING    0x3f3000u
#define TRAPA   0x3f4000u

static uint32_t ram[(END - BASE) / 4u];
static struct {
	unsigned reads, oob, last_word_reads, delays, pre_calls, pre_fail_at, rd_fail_at;
	unsigned flip_after;            /* the last word becomes flip_to after this many reads of it (0 = never) */
	uint32_t flip_to;
	void (*on_delay)(unsigned n);   /* firmware activity between polls */
	char out[65536];
	unsigned outn, lines;
} f;

static void
w32(uint32_t bp, uint32_t v)
{
	ram[(bp - BASE) / 4u] = v;
}

static void
wbytes(uint32_t bp, const char *s, uint32_t n)
{
	uint32_t i;

	for (i = 0; i < n; i++) {
		uint32_t a = bp + i, *w = &ram[((a & ~3u) - BASE) / 4u];

		*w = (*w & ~(0xFFu << (8u * (a & 3u)))) | ((uint32_t)(uint8_t)s[i] << (8u * (a & 3u)));
	}
}

static int
frd(void *ctx, uint32_t bp, uint32_t *v)
{
	(void)ctx;
	f.reads++;
	if (f.rd_fail_at && f.reads == f.rd_fail_at) {
		return -1;
	}
	if ((bp & 3u) || bp < BASE || bp >= END) {
		f.oob++;
		*v = 0xDEADBEEFu;
		return 0;
	}
	if (bp == END - 4u) {
		f.last_word_reads++;
		if (f.flip_after && f.last_word_reads > f.flip_after) {
			w32(END - 4u, f.flip_to);
		}
	}
	*v = ram[(bp - BASE) / 4u];
	return 0;
}

static int
fpre(void *ctx)
{
	(void)ctx;
	f.pre_calls++;
	return f.pre_fail_at && f.pre_calls == f.pre_fail_at;
}

static void
fdelay(void *ctx, unsigned us)
{
	(void)ctx;
	(void)us;
	f.delays++;
	if (f.on_delay) {
		f.on_delay(f.delays);
	}
}

static void
fline(void *ctx, const char *s, unsigned n)
{
	(void)ctx;
	EXPECT(strlen(s) == n && n <= SWA_LINE_MAX - 2u);
	for (unsigned i = 0; i < n; i++) {
		EXPECT(s[i] >= 0x20 && s[i] <= 0x7E);
	}
	if (f.outn + n + 2 < sizeof f.out) {
		memcpy(f.out + f.outn, s, n);
		f.outn += n;
		f.out[f.outn++] = '|';
		f.out[f.outn] = 0;
	}
	f.lines++;
}

static const struct swa_bus bus = { frd, fpre, fdelay, fline, NULL };
static const struct swa_ram rr = { BASE, END };

static void
reset(void)
{
	memset(ram, 0, sizeof ram);
	memset(&f, 0, sizeof f);
	w32(END - 4u, TOKEN);
}

/* a running firmware: shared struct at SHADDR with a console of size sz at RING, text written from 0 */
static void
firmware(uint32_t flags, uint32_t sz, const char *text)
{
	w32(SHADDR + SWA_SH_FLAGS, flags);
	w32(SHADDR + SWA_SH_CONSOLE, CONS);
	w32(SHADDR + SWA_SH_TRAP, TRAPA);
	w32(SHADDR + SWA_SH_FWID, 0x12345678u);
	w32(SHADDR + SWA_SH_FLAGS2, 0x40u);
	w32(CONS + SWA_CO_BUF, RING);
	w32(CONS + SWA_CO_SIZE, sz);
	wbytes(RING, text, (uint32_t)strlen(text));
	w32(CONS + SWA_CO_IDX, (uint32_t)strlen(text));
}

static int
console_run(unsigned polls)
{
	struct swa_con c;
	int k = swa_con_open(&bus, &rr, CONS, 8192u, &c);
	unsigned i;

	for (i = 0; k == SWA_OK && i < polls; i++) {
		if (i) {
			fdelay(NULL, 500000);
		}
		k = swa_con_poll(&bus, &rr, &c);
	}
	swa_con_flush(&bus, &c);
	return k;
}

/* the wrap case: after the first poll the firmware writes 30 bytes that wrap the 64-byte ring */
static void
wrap_writer(unsigned n)
{
	if (n == 1) {
		wbytes(RING + 50u, "wrap-A..\nwrap-", 14);         /* 50..63, the end of the ring */
		wbytes(RING, "B end\nnext\nx\n", 13);              /* 0..12 */
		w32(CONS + SWA_CO_IDX, 13u);
	}
}

static void
move_ring(unsigned n)
{
	if (n == 1) {
		w32(CONS + SWA_CO_BUF, RING + 0x100u);
	}
}

int
main(void)
{
	uint32_t a = 0, w[SWA_SH_WORDS], t[SWA_TR_N], bsz = 0, buf = 0, idx = 0;
	unsigned n = 0, r0;
	int k;

	/* 1. alive: the token stays for 5 polls, then the shared address appears */
	reset();
	f.flip_after = 5;
	f.flip_to = SHADDR;
	firmware(7u | SWA_F_ASSERT_BUILT, 1024u, "RTE (PCIE-MSG_BUF) 20.1 on BCM4389\nhello\n");
	k = swa_wait_shared(&bus, &rr, TOKEN, 200, 10000, &a, &n);
	EXPECT(k == SWA_OK && a == SHADDR && n == 6 && f.delays == 5 && f.pre_calls == 6 && f.reads == 6);
	EXPECT(swa_read_shared(&bus, &rr, a, w) == SWA_OK && w[0] == (7u | SWA_F_ASSERT_BUILT) && w[SWA_SH_CONSOLE / 4] == CONS && w[SWA_SH_FWID / 4] == 0x12345678u &&
	    w[SWA_SH_FLAGS2 / 4] == 0x40u);
	EXPECT(swa_ver_ok(w[0]) && !swa_ver_ok(8u) && swa_ver_ok(5u));
	EXPECT(console_run(3) == SWA_OK && f.lines == 2 && strcmp(f.out, "RTE (PCIE-MSG_BUF) 20.1 on BCM4389|hello|") == 0);
	EXPECT(f.oob == 0);

	/* 2. timeout: the token never changes; exactly 200 reads and 199 delays, the last word only */
	reset();
	k = swa_wait_shared(&bus, &rr, TOKEN, 200, 10000, &a, &n);
	EXPECT(k == SWA_WAIT && a == TOKEN && n == 200 && f.reads == 200 && f.last_word_reads == 200 && f.delays == 199);
	reset();
	w32(END - 4u, 0);       /* 0 also means "not yet" */
	EXPECT(swa_wait_shared(&bus, &rr, TOKEN, 3, 1, &a, &n) == SWA_WAIT && n == 3);

	/* 3. dead link: all-ones */
	reset();
	f.flip_after = 1;
	f.flip_to = 0xFFFFFFFFu;
	EXPECT(swa_wait_shared(&bus, &rr, TOKEN, 200, 1, &a, &n) == SWA_DEAD && n == 2);

	/* 4. garbage shared addresses: refused by the classifier, no read through them */
	{
		static const uint32_t bad[] = { 0x10u, BASE - 4u, END - 4u, END, END - 4u - SWA_SH_BYTES + 4u, SHADDR + 2u, 0xFFFFFFF0u, 0x80000000u };
		unsigned i;

		for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
			reset();
			f.flip_after = 1;
			f.flip_to = bad[i];
			EXPECT(swa_wait_shared(&bus, &rr, TOKEN, 10, 1, &a, &n) == SWA_BAD && a == bad[i] && n == 2);
			r0 = f.reads;
			EXPECT(swa_read_shared(&bus, &rr, a, w) == SWA_BAD && f.reads == r0);
		}
		/* the highest accepted struct ends right below the pointer word */
		EXPECT(swa_shared_kind(END - 4u - SWA_SH_BYTES, TOKEN, &rr) == SWA_OK);
		EXPECT(swa_shared_kind(BASE, TOKEN, &rr) == SWA_OK);
		EXPECT(swa_shared_kind(TOKEN, TOKEN, &rr) == SWA_WAIT);
	}
	/* an unusable RAM description refuses everything */
	{
		static const struct swa_ram bad1 = { BASE, BASE + 4u }, bad2 = { BASE + 2u, END }, bad3 = { END, BASE };

		EXPECT(swa_shared_kind(BASE, TOKEN, &bad1) == SWA_BAD && swa_shared_kind(BASE + 4u, TOKEN, &bad2) == SWA_BAD && swa_shared_kind(BASE, TOKEN, &bad3) == SWA_BAD);
		reset();
		EXPECT(swa_wait_shared(&bus, &rr, TOKEN, 10, 1, &a, &n) == SWA_WAIT);
		EXPECT(swa_wait_shared(&bus, &bad3, TOKEN, 10, 1, &a, &n) == SWA_BAD && n == 0);
	}

	/* 5. garbage console: address, buffer (also wrapping), size 0 / too big, idx > size: refused, the ring is never read */
	{
		static const uint32_t cbad[][3] = {       /* console_addr, buf, size */
			{ 0x10u, RING, 64u }, { END - 8u, RING, 64u }, { CONS + 1u, RING, 64u },
			{ CONS, 0x1000u, 64u }, { CONS, END - 32u, 64u }, { CONS, 0xFFFFF000u, 0x2000u }, { CONS, RING, 0u }, { CONS, RING, SWA_CON_MAX + 1u },
		};
		struct swa_con c;
		unsigned i;

		for (i = 0; i < sizeof cbad / sizeof cbad[0]; i++) {
			reset();
			firmware(7u, 64u, "x\n");
			w32(CONS + SWA_CO_BUF, cbad[i][1]);
			w32(CONS + SWA_CO_SIZE, cbad[i][2]);
			r0 = f.reads;
			EXPECT(swa_con_open(&bus, &rr, cbad[i][0], 8192u, &c) == SWA_BAD);
			EXPECT(f.reads - r0 <= SWA_CO_BYTES / 4u);   /* the header at most, never the ring */
			EXPECT(f.lines == 0 && f.oob == 0);
		}
		reset();
		firmware(7u, 64u, "x\n");
		w32(CONS + SWA_CO_IDX, 65u);            /* dhd_pcie.c:4732 */
		EXPECT(swa_con_open(&bus, &rr, CONS, 8192u, &c) == SWA_BAD);
		reset();
		firmware(7u, SWA_CON_MAX, "max size ok\n");
		EXPECT(console_run(1) == SWA_OK && strcmp(f.out, "max size ok|") == 0);
		/* a buffer that moves between polls is refused */
		reset();
		firmware(7u, 64u, "a\n");
		f.on_delay = move_ring;
		EXPECT(console_run(2) == SWA_BAD && f.lines == 1);
		EXPECT(swa_con_hdr(&bus, &rr, CONS, &buf, &bsz, &idx) == SWA_OK && buf == RING + 0x100u);
	}

	/* 6. garbage trap pointer refused, a good one read */
	reset();
	EXPECT(swa_read_trap(&bus, &rr, END - 0x40u, t) == SWA_BAD && f.reads == 0);
	EXPECT(swa_read_trap(&bus, &rr, TRAPA + 2u, t) == SWA_BAD && f.reads == 0);
	w32(TRAPA, 0x4u);
	w32(TRAPA + 4u, 0x2a1234u);
	w32(TRAPA + SWA_TR_LR, 0x2b0000u);
	w32(TRAPA + SWA_TR_PC, 0x2c0000u);
	EXPECT(swa_read_trap(&bus, &rr, TRAPA, t) == SWA_OK && t[0] == 4u && t[1] == 0x2a1234u && t[4] == 0x2b0000u && t[5] == 0x2c0000u);

	/* 7. wrap-around: ring of 64, the first poll prints up to idx 50, then the writer wraps to idx 13 */
	reset();
	firmware(7u, 64u, "0123456789012345678901234567890123456789start....\n");
	f.on_delay = wrap_writer;
	EXPECT(console_run(2) == SWA_OK);
	EXPECT(strcmp(f.out, "0123456789012345678901234567890123456789start....|wrap-A..|wrap-B end|next|x|") == 0);
	EXPECT(f.oob == 0);

	/* 8. printable filter, CR dropped, TAB to space, long line cut at SWA_LINE_MAX - 2 */
	{
		char lng[400];

		reset();
		firmware(7u, 1024u, "a\tb\rc\x01\x7f" "d\n");
		EXPECT(console_run(1) == SWA_OK && strcmp(f.out, "a bc..d|") == 0);
		reset();
		memset(lng, 'L', 300);
		lng[300] = '\n';
		lng[301] = 0;
		firmware(7u, 1024u, lng);
		EXPECT(console_run(1) == SWA_OK && f.lines == 2 && strlen(f.out) == 300u + 2u && f.out[SWA_LINE_MAX - 2u] == '|');
	}

	/* 9. budget: only the first budget bytes are printed */
	{
		struct swa_con c;

		reset();
		firmware(7u, 1024u, "0123456789\nabcdef\n");
		EXPECT(swa_con_open(&bus, &rr, CONS, 11u, &c) == SWA_OK && swa_con_poll(&bus, &rr, &c) == SWA_OK);
		swa_con_flush(&bus, &c);
		EXPECT(c.bytes == 11u && c.dropped == 7u && strcmp(f.out, "0123456789|") == 0);
		/* an unchanged idx reads nothing more */
		r0 = f.reads;
		EXPECT(swa_con_poll(&bus, &rr, &c) == SWA_OK && f.reads - r0 == SWA_CO_BYTES / 4u);
	}

	/* 10. a failed precondition and a failed read stop the poll */
	reset();
	f.pre_fail_at = 3;
	EXPECT(swa_wait_shared(&bus, &rr, TOKEN, 200, 1, &a, &n) == SWA_PRE && n == 2 && f.reads == 2);
	reset();
	f.rd_fail_at = 4;
	EXPECT(swa_wait_shared(&bus, &rr, TOKEN, 200, 1, &a, &n) == SWA_RDERR && n == 4);
	reset();
	firmware(7u, 64u, "abc\n");
	f.rd_fail_at = 2;
	EXPECT(swa_read_shared(&bus, &rr, SHADDR, w) == SWA_RDERR);

	EXPECT(f.oob == 0);
	if (fails) {
		printf("wlan_alive_host_test: %d failure(s)\n", fails);
		return 1;
	}
	printf("wlan_alive_host_test: ok\n");
	return 0;
}
