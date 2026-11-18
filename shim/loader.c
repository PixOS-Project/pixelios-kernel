/*
 * Milestone 4: act as iBoot for xnu.
 *
 * mkpayload.py already resolved the kernel's chained fixups and built the
 * ADT, so this only has to: find the payload in the ABL ramdisk, copy the
 * segments to phys_base + (vmaddr - virt_base), place the ADT and
 * boot_args behind the kernel, and jump to the entry point with the MMU
 * and caches off, x0 = boot_args (physical).
 */
#include <stdint.h>
#include "console.h"
#include "fdt.h"
#include "loader.h"
#include "payload.h"

#define BOOT_LINE_LENGTH	608
#define PAGE_16K		0x4000UL

struct payload_seg {
	uint64_t vmaddr, vmsize, file_off, file_size;
};

struct payload {
	char magic[8];
	uint32_t version, nsegs;
	uint64_t virt_base, entry_va, adt_off, adt_size, kernel_end;
	uint64_t phys_base, mem_size;
	char cmdline[BOOT_LINE_LENGTH];
	struct payload_seg segs[];
};

/* pexpert/pexpert/arm64/boot.h, Revision/Version 2 */
struct boot_video {
	uint64_t v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth;
};

struct boot_args {
	uint16_t Revision, Version;
	uint64_t virtBase, physBase, memSize, topOfKernelData;
	struct boot_video Video;
	uint32_t machineType;
	uint64_t deviceTreeP;
	uint32_t deviceTreeLength;
	char CommandLine[BOOT_LINE_LENGTH];
	uint64_t bootFlags, memSizeActual;
};

_Static_assert(__builtin_offsetof(struct payload, segs) == 0x2a8, "payload header layout");
_Static_assert(__builtin_offsetof(struct boot_args, Video) == 40, "boot_args layout");
_Static_assert(__builtin_offsetof(struct boot_args, CommandLine) == 108, "boot_args layout");
_Static_assert(sizeof(struct boot_args) == 736, "boot_args layout");

/* MMU off: everything is Device memory, so copy in aligned 8-byte words. */
static void copy64(uintptr_t dst, uintptr_t src, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;
	volatile const uint64_t *s = (volatile const uint64_t *)src;
	for (uint64_t i = 0; i < (n + 7) / 8; i++)
		d[i] = s[i];
}

static void zero64(uintptr_t dst, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;
	for (uint64_t i = 0; i < n / 8; i++)
		d[i] = 0;
}

typedef void (*xnu_entry_t)(uint64_t boot_args_pa);

