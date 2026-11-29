/* Host test for gpufw.h / gpufw.c (gs201 CSF firmware boot):
 *  1. fw_parse on the five real cheetah blobs if present (~/pixelios-artifacts/cheetah-fw/gpu, never in git; skipped with a note otherwise):
 *     7 non-PROT sections, 1 PROT skipped, 0xE0000 data bytes, the shared section at 0x04000000 (the layout recorded in GPU-G710-2026-11-21.md s.2.3).
 *  2. synthetic blobs: every refusal rule.
 *  3. fw_pte / MEMATTR / TRANSCFG / timers against values derived here from the cited field definitions.
 *  4. gpu_fw_run against a fake GPU + fake firmware (boot sets JOB bit 31 and fills the global control block; the doorbell acks requested bits;
 *     halt -> MCU_STATUS 2): exact register write order, every write allowed, AS0 points at the scratch, the MCU's view of every page through the
 *     built tables equals the blob bytes, ping acked, everything undone; plus refusal (zero writes), boot timeout and no-ack paths.
 * Build (also run by build.sh):
 *   gcc -O1 -Wall -Wextra -Werror -I. -Iout/gs201 -include out/gs201/board_config.h -o out/gpufw_host_test gpufw_host_test.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpufw.c"

#if !(SOC_GS201 && defined(GPU_MALI) && defined(GPU_ID_EXPECT))
#error "needs the gs201 board_config.h"
#endif

static char lines[512][RAMLOG_LINE_MAX + 8];
static unsigned nl;
static uint8_t *scr;
static const uint8_t *blob;
static uint32_t blob_len;
static uint32_t reg[0x3000 / 4];
static struct { uintptr_t pa; uint32_t v; } wr[64];
static unsigned nw;
static uint64_t tick;
static int fw_boots, fw_acks, fw_version;
static uintptr_t shared_host;

void con_str(const char *label, const char *s)
{
	if (nl < 512)
		snprintf(lines[nl++], sizeof(lines[0]), "%s %s", label, s);
}
uint64_t counter_freq(void) { return 24576000; }
uint64_t touch_ticks(void) { tick += 20000; return tick; }
uintptr_t gpu_fw_scratch(void) { return (uintptr_t)scr; }
const uint8_t *gpu_fw_blob(uint32_t *len) { *len = blob_len; return blob; }
void gpu_fw_cache_clean(uintptr_t pa, uint32_t len) { (void)pa; (void)len; }

static uint32_t *rp(uintptr_t pa) { return &reg[(pa - GPU_MALI) / 4]; }

int try_read32(uintptr_t pa, uint32_t *v)
{
	*v = 0;
	if (pa == GPU_PMU_G3D_STAT || pa == GPU_PMU_EMB_STAT) { *v = 1; return 1; }
	if (pa >= GPU_CMU_G3D && pa < GPU_CMU_G3D + 0x2000) { *v = 0x10; return 1; }
	assert(pa >= GPU_MALI && pa < GPU_MALI + sizeof(reg));
	*v = *rp(pa);
	return 1;
}

static uintptr_t walk(uintptr_t sc, uint32_t va, uint64_t *pte_out);
#ifdef GPU_CS
static int fw_cs_runs = 1;
static uintptr_t as1_va(uint64_t va)
{
	uint64_t pte;
	uintptr_t root = (uintptr_t)*rp(B_TT_LO) | ((uintptr_t)*rp(B_TT_HI) << 32);

	assert(*rp(B_TC_LO) == FW_TRANSCFG_ON);
	return walk(root, (uint32_t)va, &pte);
}

/* the fake firmware's CSG 0: ack state/EP bits, on a doorbell run CS 0's ring from extract to insert */
static void fw_csg0(void)
{
	uint32_t *csg_in = (uint32_t *)(shared_host + 0x3000), *csg_out = (uint32_t *)(shared_host + 0x3100);
	uint32_t *cs_in = (uint32_t *)(shared_host + 0x3200), *cs_out = (uint32_t *)(shared_host + 0x3300);
	int kick = 0;

	if ((csg_in[2] ^ csg_out[2]) & 1u) {
		csg_out[2] ^= 1u;
		kick = 1;
	}
	csg_out[0] = (csg_out[0] & ~0x17u) | (csg_in[0] & 0x17u);
	if ((csg_in[0] & 7u) == 1u && (cs_in[0] & 7u) == 1u) {
		uint64_t pte, regs[256] = { 0 };
		uint32_t *io_in, *io_out;
		uint64_t ring = (uint64_t)cs_in[4] | ((uint64_t)cs_in[5] << 32);

		assert(csg_in[0x50 / 4] == 1u && cs_in[6] == CS_RING_BYTES);
		cs_out[0] = (cs_out[0] & ~7u) | 1u;
		io_in = (uint32_t *)walk((uintptr_t)scr, cs_in[0x30 / 4], &pte);
		io_out = (uint32_t *)walk((uintptr_t)scr, cs_in[0x38 / 4], &pte);
		assert(io_in && io_out && io_out == io_in + 0x1000 / 4);
		if (!kick || !fw_cs_runs)
			return;
		for (uint32_t off = io_out[0]; off < io_in[0]; off += 8) {
			uint64_t w = *(uint64_t *)as1_va(ring + (off & (CS_RING_BYTES - 1)));
			unsigned op = (unsigned)(w >> 56), d = (unsigned)(w >> 48) & 0xFF;

			if (op == 1) { regs[d] = (uint32_t)w; regs[d + 1] = (uint32_t)((w >> 32) & 0xFFFF); }
			else if (op == 2) regs[d] = (uint32_t)w;
			else if (op == 21) {
				unsigned a = (unsigned)(w >> 40) & 0xFF, mask = (unsigned)(w >> 16) & 0xFFFF;
				uint64_t va = (regs[a] | (regs[a + 1] << 32)) + (uint64_t)(int16_t)(w & 0xFFFF);

				for (unsigned i = 0; i < 16; i++)
					if (mask & (1u << i))
						*(uint32_t *)as1_va(va + 4 * i) = (uint32_t)regs[d + i];
			} else
				assert(op == 3 || op == 36 || op == 47 || op == 0);
		}
		io_out[0] = io_in[0];
	}
}
#endif

