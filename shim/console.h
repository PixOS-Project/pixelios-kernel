#pragma once
#include <stdint.h>

#ifndef FB_BASE
#define FB_BASE		0x9c000000UL
#endif
#ifndef FB_W
#define FB_W		1080
#endif
#ifndef FB_H
#define FB_H		2400
#endif
#ifndef FB_STRIDE
#define FB_STRIDE	(FB_W * 4)	/* a8r8g8b8, matches mainline simplefb */
#endif

#define RED	0xffff0000U
#define BLUE	0xff0000a0U
#define WHITE	0xffffffffU
#define YELLOW	0xffffff00U
#define GREEN	0xff00ff00U

extern volatile uint32_t *con_fb;
void con_set_video(uintptr_t base, unsigned width, unsigned height, unsigned stride);
uint64_t counter_freq(void);
void wait_ticks(uint64_t ticks);

/* Optional service hook, called from every console line and wait loop (guarded
 * against re-entrancy): the shim points it at the USB gadget poll/pump. */
extern void (*con_service_hook)(void);
void con_service(void);

void con_clear(uint32_t bg);
#ifdef BOOT_LOGO
void con_logo(void);	/* BOOT_LOGO=png build: the boot logo, last thing before the XNU jump */
#endif
void con_skip(void);
void con_str(const char *label, const char *s);
void con_hex(const char *label, uint64_t v);
/* label, then "a=xxxxxxxx b=xxxxxxxx" style pairs of 32-bit values */
void con_hex2(const char *label, const char *a, uint32_t va, const char *b, uint32_t vb);

/* Replay the RAM log page by page (page N/M footer, ~12 s per page,
 * ~10 minutes total); returns so the caller can reset the board. */
void pager_replay(void);