const char *loader_boot(uintptr_t dtb)
{
	uint64_t rd_start, rd_end;

	if (!fdt_chosen_u64(dtb, "linux,initrd-start", &rd_start) ||
	    !fdt_chosen_u64(dtb, "linux,initrd-end", &rd_end))
		return "no initrd in /chosen";
	con_hex2("INITRD", "lo=", rd_start, "hi=", rd_end);

	/* The payload is appended to the kernel Image right after _end (build.sh
	 * patches the arm64 header's image_size to cover it). Prefer that copy: on
	 * cheetah the ABL does not put our ramdisk at the address /chosen reports, so
	 * the DT range is only a fallback (bluejay keeps working either way). */
	extern char _end[];
	uintptr_t payload_addr = 0;
	{
		uintptr_t in_image = (uintptr_t)_end;
		if (*(volatile const uint64_t *)in_image ==
		    ((uint64_t)0x554e585445455753ULL)) {   /* "SWEETXNU" little-endian, 8 bytes */
			payload_addr = in_image;
		}
	}
	con_hex("LB image payload", payload_addr);
	if (!payload_addr)
		payload_addr = shim_find_magic(rd_start, rd_end, "SWEETXNU", 8);
	if (!payload_addr)
		return "no SWEETXNU payload";
	if (payload_addr > rd_end || rd_end - payload_addr < sizeof(struct payload))
		return "truncated payload header";
	const struct payload *p = (const struct payload *)payload_addr;
	if (p->version != 1 || (p->adt_off & 7) || (payload_addr & 7))
		return "bad payload header";

	uint64_t pa_of_va_base = p->phys_base - p->virt_base;	/* pa = va + this */
	con_hex2("PHYS", "base=", p->phys_base, "size=", p->mem_size);
	con_hex("VIRT", p->virt_base);
	con_hex("ENTRY", p->entry_va);

	/* The payload must not overlap where the kernel goes. */
	if (rd_end > p->phys_base && rd_start < p->phys_base + p->mem_size)
		return "ramdisk overlaps kernel memory";

	for (uint32_t i = 0; i < p->nsegs; i++) {
		const struct payload_seg *s = &p->segs[i];
		uintptr_t dst = s->vmaddr + pa_of_va_base;
		copy64(dst, payload_addr + s->file_off, s->file_size);
		if (s->vmsize > s->file_size)
			zero64(dst + ((s->file_size + 7) & ~7UL), s->vmsize - ((s->file_size + 7) & ~7UL));
	}
	con_hex2("SEGS", "n=", p->nsegs, "end=", p->kernel_end + pa_of_va_base);

	/* ADT, then boot_args, behind the kernel; everything below topOfKernelData is ours. */
	uintptr_t adt_pa = p->kernel_end + pa_of_va_base;
	copy64(adt_pa, payload_addr + p->adt_off, p->adt_size);
	uintptr_t ba_pa = (adt_pa + p->adt_size + PAGE_16K - 1) & ~(PAGE_16K - 1);
	uintptr_t top = ba_pa + PAGE_16K;

	zero64(ba_pa, PAGE_16K);
	volatile struct boot_args *ba = (volatile struct boot_args *)ba_pa;
	ba->Revision = 2;
	ba->Version = 2;
	ba->virtBase = p->virt_base;
	ba->physBase = p->phys_base;
	ba->memSize = p->mem_size;
	ba->topOfKernelData = top;
	ba->Video.v_baseAddr = FB_BASE;
	ba->Video.v_display = 1;
	ba->Video.v_rowBytes = FB_STRIDE;
	ba->Video.v_width = FB_W;
	ba->Video.v_height = FB_H;
	ba->Video.v_depth = 32;
	ba->deviceTreeP = adt_pa - pa_of_va_base;	/* xnu reads it with the MMU on: a VA */
	ba->deviceTreeLength = (uint32_t)p->adt_size;
	for (int i = 0; i < BOOT_LINE_LENGTH; i++)
		ba->CommandLine[i] = p->cmdline[i];
	ba->memSizeActual = p->mem_size;
	con_hex2("BOOTARG", "pa=", ba_pa, "top=", top);

	uintptr_t entry_pa = p->entry_va + pa_of_va_base;
	con_hex("JUMP", entry_pa);
	con_str("XNU", "jumping (fbcon clears screen)");
#ifdef USB_GADGET
	/* Drain the live log before the CPU leaves the shim: after the jump nobody
	 * polls the endpoint, so a transfer still in flight would swallow exactly the
	 * lines that say where the kernel was handed over. Bounded to 2 s. */
	{
		extern int usbgadget_busy(void);
		extern void usbgadget_poll(void);
		extern uint64_t counter_freq(void);
		extern void wait_ticks(uint64_t);
		extern int usbg_log_pending(void);
		for (int i = 0; i < 2000 && (usbg_log_pending() || usbgadget_busy()); i++) {
			usbgadget_poll();
			wait_ticks(counter_freq() / 1000);   /* calls con_service(): the pump */
		}
	}
#endif

#if defined(WDT_ARMED) && defined(WDT_CL0_BASE)
	/* The bootloader left cluster-0's watchdog armed (~59 s, observed on cheetah 2026-11-18,
	 * soc/google/gs201/soc.json): reload it once here so XNU starts with the full budget; from
	 * then on bsd/dev/sweet_wdt.c pets it. Keepalive = WTCNT := WTDAT, the reload value read
	 * back from the register itself (s3c2410_wdt.c keepalive). */
	{
		volatile uint32_t *wdt = (volatile uint32_t *)WDT_CL0_BASE;
		uint32_t con = wdt[0], dat = wdt[1];
		if ((con & (1u << 5)) && dat != 0 && dat != 0xffffffffu) {
			wdt[2] = dat;
			con_hex2("WDT CL0 reloaded before jump", "WTDAT=", dat, "WTCNT=", wdt[2]);
		}
	}
#endif
	/* Everything was written with the MMU and caches off; drop any stale I-cache lines too. */
	__asm__ volatile("dsb sy; ic iallu; dsb sy; isb" ::: "memory");
	((xnu_entry_t)entry_pa)(ba_pa);
	return "xnu returned";
}
