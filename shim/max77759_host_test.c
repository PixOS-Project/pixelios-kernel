/*
 * Host test of bsd/dev/sweet_max77759.h (xnu patch 0183, extracted by build.sh): the MAX77759 gauge + charger decode, fed with the
 * raw words observed on cheetah 2026-11-19 (shim BATT_READ, logs/cycle-20261119T175052Z.log round 0), then one flipped signal per
 * case (CR-27): charger offline, charging, each refusal.
 */
#include <stdio.h>
#include <string.h>
#include "sweet_max77759.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static struct smax_raw
observed(void)
{
	struct smax_raw r;

	memset(&r, 0, sizeof(r));
	r.status = 0x2000;
	r.repcap = 0x0824;
	r.repsoc = 0x6300;      /* the probe printed soc >> 8 = 0x63 */
	r.temp = 0x1AA8;
	r.vcell = 0xD734;       /* 4304 mV printed (0xD734..0xD739 decode to 4304) */
	r.current = 0xFFF8;
	r.avgcurrent = 0xFFFC;
	r.devname = 0x6200;
	r.fullcaprep = 0x0837;
	r.taskperiod = 0x2D00;
	r.chg[0] = 0xCD;        /* CHG_INT_OK */
	r.chg[1] = 0x60;
	r.chg[2] = 0xB4;        /* CHG_DETAILS_01: CHG_DTLS 4 done */
	r.chg[3] = 0x20;        /* CHG_DETAILS_02: CHGIN_STS */
	r.chg[4] = 0xC2;
	return r;
}

int
main(void)
{
	struct smax_raw r;
	struct smax_out o;

	/* observed: full on USB */
	r = observed();
	EXPECT(smax_decode(&r, 500, &o) == SMAX_OK);
	EXPECT(o.percent == 99 && o.mv == 4304);
	EXPECT(o.cap_mah == 4168 && o.max_mah == 4206);
	EXPECT(o.ma == -2 && o.avg_ma == -1);           /* -8 * 312.5 uA = -2.5 mA; -4 * 312.5 = -1.25 mA (toward zero) */
	EXPECT(o.temp_c100 == 2665);                    /* 0x1AA8 / 256 = 26.656 C */
	EXPECT(o.chg_dtls == 4);
	EXPECT(o.flags == (SMAX_F_EXTERNAL | SMAX_F_FULL | SMAX_F_CAP_VALID));

	/* charger offline: CHGIN_OK cleared */
	r = observed();
	r.chg[0] &= (uint8_t)~0x40u;
	EXPECT(smax_decode(&r, 500, &o) == SMAX_OK && o.flags == SMAX_F_CAP_VALID);
	/* CHGIN_OK but input FET open (CHGIN_STS 0): not online */
	r = observed();
	r.chg[3] = 0x00;
	EXPECT(smax_decode(&r, 500, &o) == SMAX_OK && !(o.flags & SMAX_F_EXTERNAL));
	/* wireless: WCIN_OK + WCIN_STS */
	r = observed();
	r.chg[0] = 0x20;
	r.chg[3] = 0x10;
	EXPECT(smax_decode(&r, 500, &o) == SMAX_OK && (o.flags & SMAX_F_EXTERNAL));
	/* charging CC / CV / top-off, and a fault code */
	for (uint8_t d = 0; d <= 3; d++) {
		r = observed();
		r.chg[2] = (uint8_t)(0xB0 | d);
		EXPECT(smax_decode(&r, 500, &o) == SMAX_OK && (o.flags & SMAX_F_CHARGING) && !(o.flags & SMAX_F_FULL));
	}
	r = observed();
	r.chg[2] = 0xB8;        /* off */
	EXPECT(smax_decode(&r, 500, &o) == SMAX_OK && (o.flags & SMAX_F_EXTERNAL) && !(o.flags & (SMAX_F_CHARGING | SMAX_F_FULL)));
	/* charge current positive */
	r = observed();
	r.current = r.avgcurrent = 0x0C80;      /* 3200 * 312.5 uA = 1000 mA */
	EXPECT(smax_decode(&r, 500, &o) == SMAX_OK && o.ma == 1000 && o.avg_ma == 1000);
	/* TaskPeriod 175 ms: LSB x1; unknown: capacity not valid, sample still valid */
	r = observed();
	r.taskperiod = 0x1680;
	EXPECT(smax_decode(&r, 500, &o) == SMAX_OK && o.max_mah == 2103 && (o.flags & SMAX_F_CAP_VALID));
	r.taskperiod = 0x1234;
	EXPECT(smax_decode(&r, 500, &o) == SMAX_OK && !(o.flags & SMAX_F_CAP_VALID));
	/* negative temperature */
	r = observed();
	r.temp = 0xFB00;        /* -5 C */
	EXPECT(smax_decode(&r, 500, &o) == SMAX_OK && o.temp_c100 == -500);

	/* refusals */
	r = observed();
	r.devname = 0x4000;
	EXPECT(smax_decode(&r, 500, &o) == SMAX_E_DEVNAME);
	r = observed();
	r.devname = 0x6305;
	EXPECT(smax_decode(&r, 500, &o) == SMAX_OK);
	r = observed();
	r.status |= 1u << 3;
	EXPECT(smax_decode(&r, 500, &o) == SMAX_E_NOBATT);
	r = observed();
	r.vcell = 0;
	EXPECT(smax_decode(&r, 500, &o) == SMAX_E_VOLT);
	r.vcell = 0xFFFF;       /* 5119 mV */
	EXPECT(smax_decode(&r, 500, &o) == SMAX_E_VOLT);
	r = observed();
	r.repsoc = 0x6500;
	EXPECT(smax_decode(&r, 500, &o) == SMAX_E_SOC);
	r.repsoc = 0x64FF;
	EXPECT(smax_decode(&r, 500, &o) == SMAX_OK && o.percent == 100);
	r = observed();
	EXPECT(smax_decode(&r, 0, &o) == SMAX_E_RSENSE);
	EXPECT(smax_decode(&r, 100001, &o) == SMAX_E_RSENSE);

	if (fails) {
		printf("max77759_host_test: %d failure(s)\n", fails);
		return 1;
	}
	printf("max77759_host_test: ok\n");
	return 0;
}
