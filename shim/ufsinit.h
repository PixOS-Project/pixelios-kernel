#pragma once

/* Cold re-init of the gs101 UFS host + device link after ABL's shutdown, up to
 * "link is up, host list not yet programmed" (docs/research/07 steps 3-17).
 * Writes only the documented controller/PHY/UniPro registers and pulses the
 * device RST_n; no SCSI/UFS command is sent. Returns 0 on success, otherwise
 * a stage number (see ufsinit.c). This file is gs101's; gs201 (cheetah) has its own
 * soc/google/gs201/shim/ufsinit.c with the same entry point. */
int ufs_cold_init(void);