static void fw_doorbell(void)
{
	uint32_t *c = (uint32_t *)shared_host, *in, *out;

	if (!fw_acks || !c[0])
		return;
	in = (uint32_t *)(shared_host + (c[2] - FW_SHARED_VA));
	out = (uint32_t *)(shared_host + (c[3] - FW_SHARED_VA));
	out[0] = (out[0] & ~(GLB_CFG_ALLOC_EN | GLB_CFG_POWEROFF | GLB_CFG_PROGRESS | GLB_PING)) |
		 (in[0] & (GLB_CFG_ALLOC_EN | GLB_CFG_POWEROFF | GLB_CFG_PROGRESS | GLB_PING));
	if ((in[0] & GLB_HALT_BIT) || (in[0] & GLB_STATE_MASK) == GLB_STATE_HALT)
		*rp(G_MCU_STATUS) = MCU_ST_HALT;
#ifdef GPU_CS
	if ((in[GLB_IN_DOORBELL_REQ / 4] ^ out[GLB_OUT_DOORBELL_ACK / 4]) & 1u) {
		out[GLB_OUT_DOORBELL_ACK / 4] ^= 1u;
		fw_csg0();
	}
#endif
}

int try_write32(uintptr_t pa, uint32_t v)
{
	assert(gpu_fw_w32_allowed(pa, v, (uintptr_t)scr));
	assert(nw < 64);
	wr[nw].pa = pa;
	wr[nw++].v = v;
	if (pa == G_DOORBELL0) { fw_doorbell(); return 1; }
	*rp(pa) = v;
	if (pa == G_L2_ON) { *rp(G_L2_READY) = 1; *rp(G_L2_ON) = 0; }
	if (pa == G_L2_OFF) { *rp(G_L2_READY) = 0; *rp(G_L2_OFF) = 0; }
	if (pa == G_MCU_CTRL && v == MCU_AUTO && fw_boots) {
		uint32_t *c = (uint32_t *)shared_host;

		/* the MCU must see the AS0 mapping already in place */
		assert(*rp(A_TC_LO) == FW_TRANSCFG_ON && *rp(A_TT_LO) == (uint32_t)(uintptr_t)scr);
		*rp(G_JOB_RAW) |= JOB_GLOBAL_IF;
		*rp(G_MCU_STATUS) = 1;
		c[0] = (uint32_t)fw_version;
		c[1] = 0x300;
		c[2] = FW_SHARED_VA + 0x100;	/* input */
		c[3] = FW_SHARED_VA + 0x200;	/* output */
		c[4] = 3;
		c[5] = 0x1000;
#ifdef GPU_CS
		{	/* CSG 0 control at +0x1000, CS 0 control at +0x1040 (P panthor_fw.c:215-216) */
			uint32_t *g = (uint32_t *)(shared_host + 0x1000), *k = (uint32_t *)(shared_host + 0x1040);

			g[0] = 0; g[1] = FW_SHARED_VA + 0x3000; g[2] = FW_SHARED_VA + 0x3100; g[3] = 0x6400; g[4] = 0x1000; g[5] = 8; g[6] = 0xC;
			k[0] = 0x0807Fu; k[1] = FW_SHARED_VA + 0x3200; k[2] = FW_SHARED_VA + 0x3300;
		}
#endif
	}
	if (pa == G_MCU_CTRL && v == MCU_DISABLE)
		*rp(G_MCU_STATUS) = MCU_ST_DISABLED;
	return 1;
}

