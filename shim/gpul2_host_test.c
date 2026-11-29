/* Host test for gpul2.c (gs201 L2 power cycle): fake PMU/CMU/GPU register file at the generated gs201 addresses. Checks:
 * every refusal makes zero writes; the happy path writes exactly L2_PWRON=1 then L2_PWROFF=1 (COHERENCY_PROTOCOL untouched when it is already NONE),
 * or COH=31, PWRON, PWROFF, COH=<original> when it was ACE-Lite; a stuck power-up times out and still powers off what came up; a partial READY is
 * never written from; every write passes the allowlist; the allowlist itself.
 * Build (also run by build.sh):
 *   gcc -O1 -Wall -Wextra -Werror -I. -Iout/gs201 -include out/gs201/board_config.h -o out/gpul2_host_test gpul2_host_test.c */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "gpul2.c"

#if !(SOC_GS201 && defined(GPU_MALI) && defined(GPU_ID_EXPECT))
#error "needs the gs201 board_config.h"
#endif

static char lines[256][RAMLOG_LINE_MAX + 8];
static unsigned nl;
static struct { uintptr_t pa; uint32_t v; } wr[16];
static unsigned nw;
static uint32_t reg[0x800 / 4];		/* GPU_CONTROL + MCU window */
static uint32_t top, emb, mux;
static int up_after, down_after, stuck_up, partial;	/* polls until READY changes; never; READY 3 */
static uint64_t tick;

void con_str(const char *label, const char *s)
{
	assert(nl < 256);
	snprintf(lines[nl++], sizeof(lines[0]), "%s %s", label, s);
}

uint64_t counter_freq(void) { return 1000; }
uint64_t touch_ticks(void) { return tick++; }

int try_read32(uintptr_t pa, uint32_t *v)
{
	*v = 0;
	if (pa == GPU_PMU_G3D_STAT) { *v = top; return 1; }
	if (pa == GPU_PMU_EMB_STAT) { *v = emb; return 1; }
	if (pa >= GPU_CMU_G3D && pa < GPU_CMU_G3D + 0x2000) {
		uintptr_t o = pa - GPU_CMU_G3D;
		*v = (o == 0x600 || o == 0x610 || o == 0x620) ? mux : 0;
		return 1;
	}
	assert(pa >= GPU_MALI && pa < GPU_MALI + sizeof(reg));	/* no read outside the windows */
	if (pa == L2_L2_READY) {
		if (reg[0x1A0 / 4] && !stuck_up && up_after-- <= 0) { reg[0x160 / 4] = partial ? 3 : 1; reg[0x1A0 / 4] = 0; }
		if (reg[0x1E0 / 4] && down_after-- <= 0) { reg[0x160 / 4] = 0; reg[0x1E0 / 4] = 0; }
	}
	*v = reg[(pa - GPU_MALI) / 4];
	return 1;
}

int try_write32(uintptr_t pa, uint32_t v)
{
	assert(nw < 16);
	assert(gpu_l2_w32_allowed(pa, v));
	wr[nw].pa = pa;
	wr[nw++].v = v;
	if (pa >= GPU_MALI && pa < GPU_MALI + sizeof(reg))
		reg[(pa - GPU_MALI) / 4] = v;
	return 1;
}

static int has(const char *s)
{
	for (unsigned i = 0; i < nl; i++)
		if (strstr(lines[i], s))
			return 1;
	return 0;
}

static void reset_state(void)
{
	memset(reg, 0, sizeof(reg));
	reg[0] = GPU_ID_EXPECT;
	reg[0x20 / 4] = 0x100;
	reg[0x100 / 4] = 0x01110055;
	reg[0x120 / 4] = 1;
	reg[0x304 / 4] = 31;
	top = emb = 1;
	mux = 0x10;
	up_after = 3;
	down_after = 2;
	stuck_up = partial = 0;
	nl = nw = 0;
}

static void refuse_case(const char *why, unsigned idx, uint32_t v)
{
	reset_state();
	reg[idx / 4] = v;
	assert(gpu_l2_cycle() == 1 && nw == 0);
	assert(has(why));
}

