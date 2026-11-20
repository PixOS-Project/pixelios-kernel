/*
 * loader_gs201.h - the gs201 (Pixel 7 Pro, cheetah) additions to loader_boot(), as macros that loader.c uses on lines it already
 * has, so a gs101 loader.o stays byte-identical (SHIM_ASSERT records __LINE__; no line of loader.c moves). Every macro is the
 * identity / a no-op unless SOC_GS201. Included at the end of payload.h.
 *
 *  LOADER_GS201_PAYLOAD(pa)       prefer the payload build.sh appended to the Image right after _end (arm64 header image_size
 *                                 patched to cover it): on cheetah the ABL does not put our ramdisk at the address /chosen
 *                                 reports (observed 2026-10-30: 0xb0000000 held foreign data, "no SWEETXNU payload").
 *  LOADER_GS201_BOOTFLAGS(f)      f | kBootFlagsSweetGS201 (bit 61): the XNU side's gs201 gate (xnu sweet_early.h sweet_gs201).
 *  LOADER_GS201_BEFORE_JUMP()     drain the USB live log (--usb-gadget: after the jump nobody polls the endpoint, bounded 2 s) and,
 *                                 in a WDT_ARMED build, reload ABL's cluster-0 watchdog once (WTCNT := WTDAT read back, s3c2410_wdt.c
 *                                 keepalive; ABL arms ~59 s, observed on cheetah 2026-11-18) so XNU starts with the full budget.
 */
#ifndef LOADER_GS201_H
#define LOADER_GS201_H
#include <stdint.h>
#include "console.h"

#define kBootFlagsSweetGS201	(1ULL << 61)	/* xnu osfmk/arm64/sweet_early.h; bit 62 is kBootFlagsSweetEL2 */

#if SOC_GS201
static inline uintptr_t loader_gs201_image_payload(uintptr_t found)
{
	extern char _end[];
	uintptr_t in_image = (uintptr_t)_end;

	if (*(volatile const uint64_t *)in_image != (uint64_t)0x554e585445455753ULL)	/* "SWEETXNU" little-endian, 8 bytes */
		in_image = 0;
	con_hex("LB image payload", in_image);
	return in_image ? in_image : found;
}

static inline void loader_gs201_before_jump(void)
{
#ifdef USB_GADGET
	extern int usbgadget_busy(void);
	extern void usbgadget_poll(void);
	extern int usbg_log_pending(void);

	for (int i = 0; i < 2000 && (usbg_log_pending() || usbgadget_busy()); i++) {
		usbgadget_poll();
		wait_ticks(counter_freq() / 1000);	/* calls con_service(): the pump */
	}
#endif
#if defined(WDT_ARMED) && defined(WDT_CL0_BASE)
	{
		volatile uint32_t *wdt = (volatile uint32_t *)WDT_CL0_BASE;
		uint32_t con = wdt[0], dat = wdt[1];

		if ((con & (1u << 5)) && dat != 0 && dat != 0xffffffffu) {
			wdt[2] = dat;
			con_hex2("WDT CL0 reloaded before jump", "WTDAT=", dat, "WTCNT=", wdt[2]);
		}
	}
#endif
}
#define LOADER_GS201_PAYLOAD(pa)	((pa) = loader_gs201_image_payload(pa))
#define LOADER_GS201_BOOTFLAGS(f)	((f) | kBootFlagsSweetGS201)
#define LOADER_GS201_BEFORE_JUMP()	loader_gs201_before_jump()
#else
#define LOADER_GS201_PAYLOAD(pa)	((void)0)
#define LOADER_GS201_BOOTFLAGS(f)	(f)
#define LOADER_GS201_BEFORE_JUMP()	((void)0)
#endif
#endif