static int has(const char *s)
{
	for (unsigned i = 0; i < nl; i++)
		if (strstr(lines[i], s))
			return 1;
	return 0;
}

static uint8_t *load(const char *path, uint32_t *n)
{
	FILE *f = fopen(path, "rb");
	uint8_t *b;
	long sz;

	if (!f)
		return 0;
	fseek(f, 0, SEEK_END);
	sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	b = malloc((size_t)sz);
	assert(b && fread(b, 1, (size_t)sz, f) == (size_t)sz);
	fclose(f);
	*n = (uint32_t)sz;
	return b;
}

/* synthetic blob builder */
static uint8_t syn[16384];
static uint32_t syn_n;
static void w32le(uint32_t off, uint32_t v) { syn[off] = (uint8_t)v; syn[off + 1] = (uint8_t)(v >> 8); syn[off + 2] = (uint8_t)(v >> 16); syn[off + 3] = (uint8_t)(v >> 24); }
static void syn_begin(void) { memset(syn, 0, sizeof(syn)); syn_n = FW_HDR_BYTES; w32le(0, FW_MAGIC); }
static void syn_sec(uint32_t flags, uint32_t va0, uint32_t va1, uint32_t d0, uint32_t d1)
{
	w32le(syn_n, FW_T_IFACE | (24u << 8));
	w32le(syn_n + 4, flags); w32le(syn_n + 8, va0); w32le(syn_n + 12, va1); w32le(syn_n + 16, d0); w32le(syn_n + 20, d1);
	syn_n += 24;
}
static void syn_raw(uint32_t h) { w32le(syn_n, h); syn_n += 4; }
static const char *syn_parse(void) { struct fw_img im; w32le(16, syn_n); return fw_parse(syn, (uint32_t)sizeof(syn), &im); }

