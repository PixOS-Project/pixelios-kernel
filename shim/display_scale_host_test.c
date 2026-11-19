/*
 * Host test of iokit/Kernel/arm/sweet_display_scale.h (xnu patch 0181, extracted by build.sh): the logical screen ->
 * panel scaling that SweetFramebuffer's present and SweetHID's touch mapping share.
 */
#include <stdio.h>
#include "sweet_display_scale.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* The blit's panel range for logical [l0, l1) shows exactly the logical pixels l0..l1-1, each at least once. */
static void
check_axis(const struct sweet_display_scale *g, uint32_t lsize, uint32_t ssize, int32_t l0, int32_t l1)
{
	int32_t p0 = sweet_display_to_panel(g, l0), p1 = sweet_display_to_panel(g, l1);
	int32_t prev = l0 - 1;

	if (p1 > (int32_t)ssize) {
		p1 = (int32_t)ssize;
	}
	for (int32_t p = p0; p < p1; p++) {
		int32_t l = sweet_display_to_logical(g, p, 0, lsize);
		EXPECT(l >= l0 && l < l1);
		EXPECT(l == prev || l == prev + 1);     /* no logical pixel skipped (upscale) */
		prev = l;
	}
	if (l1 > l0) {
		EXPECT(prev == l1 - 1);
	}
	/* just outside the range maps outside it */
	if (p0 > 0) {
		EXPECT(sweet_display_to_logical(g, p0 - 1, 0, lsize) < l0);
	}
	if (p1 < (int32_t)ssize) {
		EXPECT(sweet_display_to_logical(g, p1, 0, lsize) >= l1);
	}
}

int
main(void)
{
	struct sweet_display_scale g;

	/* cheetah: 1125x2436 logical on the 1440x3120 panel -> width-limited 1440/1125 = 32/25 */
	EXPECT(sweet_display_scale_init(&g, 1440, 3120, 1125, 2436) == 1);
	EXPECT((uint64_t)g.num * 25 == (uint64_t)g.den * 32);
	EXPECT(g.sw == 1440 && g.sh == 3119);
	EXPECT(g.panx == 0 && g.pany == 0);
	/* corners and the border */
	EXPECT(sweet_display_to_logical(&g, 0, g.panx, 1125) == 0);
	EXPECT(sweet_display_to_logical(&g, 1439, g.panx, 1125) == 1124);
	EXPECT(sweet_display_to_logical(&g, 3118, g.pany, 2436) == 2435);
	EXPECT(sweet_display_to_logical(&g, 3119, g.pany, 2436) == 2435);       /* last panel row: clamped */
	EXPECT(sweet_display_to_logical(&g, -5, g.pany, 2436) == 0);
	EXPECT(sweet_display_to_logical(&g, 720, g.panx, 1125) == 562);        /* centre: 720 * 25 / 32 = 562.5 */
	EXPECT(sweet_display_to_panel(&g, 1125) == 1440);
	EXPECT(sweet_display_to_panel(&g, 2436) == 3119);
	/* full screen and some partial rects */
	check_axis(&g, 1125, g.sw, 0, 1125);
	check_axis(&g, 2436, g.sh, 0, 2436);
	check_axis(&g, 1125, g.sw, 1, 2);
	check_axis(&g, 1125, g.sw, 100, 357);
	check_axis(&g, 2436, g.sh, 2435, 2436);
	for (int32_t l = 0; l < 1125; l += 7) {
		check_axis(&g, 1125, g.sw, l, l + 1);
	}
	/* touch is the blit's inverse: every panel pixel in the image maps to the logical pixel the blit drew there */
	for (int32_t p = 0; p < (int32_t)g.sw; p++) {
		int32_t l = sweet_display_to_logical(&g, p, g.panx, 1125);
		EXPECT(sweet_display_to_panel(&g, l) <= p && p < sweet_display_to_panel(&g, l + 1));
	}

	/* height-limited panel, centred horizontally */
	EXPECT(sweet_display_scale_init(&g, 2000, 3120, 1125, 2436) == 1);
	EXPECT(g.num == 3120 && g.den == 2436 && g.sh == 3120 && g.sw == 1441 && g.panx == 279 && g.pany == 0);
	EXPECT(sweet_display_to_logical(&g, 278, g.panx, 1125) == 0);
	EXPECT(sweet_display_to_logical(&g, 279 + 1440, g.panx, 1125) == 1124);
	check_axis(&g, 1125, g.sw, 0, 1125);

	/* not scaled: panel smaller (sweet 1080x2400), equal, or bad sizes */
	EXPECT(sweet_display_scale_init(&g, 1080, 2400, 1125, 2436) == 0);
	EXPECT(sweet_display_scale_init(&g, 1125, 2436, 1125, 2436) == 0);
	EXPECT(sweet_display_scale_init(&g, 1440, 2000, 1125, 2436) == 0);
	EXPECT(sweet_display_scale_init(&g, 0, 3120, 1125, 2436) == 0);
	EXPECT(sweet_display_scale_init(&g, 70000, 3120, 1125, 2436) == 0);

	if (fails) {
		printf("display_scale_host_test: %d failure(s)\n", fails);
		return 1;
	}
	printf("display_scale_host_test: ok\n");
	return 0;
}
