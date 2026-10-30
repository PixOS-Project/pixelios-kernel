/*
 * ufsinit.c - gs201 (Tensor G2) UFS cold re-init: NOT PORTED YET.
 *
 * The gs101 file next door is NOT a template for this SoC: gs201 runs the UFS
 * M-PHY from a 38.4 MHz reference clock and its calibration tables differ from
 * gs101's 26 MHz tables (LINEAGEOS/android_kernel_google_gs201, lineage-21,
 * drivers/scsi/ufs/gs201/ufs-cal.h: USE_UFS_REFCLK = USE_38_4_MHZ, and
 * ufs-cal-if.c: extra PMA rows 0x0A4=0x22 / 0x0F0=0x14 that gs101 does not
 * have). Copying soc/google/gs101/shim would program the wrong PHY.
 *
 * Until the tables and the sequence are derived and independently reviewed,
 * this function writes nothing and reports failure, so every caller takes its
 * error path instead of touching the controller. See
 * soc/google/gs201/docs/gs201-facts.md.
 */
#include <stdint.h>
#include "console.h"
#include "ufsinit.h"

int ufs_cold_init(void)
{
	con_str("UFSINIT", "gs201 UFS cold init not derived yet (soc/google/gs201/docs)");
	return -1;
}