/* walk the built tables like the MCU: VA -> host address (0 = unmapped) */
static uintptr_t walk(uintptr_t sc, uint32_t va, uint64_t *pte_out)
{
	uint64_t e = *(uint64_t *)sc;	/* L0[0] */

	assert((e & 3) == 3);
	e = *(uint64_t *)((uintptr_t)(e & ~0xFFFull));	/* L1[0] */
	assert((e & 3) == 3);
	e = *(uint64_t *)((uintptr_t)(e & ~0xFFFull) + 8u * (va >> 21));
	if ((e & 3) != 3)
		return 0;
	e = *(uint64_t *)((uintptr_t)(e & 0x0000FFFFFFFFF000ull) + 8u * ((va >> 12) & 511u));
	if ((e & 3) != 3)
		return 0;
	*pte_out = e;
	return (uintptr_t)(e & 0x0000FFFFFFFFF000ull) + (va & 0xFFFu);
}

static void fake_reset(void)
{
	memset(reg, 0, sizeof(reg));
	*rp(R(0)) = GPU_ID_EXPECT;
	*rp(G_RAWSTAT) = RAW_RESET_DONE;
	*rp(G_SH_PRESENT) = 0x01110055;
	*rp(G_L2_PRESENT) = 1;
	*rp(G_COH) = 0;
	memset(scr, 0, FW_RAM_BYTES);
	nw = nl = 0;
	fw_boots = fw_acks = 1;
	fw_version = (int)CSF_VERSION(3, 0);
}