int main(void)
{
	/* allowlist */
	assert(gpu_l2_w32_allowed(L2_PWRON, 1) && gpu_l2_w32_allowed(L2_PWROFF, 1));
	assert(!gpu_l2_w32_allowed(L2_PWRON, 3) && !gpu_l2_w32_allowed(L2_PWROFF, 0));
	assert(gpu_l2_w32_allowed(L2_COH_PROT, 31) && gpu_l2_w32_allowed(L2_COH_PROT, 0) && !gpu_l2_w32_allowed(L2_COH_PROT, 1));
	assert(!gpu_l2_w32_allowed(GPU_MALI + 0x180, 0x01110055) && !gpu_l2_w32_allowed(GPU_MALI + 0x700, 2) && !gpu_l2_w32_allowed(GPU_MALI + 0x30, 1));
	assert(!gpu_l2_w32_allowed(GPU_MALI + 0x80000, 1) && !gpu_l2_w32_allowed(GPU_PMU_G3D_CFG, 1) && !gpu_l2_w32_allowed(GPU_MALI + 0x1A4, 1));

	/* happy path, coherency already NONE: exactly PWRON, PWROFF */
	reset_state();
	assert(gpu_l2_cycle() == 0);
	assert(nw == 2 && wr[0].pa == L2_PWRON && wr[0].v == 1 && wr[1].pa == L2_PWROFF && wr[1].v == 1);
	assert(has("UP_L2_READY pa=028000160 v=00000001") && has("POST_L2_READY pa=028000160 v=00000000") && has("L2 SUMMARY on=ok off=ok"));

	/* coherency ACE-Lite: set NONE first, restore at the end */
	reset_state();
	reg[0x304 / 4] = 0;
	assert(gpu_l2_cycle() == 0);
	assert(nw == 4 && wr[0].pa == L2_COH_PROT && wr[0].v == 31 && wr[1].pa == L2_PWRON && wr[2].pa == L2_PWROFF && wr[3].pa == L2_COH_PROT && wr[3].v == 0);

	/* stuck power-up: times out, READY stays 0 -> no PWROFF written */
	reset_state();
	stuck_up = 1;
	assert(gpu_l2_cycle() == 1 && nw == 1 && wr[0].pa == L2_PWRON && has("on=timeout off=skipped"));

	/* partial READY (3 != present 1): never written from */
	reset_state();
	partial = 1;
	assert(gpu_l2_cycle() == 1 && nw == 1 && has("off=refused"));

	/* power-down that never completes: reported */
	reset_state();
	down_after = 1 << 30;
	assert(gpu_l2_cycle() == 1 && nw == 2 && has("on=ok off=timeout"));

	/* every refusal: zero writes */
	refuse_case("refused: id-mismatch", 0x0, 0xA8620005);
	refuse_case("refused: l2-present-mismatch", 0x120, 3);
	refuse_case("refused: l2-not-off", 0x160, 1);
	refuse_case("refused: l2-not-off", 0x220, 1);
	refuse_case("refused: cores-not-off", 0x140, 1);
	refuse_case("refused: cores-not-off", 0x150, 1);
	refuse_case("refused: gpu-status-nonzero", 0x34, 1);
	refuse_case("refused: gpu-fault", 0x3C, 0x80);
	refuse_case("refused: rawstat-unexpected", 0x20, 0x101);
	refuse_case("refused: mcu-not-disabled", 0x704, 1);
	refuse_case("refused: coherency-unexpected", 0x304, 1);
	refuse_case("refused: shader-present-unreadable", 0x100, 0);
	reset_state(); top = 0; assert(gpu_l2_cycle() == 1 && nw == 0 && has("refused: pd_g3d-off"));
	reset_state(); emb = 0; assert(gpu_l2_cycle() == 1 && nw == 0 && has("refused: pd_embedded_g3d-off"));
	reset_state(); mux = 0; assert(gpu_l2_cycle() == 1 && nw == 0 && has("refused: cmu-mux-off"));

	printf("PASS gpul2 host test: allowlist, 2 happy paths, 3 failure paths, 15 refusals with zero writes\n");
	return 0;
}
