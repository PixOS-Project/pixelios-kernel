#pragma once
#include <stdint.h>

/*
 * dvfs201.h - gs201 (cheetah) ACPM DVFS client (build.sh DVFS201_READ=1 / DVFS201_REQ=NAME:KHZ,..., 2026-11-27).
 *
 * dvfs201_run(): the loader calls it once, just before the jump to XNU. It reads every configured DVFS domain with FREQ_GET (CPU clusters, G3D,
 * G3DL2, MIF, INT; soc.json acpm.dvfs). A DVFS201_REQ image then asks the listed domains for their listed rates (FREQ_REQ through acpm.c dvfs_set,
 * class 3: CPU clusters and G3D / G3DL2 at observed fvmap rows at or below the soc.json ceilings, MIF at its table top row only, never INT), waits ~10 ms and reads the requested domains
 * again. Every transaction and every refusal is a console line (`DVFS201 ...`); on cheetah the shim console reaches the host through the USB log
 * gadget, so no XNU command-line tokens are needed. No MMIO writer of its own: the only writes are the ones acpm.c's audited xfer() makes.
 */
#ifdef DVFS201
void dvfs201_run(void);
#else
static inline void dvfs201_run(void)
{
}
#endif