int main(void)
{
	static const char *names[] = { "mali_csffw-legacy-r56p0.bin", "mali_csffw-r54p0.bin", "mali_csffw-r54p1.bin", "mali_csffw-r54p2.bin", "mali_csffw-r54p3.bin" };
	const char *home = getenv("HOME");
	char path[512];
	uint8_t *real = 0;
	uint32_t real_n = 0;
	unsigned found = 0;
	struct fw_img im;

	/* 3. constants from their field definitions */
	{
		uint32_t a[7] = { (2u << 2) | (2u << 6), 1u | 2u | (3u << 2) | (2u << 6), 1u | (3u << 2) | (2u << 6), (2u << 2) | (2u << 6),
				  1u | (3u << 2) | (2u << 6), (3u << 2) | (1u << 6), (2u << 2) | (0u << 6) };
		assert(FW_MEMATTR_LO == (a[0] | a[1] << 8 | a[2] << 16 | a[3] << 24));
		assert(FW_MEMATTR_HI == (a[4] | a[5] << 8 | a[6] << 16));
		assert(FW_TRANSCFG_ON == (6u | (2u << 24) | (1u << 30)) && FW_TRANSCFG_OFF == (1u | (2u << 24) | (1u << 30)));
		assert(fw_timer(10000, 24576000) == 240 && fw_timer(800, 24576000) == 20);
		assert(fw_pte(FW_S_RD | FW_S_EX | FW_S_CACHED, 0x880001000ull) == (0x880001000ull | PTE_AF | 3 | PTE_RO));
		assert(fw_pte(FW_S_RD | FW_S_WR | FW_S_CACHED, 0x1000) == (0x1000 | PTE_AF | 3 | PTE_RW | PTE_NX));
		assert(fw_pte(FW_S_RD | FW_S_WR | (3u << 3) | FW_S_SHARED, 0x2000) == (0x2000 | PTE_AF | 3 | PTE_RW | PTE_NX | (5ull << 2)));
		assert(fw_toggle(0x0, 0x100, 0x100) == 0 && fw_toggle(0x0, 0x0, 0x100) == 0x100 && fw_toggle(0xF0, 0, 0x6) == 0xF6);
	}

	/* 1. real blobs */
	for (unsigned i = 0; i < 5; i++) {
		uint8_t *b;
		uint32_t n;
		const char *why;

		snprintf(path, sizeof(path), "%s/pixelios-artifacts/cheetah-fw/gpu/%s", home ? home : ".", names[i]);
		b = load(path, &n);
		if (!b)
			continue;
		found++;
		why = fw_parse(b, n, &im);
		if (why) { fprintf(stderr, "%s: %s\n", names[i], why); assert(0); }
		assert(im.n == 7 && im.n_prot == 1 && im.data_used == 0xE0000 && im.s[im.shared].va0 == FW_SHARED_VA && im.s[im.shared].va1 == 0x04010000u);
		assert(im.major == 0 && im.minor == (i == 0 ? 4u : 3u));
		if (i == 0) { real = b; real_n = n; } else free(b);
	}

	/* 2. synthetic refusals */
	syn_begin(); syn_sec(FW_S_RD | FW_S_WR | FW_S_SHARED, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0); assert(!syn_parse());
	syn[0] ^= 1; assert(syn_parse()); syn[0] ^= 1;
	syn[5] = 1; assert(syn_parse()); syn[5] = 0;
	syn_begin(); syn_sec(FW_S_RD, 0x0, 0x1000, 0, 0); assert(syn_parse() && !strcmp(syn_parse(), "no shared section"));
	syn_begin(); syn_sec(FW_S_RD | FW_S_SHARED, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0); syn_sec(FW_S_RD, 0x0, 0x2000, 0, 0); syn_sec(FW_S_RD, 0x1000, 0x3000, 0, 0);
	assert(!strcmp(syn_parse(), "sections overlap"));
	syn_begin(); syn_sec(FW_S_RD, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0); assert(!strcmp(syn_parse(), "shared region not SHARED"));
	syn_begin(); syn_sec(FW_S_RD | FW_S_SHARED, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0); syn_sec(FW_S_RD | (1u << 7), 0, 0x1000, 0, 0);
	assert(!strcmp(syn_parse(), "section flags"));
	syn_begin(); syn_sec(FW_S_RD | FW_S_SHARED, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0); syn_sec(FW_S_RD, 0x10, 0x1000, 0, 0);
	assert(!strcmp(syn_parse(), "section va not page aligned"));
	syn_begin(); syn_sec(FW_S_RD | FW_S_SHARED, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0x2000); assert(!strcmp(syn_parse(), "section data larger than section"));
	syn_begin(); syn_sec(FW_S_RD | FW_S_SHARED, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0); syn_sec(FW_S_RD, 0x40000000, 0x40001000, 0, 0);
	assert(!strcmp(syn_parse(), "section va above plan limit"));
	syn_begin(); syn_sec(FW_S_RD | FW_S_SHARED, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0); syn_sec(FW_S_RD, 0, 0x101000, 0, 0);
	assert(!strcmp(syn_parse(), "sections exceed the data area"));
	syn_begin(); syn_sec(FW_S_RD | FW_S_SHARED, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0); syn_sec(FW_S_RD | FW_S_PROT, 0x3000000, 0x3100000, 0, 0); assert(!syn_parse());
	syn_begin(); syn_sec(FW_S_RD | FW_S_SHARED, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0); syn_raw(9u | (4u << 8)); assert(!strcmp(syn_parse(), "unsupported non-optional entry"));
	syn_begin(); syn_sec(FW_S_RD | FW_S_SHARED, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0); syn_raw(9u | (4u << 8) | FW_E_OPTIONAL); assert(!syn_parse());
	syn_begin(); syn_sec(FW_S_RD | FW_S_SHARED, FW_SHARED_VA, FW_SHARED_VA + 0x1000, 0, 0); syn_raw(1u | (6u << 8)); assert(!strcmp(syn_parse(), "entry size/alignment"));

	/* 4. hardware sequence */
	scr = aligned_alloc(4096, FW_RAM_BYTES + 4096);	/* + a guard page: ram32 must never write past the scratch */
	assert(scr);
	memset(scr + FW_RAM_BYTES, 0xA5, 4096);
	ram32((uintptr_t)scr, (uintptr_t)scr + FW_RAM_BYTES, 0);
	ram32((uintptr_t)scr, (uintptr_t)scr + FW_RAM_BYTES - 2, 0);
	ram32((uintptr_t)scr, (uintptr_t)scr + 2, 0x11111111u);
	assert(scr[FW_RAM_BYTES] == 0xA5 && scr[FW_RAM_BYTES + 1] == 0xA5 && scr[2] != 0x11);
	if (!real) {	/* no real blob on this host: a synthetic image with the same shape (shared + one RX code section) */
		static uint8_t b2[8192];
		syn_begin();
		syn_sec(FW_S_RD | FW_S_WR | (3u << 3) | FW_S_SHARED | FW_S_ZERO, FW_SHARED_VA, FW_SHARED_VA + 0x10000, 0, 0);
		syn_sec(FW_S_RD | FW_S_EX | FW_S_CACHED, 0x800000, 0x820000, 4096, 4096 + 1001);
		w32le(16, syn_n);
		memcpy(b2, syn, syn_n);
		for (unsigned i = 0; i < 1001; i++)
			b2[4096 + i] = (uint8_t)(i * 7 + 1);
		real = b2;
		real_n = 4096 + 1001;
	}
	blob = real;
	blob_len = real_n;
	assert(!fw_parse(blob, blob_len, &im));
	shared_host = (uintptr_t)scr + FW_TBL_PAGES * FW_PG + im.s[im.shared].off;

	/* happy path, CSF iface 3.0 */
	fake_reset();
	assert(gpu_fw_run() == 0);
	assert(has("FW SUMMARY boot=global-if version=03000000 ping=acked stop=ok") && has("cfg acked"));
#ifdef GPU_CS
	assert(has("cs: CSG0 START acked") && has("cs SUMMARY result=stored") && has("cs: CSG0 terminated") && has("cs target=50495845"));
	assert(*(uint32_t *)(scr + FW_SCRATCH_BYTES + CS_TARGET) == CS_MAGIC && *rp(B_TC_LO) == FW_TRANSCFG_OFF);
	{	/* every AS1 write lies between MCU start and MCU disable; the AS1 root is the CS region's L0 */
		unsigned i_on = 99, i_off = 99, nb = 0;
		for (unsigned i = 0; i < nw; i++) {
			if (wr[i].pa == G_MCU_CTRL)
				*(wr[i].v == MCU_AUTO ? &i_on : &i_off) = i;
			if (wr[i].pa >= B_TT_LO && wr[i].pa <= B_TC_HI) {
				nb++;
				assert(i_on != 99 && i_off == 99);
			}
			if (wr[i].pa == B_TT_LO)
				assert(wr[i].v == (uint32_t)(uintptr_t)(scr + FW_SCRATCH_BYTES + CS_AS1_L0));
		}
		assert(nb == 10);
	}
#else
	{	/* order: COH, L2_ON, TC_LO, TC_HI, TT_LO, TT_HI, MA_LO, MA_HI, CMD (kbase order), MCU=2, DB, DB, DB(halt), MCU=0, TC_LO off, TC_HI, CMD, L2_OFF, COH restore */
		uintptr_t want[] = { G_COH, G_L2_ON, A_TC_LO, A_TC_HI, A_TT_LO, A_TT_HI, A_MA_LO, A_MA_HI, A_CMD, G_MCU_CTRL, G_DOORBELL0, G_DOORBELL0, G_DOORBELL0,
				     G_MCU_CTRL, A_TC_LO, A_TC_HI, A_CMD, G_L2_OFF, G_COH };
		assert(nw == sizeof(want) / sizeof(want[0]));
		for (unsigned i = 0; i < nw; i++)
			assert(wr[i].pa == want[i]);
		assert(wr[0].v == 31 && wr[18].v == 0 && wr[9].v == MCU_AUTO && wr[13].v == MCU_DISABLE && wr[14].v == FW_TRANSCFG_OFF);
	}
#endif
	assert(*rp(G_MCU_STATUS) == 0 && *rp(G_L2_READY) == 0 && *rp(A_TC_LO) == FW_TRANSCFG_OFF);
	/* the MCU view: every page of every section maps to the blob's bytes (rest zero), with the section's attributes */
	for (unsigned k = 0; k < im.n; k++) {
		const struct fw_sec *s = &im.s[k];

		for (uint32_t va = s->va0; va < s->va1; va += 4) {
			uint64_t pte = 0;
			uintptr_t h = walk((uintptr_t)scr, va, &pte);
			uint32_t o = va - s->va0, want = 0;

			assert(h >= (uintptr_t)scr && h < (uintptr_t)scr + FW_SCRATCH_BYTES);
			if ((va & 0xFFF) == 0)
				assert(pte == fw_pte(s->flags, (uint64_t)(h & ~0xFFFull)));
			if (k == im.shared && o < 0x4000)
				continue;	/* written by the fake firmware / init */
			for (unsigned j = 0; j < 4; j++)
				if (o + j < s->d1 - s->d0)
					want |= (uint32_t)blob[s->d0 + o + j] << (8 * j);
			assert(*(uint32_t *)h == want);
		}
	}
	{	/* the PROT section and an unused VA are unmapped */
		uint64_t pte;
		assert(!walk((uintptr_t)scr, 0x03000000u, &pte) && !walk((uintptr_t)scr, 0x00600000u, &pte));
	}
	/* global init values (P :1061-1096) */
	{
		uint32_t *in = (uint32_t *)(shared_host + 0x100);
		assert(in[GLB_IN_CORE_EN_LO / 4] == 0x01110055 && in[GLB_IN_POWEROFF_TIMER / 4] == 240 && in[GLB_IN_IDLE_TIMER / 4] == 20 &&
		       in[GLB_IN_PROGRESS_TIMER / 4] == 2560000u && (in[0] & (GLB_IDLE_EN | GLB_COUNTER_EN)) == (GLB_IDLE_EN | GLB_COUNTER_EN) && (in[0] & GLB_HALT_BIT));
	}

#ifdef GPU_CS
	fake_reset();
	fw_cs_runs = 0;
	assert(gpu_fw_run() == 1 && has("cs SUMMARY result=timeout") && has("cs: CSG0 terminated") && *rp(B_TC_LO) == FW_TRANSCFG_OFF);
	assert(*rp(G_MCU_STATUS) == 0 && *rp(G_L2_READY) == 0);
	fw_cs_runs = 1;
	{	/* the program words (v10.xml encodings, hand-checked hex) */
		uint64_t w[CS_PROG_WORDS];
		cs_program(w);
		assert(w[0] == 0x0100000000100000ull && w[1] == 0x0202000050495845ull && w[2] == 0x1502000000010000ull && w[3] == 0x0300000000FF0000ull &&
		       w[4] == 0x0203000000000000ull && w[5] == 0x2400030000000211ull && w[6] == 0x0300000000FF0000ull && w[7] == 0x2F00000000000000ull);
	}
#endif
#ifdef GPU_CS
	{	/* the job ring = panthor prepare_job_instrs words with 96 registers (addr r92, val r94), 8 scoreboards */
		uint64_t j[CS_JOB_WORDS];
		cs_job(j, 96, 0x200000, 56, 0xFFFF00001000ull, 0, 8);
		assert(j[0] == ((2ull << 56) | (94ull << 48)) && j[1] == ((36ull << 56) | (94ull << 40) | 0x233) && j[2] == ((1ull << 56) | (92ull << 48) | 0x200000));
		assert(j[3] == ((2ull << 56) | (94ull << 48) | 56) && j[4] == ((3ull << 56) | (1 << 16)) && j[5] == ((32ull << 56) | (92ull << 40) | (94ull << 32)));
		assert(j[6] == ((1ull << 56) | (92ull << 48) | 0xFFFF00001000ull) && j[7] == ((1ull << 56) | (94ull << 48) | 1) && j[8] == ((3ull << 56) | (0xFFull << 16)));
		assert(j[9] == ((51ull << 56) | (92ull << 40) | (94ull << 32) | 1) && j[10] == (47ull << 56) && j[11] == 0 && j[15] == 0);
		/* lock region: panthor examples (32 KiB minimum, naturally aligned power of two) */
		assert(cs_lock_region(0x100000, 0x1000) == (0x100000 | 14) && cs_lock_region(0x100000, 0x10000) == (0x100000 | 15));
		assert(cs_lock_region(0x1FF000, 0x2000) == (0x000000 | 21));
	}
#endif
	/* iface >= 4.1: halt through GLB_STATE */
	fake_reset();
	fw_version = (int)CSF_VERSION(4, 1);
	assert(gpu_fw_run() == 0);
	assert(((*(uint32_t *)(shared_host + 0x100)) & GLB_STATE_MASK) == GLB_STATE_HALT);

	/* firmware never answers the doorbell */
	fake_reset();
	fw_acks = 0;
	assert(gpu_fw_run() == 1 && has("ping=timeout") && has("cfg NOT acked") && has("stop=halt-timeout"));
	assert(*rp(G_MCU_STATUS) == 0 && *rp(G_L2_READY) == 0 && *rp(A_TC_LO) == FW_TRANSCFG_OFF);

	/* MCU never boots: no RAM interface use, still undone */
	fake_reset();
	fw_boots = 0;
	assert(gpu_fw_run() == 1 && has("boot=timeout version=00000000 ping=not-tried"));
	assert(*rp(G_MCU_STATUS) == 0 && *rp(G_L2_READY) == 0 && *rp(A_TC_LO) == FW_TRANSCFG_OFF);

	/* refusals: zero writes */
	fake_reset(); *rp(G_MCU_STATUS) = 1; assert(gpu_fw_run() == 1 && nw == 0 && has("refused: mcu-not-disabled"));
	fake_reset(); *rp(G_RAWSTAT) = 0x700; assert(gpu_fw_run() == 1 && nw == 0 && has("refused: gpu-not-idle"));
	fake_reset(); *rp(G_L2_READY) = 1; assert(gpu_fw_run() == 1 && nw == 0 && has("refused: gpu-not-off"));
	fake_reset(); *rp(A_STATUS) = 1; assert(gpu_fw_run() == 1 && nw == 0 && has("refused: as0-or-irq-not-idle"));
	fake_reset(); *rp(R(0)) = 0xA8620005; assert(gpu_fw_run() == 1 && nw == 0 && has("refused: id-mismatch"));
	fake_reset(); blob = 0; assert(gpu_fw_run() == 1 && nw == 0 && has("no firmware blob")); blob = real;

	/* allowlist */
	assert(!gpu_fw_w32_allowed(A_TT_LO, (uint32_t)(uintptr_t)scr + 0x1000, (uintptr_t)scr) && !gpu_fw_w32_allowed(G_MCU_CTRL, 1, (uintptr_t)scr));
	assert(!gpu_fw_w32_allowed(R(0x30), 1, (uintptr_t)scr) && !gpu_fw_w32_allowed(R(0x90000), 1, (uintptr_t)scr) && !gpu_fw_w32_allowed(A_CMD, 2, (uintptr_t)scr));
	assert(!gpu_fw_w32_allowed(R(0x2440), FW_TRANSCFG_ON, (uintptr_t)scr) && !gpu_fw_w32_allowed(GPU_PMU_G3D_CFG, 1, (uintptr_t)scr));

	printf("PASS gpufw host test: %u real blob(s) parsed%s, synthetic refusals, MCU page-table view, boot/ping/halt sequence, failure paths, allowlist\n",
	       found, found ? "" : " (none on this host: synthetic image used)");
	return 0;
}
