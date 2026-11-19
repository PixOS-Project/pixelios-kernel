/*
 * Host test of bsd/dev/sweet_tcm.h (xnu patch 0179, extracted by build.sh): the TouchComm v1 touch report parser against
 * bytes the cheetah touch IC sent on 2026-11-19 (logs/cycle-20261119T085735Z.log, shim 2dd8fe6 TOUCH_REPORTS=1;
 * device/google/cheetah/docs/TOUCH-RESEARCH-2026-11-18.md "Step 5").
 */
#include <stdio.h>
#include <string.h>
#include "sweet_tcm.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* GET_TOUCH_REPORT_CONFIG payload as received (the rest of the 128 bytes is zero) */
static const uint8_t cfg[128] = {
	0x10, 0x08, 0x1B, 0x38, 0x1E, 0x08, 0x17, 0x08, 0x18, 0x08, 0x04, 0x01, 0x06, 0x04, 0x07, 0x04,
	0x08, 0x10, 0x09, 0x10, 0x0A, 0x10, 0x0B, 0x08, 0x0C, 0x08, 0xD2, 0x08, 0xD3, 0x08, 0xD1, 0x08,
	0x03, 0x00,
};

/* REPORT_TOUCH, one finger (first report of run f9481f1, 23 bytes) */
static const uint8_t one[23] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x01, 0x01,
	0x10, 0x63, 0x01, 0xD4, 0x07, 0x30, 0x00, 0x06, 0x09, 0x09, 0x06, 0xE0,
};

/* REPORT_TOUCH after lift: header only, 0 objects (11 bytes) */
static const uint8_t lift[11] = { 0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x01, 0x00 };

int
main(void)
{
	struct tcm_obj o[TCM_MAX_OBJECTS];
	uint8_t two[35];

	/* bit packing: LSB-first, little-endian */
	EXPECT(tcm_bits(one, sizeof one, 11 * 8, 4) == 0);          /* index */
	EXPECT(tcm_bits(one, sizeof one, 11 * 8 + 4, 4) == 1);      /* classification FINGER */
	EXPECT(tcm_bits(one, sizeof one, 12 * 8, 16) == 355);
	EXPECT(tcm_bits(one, 2, 8 * 8, 16) == 0);                   /* past the end reads 0 */

	EXPECT(tcm_parse_touch(cfg, sizeof cfg, one, sizeof one, 10, o) == 1);
	EXPECT(o[0].present && o[0].cls == 1 && o[0].x == 355 && o[0].y == 2004);
	for (int k = 1; k < TCM_MAX_OBJECTS; k++)
		EXPECT(!o[k].present);

	EXPECT(tcm_parse_touch(cfg, sizeof cfg, lift, sizeof lift, 10, o) == 0);
	for (int k = 0; k < TCM_MAX_OBJECTS; k++)
		EXPECT(!o[k].present);

	/* two objects (synthetic, same layout): slot 0 at 355/2004, slot 1 (index 1) at 182/314 */
	memcpy(two, one, sizeof one);
	two[10] = 2;
	memset(two + 23, 0, 12);
	two[23] = 0x11; two[24] = 0xB6; two[25] = 0x00; two[26] = 0x3A; two[27] = 0x01;
	EXPECT(tcm_parse_touch(cfg, sizeof cfg, two, sizeof two, 10, o) == 2);
	EXPECT(o[0].present && o[0].x == 355 && o[0].y == 2004);
	EXPECT(o[1].present && o[1].cls == 1 && o[1].x == 182 && o[1].y == 314);

	/* the object index selects the slot, not the position in the report (observed: one active object with index 1) */
	memcpy(two, one, sizeof one);
	two[11] = 0x11; two[12] = 0x99; two[13] = 0x05; two[14] = 0x54; two[15] = 0x00;    /* index 1, x 1433, y 84 */
	EXPECT(tcm_parse_touch(cfg, sizeof cfg, two, 23, 10, o) == 1);
	EXPECT(!o[0].present && o[1].present && o[1].x == 1433 && o[1].y == 84);

	/* an index outside the slots is ignored, never written */
	memcpy(two, one, sizeof one);
	two[11] = 0x1F;
	EXPECT(tcm_parse_touch(cfg, sizeof cfg, two, 23, 10, o) == 1);
	for (int k = 0; k < TCM_MAX_OBJECTS; k++)
		EXPECT(!o[k].present);

	/* NUM_OF_ACTIVE_OBJECTS larger than the report: stops at the end of the bits */
	memcpy(two, one, sizeof one);
	two[10] = 9;
	EXPECT(tcm_parse_touch(cfg, sizeof cfg, two, 23, 10, o) == 1);

	/* malformed configs */
	{
		static const uint8_t noend[] = { 0x01, 0x06, 0x04 };            /* FOREACH without FOREACH_END */
		static const uint8_t trunc[] = { 0x18 };                        /* width missing */
		static const uint8_t endin[] = { 0x01, 0x06, 0x04, 0x00 };      /* END inside the body */
		EXPECT(tcm_parse_touch(noend, sizeof noend, one, sizeof one, 10, o) == -1);
		EXPECT(tcm_parse_touch(trunc, sizeof trunc, one, sizeof one, 10, o) == -1);
		EXPECT(tcm_parse_touch(endin, sizeof endin, one, sizeof one, 10, o) == -1);
	}

	/* FOREACH_OBJECT runs max_objects times */
	{
		static const uint8_t fo[] = { 0x02, 0x07, 0x08, 0x08, 0x10, 0x09, 0x10, 0x03, 0x00 };
		uint8_t r[5 * 3] = { 1, 10, 0, 20, 0, 0, 0, 0, 0, 0, 1, 30, 0, 40, 0 };
		EXPECT(tcm_parse_touch(fo, sizeof fo, r, sizeof r, 3, o) == 3);
		EXPECT(o[0].present && o[0].cls == 1 && o[0].x == 10 && o[0].y == 20);
		EXPECT(o[1].present && o[1].cls == 0);
		EXPECT(o[2].present && o[2].x == 30 && o[2].y == 40);
	}

	EXPECT(tcm_class_down(1) && tcm_class_down(2) && tcm_class_down(6) && !tcm_class_down(0) && !tcm_class_down(9));
	EXPECT(tcm_scale(1439, 1439, 1440) == 1439 && tcm_scale(-3, 1439, 1440) == 0 && tcm_scale(5000, 1439, 1440) == 1439);

	if (fails) {
		printf("tcm_host_test: %d failures\n", fails);
		return 1;
	}
	printf("tcm_host_test: ok\n");
	return 0;
}
