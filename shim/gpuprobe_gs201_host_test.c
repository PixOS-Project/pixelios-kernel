/* Host test for the gs201 (cheetah, Mali-G710 CSF) build of the read-only gpuprobe.c: fake PMU/CMU_G3D/GPU windows at the gs201 addresses.
 * Checks the gate (no CMU_G3D read unless pd_g3d is on, no GPU read unless the gate is open), the gs201 CMU offsets (PLL_CON0 at +0x100/+0x140,
 * never gs101's +0x180), the CSF register set (CSF_ID / MCU_STATUS, no JS_PRESENT), that no doorbell page (GPU + 0x80000 and up) is touched, and that
 * every read lies in one of the three windows. try_write32 is deliberately NOT defined, so linking fails if gpuprobe.c ever references a writer.
 * Uses the REAL generated gs201 board macros. Build (also run by build.sh):
 *   gcc -O1 -Wall -Wextra -Werror -I. -Iout/gs201 -include out/gs201/board_config.h -o out/gpuprobe_gs201_host_test gpuprobe_gs201_host_test.c */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "gpuprobe.c"

#if !(SOC_GS201 && defined(GPU_MALI))
#error "needs the gs201 board_config.h (shim/build.sh writes out/gs201/board_config.h)"
#endif

static char lines[512][RAMLOG_LINE_MAX + 8];
static unsigned nl;
static uint32_t top_stat, emb_stat, mux;
static int pmu_bad;
static unsigned cmu_reads, gpu_reads, outside, doorbell;
static uintptr_t max_cmu;

void con_str(const char *label, const char *s)
{
	assert(nl < 512);
	snprintf(lines[nl++], sizeof(lines[0]), "%s %s", label, s);
}

int try_read32(uintptr_t pa, uint32_t *v)
{
	*v = 0;
	if (pa == GPU_PMU_G3D_STAT || pa == GPU_PMU_EMB_STAT || pa == GPU_PMU_G3D_CFG || pa == GPU_PMU_EMB_CFG) {
		if (pmu_bad)
			return 0;
		*v = pa == GPU_PMU_G3D_STAT ? top_stat : pa == GPU_PMU_EMB_STAT ? emb_stat : 1;
		return 1;
	}
	if (pa >= GPU_CMU_G3D && pa < GPU_CMU_G3D + 0x10000) {
		uintptr_t off = pa - GPU_CMU_G3D;

		cmu_reads++;
		if (off > max_cmu)
			max_cmu = off;
		*v = (off == 0x600 || off == 0x610 || off == 0x620) ? mux : (uint32_t)(0xC0000000u + off);
		return 1;
	}
	if (pa >= GPU_MALI && pa < GPU_MALI + 0x480000) {
		uintptr_t off = pa - GPU_MALI;

		gpu_reads++;
		if (off >= 0x80000)
			doorbell++;
		*v = off == 0x000 ? 0xA0021000u : off == 0x100 ? 0x7Fu : off == 0x704 ? 0u : 0x11110000u + (uint32_t)off;
		return 1;
	}
	outside++;
	return 1;
}

static int has(const char *s)
{
	for (unsigned i = 0; i < nl; i++)
		if (strstr(lines[i], s))
			return 1;
	return 0;
}

static void run(uint32_t top, uint32_t emb, uint32_t m, int bad)
{
	nl = 0;
	cmu_reads = gpu_reads = outside = doorbell = 0;
	max_cmu = 0;
	top_stat = top;
	emb_stat = emb;
	mux = m;
	pmu_bad = bad;
	gpu_probe();
	assert(outside == 0 && doorbell == 0);
}

int main(void)
{
	/* the generated macros are the soc.json gs201 values (pinned by tools/boards.py) */
	assert(GPU_PMU_G3D_STAT == 0x18061E04UL && GPU_PMU_EMB_STAT == 0x18062004UL && GPU_CMU_G3D == 0x27F00000UL && GPU_MALI == 0x28000000UL);

	run(0, 0, 0x10, 1);		/* PMU unreadable: nothing else is read */
	assert(cmu_reads == 0 && gpu_reads == 0 && has("SUMMARY gate=pmu-unreadable"));

	run(0, 1, 0x10, 0);		/* top off: CMU_G3D (inside pd_g3d) is not touched */
	assert(cmu_reads == 0 && gpu_reads == 0 && has("SUMMARY gate=pd_g3d-off"));

	run(1, 0, 0x10, 0);		/* cores off: CMU dumped, GPU not read */
	assert(cmu_reads > 0 && gpu_reads == 0 && has("SUMMARY gate=pd_embedded_g3d-off"));

	run(1, 1, 0, 0);		/* user muxes not selected: GPU not read */
	assert(gpu_reads == 0 && has("SUMMARY gate=cmu-mux-off"));

	run(1, 1, 0x10, 0);		/* gate open */
	assert(has("GPU CMU_PLL_G3D pa=027F00100 v=") && has("GPU CMU_PLL_G3D_L2 pa=027F00140 v="));
	assert(has("GPU CMU_PLL_LOCKTIME_L2 pa=027F00008") && has("GPU CMU_PLL_G3D_CON3 pa=027F0010C") && !has("CMU_PLL_G3D_CON4"));
	assert(has("GPU CMU_DIV_TOP pa=027F01814") && has("GPU CMU_MUX_NOCD pa=027F00630") && !has("CMU_MUX_BUSD"));
	assert(!has("pa=027F00180") && max_cmu < 0x2000);
	assert(has("GPU GPU_ID pa=028000000 v=A0021000") && has("GPU CSF_ID pa=02800001C") && !has("JS_PRESENT"));
	assert(has("GPU MCU_STATUS pa=028000704 v=00000000") && has("GPU MCU_CONTROL pa=028000700"));
	assert(has("GPU SUMMARY gate=open id=A0021000 Mali-G710 CSF cores=07"));
	assert(gpu_probe_pmu_on() == 1);

	printf("gpuprobe_gs201_host_test: PASS (%u lines in the open-gate run)\n", nl);
	return 0;
}
