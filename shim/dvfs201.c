/*
 * dvfs201.c - gs201 (cheetah) ACPM DVFS read and opt-in requests (see dvfs201.h).
 * Freestanding, stack-only, no MMIO of its own.
 *
 * Source: the DVFS client is Linux exynos_acpm_get_rate / exynos_acpm_set_rate
 * (soc/gs cal-if/acpm_dvfs.c), the same mailbox code the reviewed gs101 CPU --dvfs,
 * GPU --gpu-clk and MIF --mif-clk paths use (acpm.c). gs201 channel and domain indexes:
 * soc/google/gs201/soc.json acpm.dvfs and its notes (captured cheetah DT, exynos-dm
 * acpm-ipc-channel 1, cal_id & 0xFFFF; fvmap type == index observed 2026-11-27).
 * Whether the gs201 firmware answers FREQ_GET on channel 1 and acts on a FREQ_REQ is
 * what this module finds out: every refusal and every non-answer is a console line.
 *
 * Hardware writer (DVFS201_WRITE). Publication review 2026-11-29:
 * docs/reviews/cheetah-pub-boot-r1.md (no blocker).
 */
#include <stdint.h>
#include "console.h"
#include "ramlog.h"
#include "acpm.h"
#include "dvfs201.h"

#if defined(DVFS201) && SOC_GS201 && defined(ACPM_DVFS_CH) && defined(ACPM_DVFS_NALL)

static const uint32_t d_idx[ACPM_DVFS_NALL] = { ACPM_DVFS_IDXS };
/* char arrays, not pointers: the shim has no absolute relocations */
static const char d_name[ACPM_DVFS_NALL][8] = { ACPM_DVFS_NAMES };

#ifdef DVFS201_WRITE
/* { idx, kHz } in request order, validated by tools/boards.py dvfs201_requests
 * (build.sh DVFS201_REQ) and again by acpm.c before anything is sent */
static const uint32_t r_req[][2] = { DVFS201_REQS };
#define N_REQ	(sizeof(r_req) / sizeof(r_req[0]))
#endif

static uint32_t put_txt(char *dst, uint32_t cap, uint32_t pos, const char *s)
{
	/* style-allow: assert audited object (dvfs201.o): bounded by cap and the NUL of s */
	while (*s && pos + 1 < cap)
		dst[pos++] = *s++;
	return pos;
}

static uint32_t put_dec(char *dst, uint32_t cap, uint32_t pos, uint32_t v)
{
	char t[10];
	uint32_t n = 0;

	/* style-allow: assert audited object (dvfs201.o): at most 10 digits, cap bounds the copy */
	t[n++] = (char)('0' + v % 10u);
	v /= 10u;
	for (uint32_t i = 1; i < sizeof(t) && v; i++) {
		t[n++] = (char)('0' + v % 10u);
		v /= 10u;
	}
	while (n && pos + 1 < cap)
		dst[pos++] = t[--n];
	return pos;
}

static uint32_t kv(char *line, uint32_t p, const char *k, uint32_t v)
{
	/* style-allow: assert audited object (dvfs201.o): formatting helper */
	p = put_txt(line, RAMLOG_LINE_MAX, p, k);
	return put_dec(line, RAMLOG_LINE_MAX, p, v);
}

static const char *name_of(uint32_t idx)
{
	/* style-allow: assert audited object (dvfs201.o): lookup, "?" for an unknown index */
	for (uint32_t i = 0; i < ACPM_DVFS_NALL; i++)
		if (d_idx[i] == idx)
			return d_name[i];
	return "?";
}

/* one transaction as one line; a failed one also prints its reason */
static void xline(const char *what, uint32_t dom, const struct acpm_xfer *x)
{
	char line[RAMLOG_LINE_MAX];
	uint32_t p;

	/* style-allow: assert audited object (dvfs201.o): a failed transaction is data to print */
	if (!x->seq && !x->err)
		return;
	p = put_txt(line, sizeof(line), 0, what);
	p = put_txt(line, sizeof(line), p, " ");
	p = put_txt(line, sizeof(line), p, name_of(dom));
	p = kv(line, p, " dom=", dom);
	p = kv(line, p, " seq=", x->seq);
	p = kv(line, p, " err=", (uint32_t)x->err);
	p = kv(line, p, " ret=", x->ret);
	p = kv(line, p, " val=", x->value);
	p = kv(line, p, " writes=", x->n);
	line[p] = 0;
	con_str("DVFS201", line);
	if (x->err) {
		p = put_txt(line, sizeof(line), 0, "GAP: ");
		p = put_txt(line, sizeof(line), p, what);
		p = put_txt(line, sizeof(line), p, ": ");
		p = put_txt(line, sizeof(line), p, acpm_why(x->why));
		line[p] = 0;
		con_str("DVFS201", line);
	}
}

