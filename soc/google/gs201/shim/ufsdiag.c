/*
 * ufsdiag.c - gs201 (Tensor G2) UFS survey: NOT PORTED YET.
 *
 * gs101's survey reads CMU_HSI2 (0x14400000), SYSREG_HSI2 (0x14420000) and
 * PMU (0x17460000) and interprets the bits with gs101 semantics. None of that
 * has been read from gs201 source or measured on a cheetah, so this file only
 * says so and reads nothing.
 */
#include <stdint.h>
#include "console.h"
#include "ufsdiag.h"

void ufs_vendor_diag(void)
{
	/* style-allow: assert diagnostic SET/GET, ids are table data */
	con_str("UFSDIAG", "gs201 UFS diag not derived yet (soc/google/gs201/docs)");
}
