/* Render the console layout on the host: ./out/host_test out/host.ppm && view out/host.ppm (no argument: render, write nothing)
 *
 * The gs201 build (-DSOC_GS201=1) also proves the no-framebuffer mode (device/google/cheetah board.json: fb_base 0 until the splash
 * buffer is measured): with con_fb == NULL every paint path must stay inert, because on the phone the
 * same missed guard is a write to physical address 0. A missed guard crashes here or changes the window
 * compared below. */
#include <stdio.h>
#include <string.h>
#include "console.h"

static uint32_t host_fb[FB_H * FB_STRIDE / 4];
#if SOC_GS201	/* the gs201 build of this test (build.sh host_test_gs201): the no-framebuffer guards exist only there */
#define NOFB_WINDOW 256u		/* first 1 KiB of the buffer: where con_str paints */

/* Run the console with no framebuffer; returns 1 if the window did not change. */
static int no_framebuffer_check(void)
{
	static uint32_t before[NOFB_WINDOW];
	memcpy(before, host_fb, sizeof before);
	con_set_video(0, FB_W, FB_H, FB_STRIDE);
	con_clear(0xff00ff00U);
	con_str("NOFB", "framebuffer must stay untouched");
	con_hex("NOFB hex", 0x1234567890ULL);
	con_hex2("NOFB pair", "a=", 0x1234, "b=", 0x5678);
	con_skip();
	pager_replay();		/* must return at once and paint nothing */
	return memcmp(before, host_fb, sizeof before) == 0;
}
#endif

int main(int argc, char **argv)
{
	con_fb = host_fb;
	con_clear(RED);
	con_str("SHIM", "sweet milestone 2");
	con_hex("MMFR0", 0x0000000000101122ULL);
	con_hex2("PSCI", "ver=", 0x10001, "smccc=", 0x10002);
	con_hex2("CPU7", "ret=", 0, "mpidr=", 0x81000700);
	con_clear(BLUE);
	con_str("PANIC", "sync exception");
	con_hex("ESR", 0x96000010);
#if SOC_GS201
	int nofb_ok = no_framebuffer_check();
	con_set_video((uintptr_t)host_fb, FB_W, FB_H, FB_STRIDE);
	if (!nofb_ok) {
		fprintf(stderr, "host_test: the console painted with no framebuffer (that is PA 0 on the phone)\n");
		return 1;
	}
#endif
	FILE *f = argc > 1 ? fopen(argv[1], "wb") : NULL;
	if (!f) return 0;	/* no path given (the gate reruns it): nothing shared is written */
	fprintf(f, "P6 %d %d 255\n", FB_W, FB_H);
	for (int i = 0; i < FB_W * FB_H; i++) {
		unsigned char px[3] = { host_fb[i] >> 16, host_fb[i] >> 8, host_fb[i] };
		fwrite(px, 1, 3, f);
	}
	fclose(f);
	return 0;
}