/* "<what> <NAME> khz=<v>" */
static void kline(const char *what, uint32_t dom, uint32_t khz)
{
	char line[RAMLOG_LINE_MAX];
	uint32_t p = put_txt(line, sizeof(line), 0, what);

	/* style-allow: assert audited object (dvfs201.o): console helper */
	p = put_txt(line, sizeof(line), p, " ");
	p = put_txt(line, sizeof(line), p, name_of(dom));
	p = kv(line, p, " khz=", khz);
	line[p] = 0;
	con_str("DVFS201", line);
}

/* the gates of mifclk.c: a configured, verified DVFS channel whose descriptor validates
 * and whose queues are empty; 0 = refused (printed) */
static uint32_t gates(struct acpm_cfg *c)
{
	struct acpm_chan h;
	/* style-allow: sized-types int is the status type of acpm_describe */
	int e;

	/* style-allow: assert audited object (dvfs201.o): every refusal is printed */
	if (!c->dvfs_ch || !c->layout_verified || !c->elem_unit_verified || !counter_freq()) {
		con_str("DVFS201", "GAP: gate: no DVFS channel / layout or elem unit unverified"
			" / no timer, nothing sent");
		return 0;
	}
	c->ch_id = c->dvfs_ch;
	e = acpm_describe(c, &h);
	if (e) {
		con_str("DVFS201", "GAP: gate: DVFS channel descriptor refused, nothing sent:");
		con_str("DVFS201", acpm_why(h.why));
		return 0;
	}
	if (h.rr != h.rf || h.sr != h.sf) {
		con_str("DVFS201", "GAP: gate: ACPM DVFS queues not empty, nothing sent");
		return 0;
	}
	return 1;
}

/* GET one domain into *khz (0 on failure); returns the acpm status */
static int get_dom(const struct acpm_cfg *c, uint32_t dom, uint32_t *khz, const char *what)
{
	struct acpm_trace t;
	/* style-allow: sized-types int is the status type of the acpm_* calls */
	int e;

	/* style-allow: assert audited object (dvfs201.o): a refused GET is printed and handled */
	acpm_xfer_zero(&t.a);
	acpm_xfer_zero(&t.b);
	t.seq = 1;
	t.n = 0;
	*khz = 0;
	e = acpm_dvfs_get(c, dom, khz, &t);
	xline(what, dom, &t.a);
	if (!e)
		kline(what, dom, *khz);
	return e;
}

void dvfs201_run(void)
{
	struct acpm_cfg c;
	uint32_t khz, bad = 0;

	/* style-allow: assert audited object (dvfs201.o): every outcome is a console line */
	con_str("DVFS201",
		"start: FREQ_GET of every soc.json DVFS domain (gs201, channel ACPM_DVFS_CH)");
	acpm_cfg_init(&c);
	if (!gates(&c))
		return;
	for (uint32_t i = 0; i < ACPM_DVFS_NALL; i++)
		bad += get_dom(&c, d_idx[i], &khz, "get before") != 0;
	if (bad) {
		con_str("DVFS201", "GAP: a FREQ_GET failed: nothing is requested");
		return;
	}
#ifdef DVFS201_WRITE
	for (uint32_t r = 0; r < N_REQ; r++) {
		struct acpm_trace t;
		/* style-allow: sized-types int is the status type of the acpm_* calls */
		int e;

		acpm_xfer_zero(&t.a);
		acpm_xfer_zero(&t.b);
		t.seq = 1;
		t.n = 0;
		kline("request", r_req[r][0], r_req[r][1]);
		e = acpm_dvfs_set201(&c, r_req[r][0], r_req[r][1], &t);
		xline("request pre-read", r_req[r][0], &t.a);
		if (t.n > 1)
			xline("request", r_req[r][0], &t.b);
		if (e == ACPM_E_ON)
			kline("already at", r_req[r][0], r_req[r][1]);
		else if (e)
			bad++;
		/* ~10 ms for the firmware to act (guess, as mifclk.c) */
		wait_ticks(counter_freq() / 100);
	}
	for (uint32_t r = 0; r < N_REQ; r++) {
		if (get_dom(&c, r_req[r][0], &khz, "get after") == 0 && khz != r_req[r][1]) {
			kline("GAP: after the request the firmware reports", r_req[r][0], khz);
			bad++;
		}
	}
	con_str("DVFS201", bad ? "SUMMARY: requests sent, NOT all confirmed (see GAP lines)"
			     : "SUMMARY: every request confirmed by a FREQ_GET");
#else
	con_str("DVFS201", "SUMMARY: read-only image (DVFS201_READ), every domain answered");
#endif
}

#elif defined(DVFS201)	/* a DVFS201 build without the gs201 DVFS block: never silent */

void dvfs201_run(void)
{
	/* style-allow: assert audited object (dvfs201.o): stub that only logs the gap */
	con_str("DVFS201", "GAP: built without the gs201 soc.json acpm.dvfs block, nothing asked");
}

#endif
