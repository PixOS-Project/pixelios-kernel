#pragma once
#include <stdint.h>

/*
 * gpufw.h - Mali-G710 (gs201) CSF firmware: pure parser, memory plan and MCU page-table entries (host-tested by gpufw_host_test.c),
 * plus the API of the hardware stage gpufw.c (build.sh --gpu-fw FILE, gs201 only; stage (c) of device/google/cheetah/docs/GPU-G710-2026-11-21.md).
 *
 * Sources [read from source]:
 *  P  = Linux v7.3 drivers/gpu/drm/panthor (commit c03c1a14): panthor_fw.c:43-151 (binary/entry/section formats), :539-693 (section checks),
 *       :778-865 (entry walk), :203-204 (shared region), panthor_fw.h:194-277 (global control/input/output interfaces, GLB_* bits),
 *       panthor_mmu_regs.h (AS registers, TRANSCFG), panthor_fw_regs.h (MCU_CONTROL/STATUS, JOB_INT, doorbells).
 *  K  = Google kbase android-gs-pantah-6.1-android16 (c009f0a1) mali_kbase: mmu/mali_kbase_mmu_mode_aarch64.c:28-44,111-148 (PTE bits),
 *       mmu/backend/mali_kbase_mmu_csf.c:34-51 (MEMATTR / TRANSCFG of an AS), mmu/mali_kbase_mmu_hw_direct.c:323-358 (PTW WB + R_ALLOCATE),
 *       mali_kbase_mem.h:112-189 (MEMATTR values and indices), csf/mali_kbase_csf_firmware.c:495-548 (section flags -> PTE attributes:
 *       CACHED -> index 0, NONE -> index 5; with system coherency NONE both coherent modes fall back to NONE -> index 5).
 */

#define FW_MAGIC		0xC3F13A6Eu	/* P :43 */
#define FW_HDR_BYTES		20u		/* magic, minor, major, pad, version_hash, pad, size */
#define FW_E_TYPE(h)		((h) & 0xFFu)
#define FW_E_SIZE(h)		(((h) >> 8) & 0xFFu)
#define FW_E_OPTIONAL		(1u << 31)
#define FW_T_IFACE		0u
#define FW_T_BUILD_INFO		6u
#define FW_S_RD			(1u << 0)
#define FW_S_WR			(1u << 1)
#define FW_S_EX			(1u << 2)
#define FW_S_CACHE_MASK		(3u << 3)
#define FW_S_CACHED		(1u << 3)
#define FW_S_PROT		(1u << 5)
#define FW_S_SHARED		(1u << 30)
#define FW_S_ZERO		(1u << 31)
#define FW_S_SUPPORTED		(FW_S_RD | FW_S_WR | FW_S_EX | FW_S_CACHE_MASK | FW_S_PROT | FW_S_SHARED | FW_S_ZERO)
#define FW_SHARED_VA		0x04000000u	/* CSF_MCU_SHARED_REGION_START, P :203 */
#define FW_PG			0x1000u

#define FW_MAX_SECS		12u
#define FW_VA_LIMIT		0x40000000u	/* every section below 1 GiB: L0/L1 index 0, one L2 table (our plan, not a CSF rule) */
#define FW_TBL_PAGES		16u		/* L0, L1, L2 + up to 13 L3 tables */
#define FW_DATA_BYTES		0x100000u	/* backing for the non-PROT sections (the cheetah blobs need 0xE0000) */
#define FW_SCRATCH_BYTES	(FW_TBL_PAGES * FW_PG + FW_DATA_BYTES)

/* PTE bits (K mode_aarch64.c) */
#define PTE_VALID_TABLE		3ull		/* ENTRY_IS_PTE */
#define PTE_ATE_L3		3ull		/* ENTRY_IS_ATE_L3 */
#define PTE_RW			(1ull << 6)	/* ENTRY_ACCESS_RW */
#define PTE_RO			(3ull << 6)	/* ENTRY_ACCESS_RO */
#define PTE_AF			(1ull << 10)	/* ENTRY_ACCESS_BIT */
#define PTE_NX			(1ull << 54)	/* ENTRY_NX_BIT */
#define MEMATTR_IDX_CACHED	0u		/* KBASE_MEMATTR_INDEX_IMPL_DEF_CACHE_POLICY */
#define MEMATTR_IDX_NC		5u		/* KBASE_MEMATTR_INDEX_NON_CACHEABLE */

/* AS MEMATTR bytes (K mem.h:112-189 with the ATTRIBUTE0 fields of hw_access_regmap.h:205-260: ALLOC_W bit0, ALLOC_R bit1, ALLOC_SEL 3:2
 * (IMPL 2, ALLOC 3), MEMORY_TYPE 7:6 (SHARED 0, NON_CACHEABLE 1, WRITE_BACK 2)), index 0..6 = IMPL_DEF 0x88, FORCE_TO_CACHE_ALL 0x8F,
 * WRITE_ALLOC 0x8D, OUTER_IMPL_DEF 0x88, OUTER_WA 0x8D, NON_CACHEABLE 0x4C, SHARED 0x08 (indices 0-5 equal the gs101 GPU_JOB_MEMATTR) */
#define FW_MEMATTR_LO		0x888D8F88u
#define FW_MEMATTR_HI		0x00084C8Du
/* TRANSCFG (K mmu_csf.c:50 + hw_direct.c:336-341): ADRMODE AARCH64_4K 6 | PTW_MEMATTR WB (2 << 24) | R_ALLOCATE (1 << 30); off = UNMAPPED 1 | same */
#define FW_TRANSCFG_ON		0x42000006u
#define FW_TRANSCFG_OFF		0x42000001u

struct fw_sec {
	uint32_t flags, va0, va1, d0, d1;
	uint32_t off;		/* byte offset of the backing inside the data area (plan) */
};

struct fw_img {
	uint32_t minor, major, hash, size;
	unsigned n;			/* non-PROT IFACE sections kept */
	unsigned n_prot;		/* PROT sections skipped (P :586-590) */
	unsigned n_other;		/* other entries skipped */
	uint32_t shared;		/* index of the shared section */
	uint32_t data_used;		/* bytes of the data area the plan uses */
	uint32_t build_off;		/* BUILD_INFO meta offset (0 = none) */
	struct fw_sec s[FW_MAX_SECS];
};

static inline uint32_t fw_rd32(const uint8_t *b, uint32_t off)
{
	return (uint32_t)b[off] | ((uint32_t)b[off + 1] << 8) | ((uint32_t)b[off + 2] << 16) | ((uint32_t)b[off + 3] << 24);
}

/* Parse + plan. NULL = ok and *img filled, else why. Every rule of P's loader that applies, plus our plan limits. */
static inline const char *fw_parse(const uint8_t *b, uint32_t len, struct fw_img *img)
{
	uint32_t off = FW_HDR_BYTES, used = 0;
	int have_shared = 0;

	img->n = img->n_prot = img->n_other = 0;
	img->shared = 0;
	img->build_off = 0;
	if (len < FW_HDR_BYTES || fw_rd32(b, 0) != FW_MAGIC)
		return "bad magic";
	img->minor = b[4];
	img->major = b[5];
	img->hash = fw_rd32(b, 8);
	img->size = fw_rd32(b, 16);
	if (img->major != 0)
		return "header major != 0";
	if (img->size > len || img->size < FW_HDR_BYTES)
		return "header size";
	while (off < img->size) {
		uint32_t h, esz, type;

		if (off + 4 > img->size)
			return "entry header past end";
		h = fw_rd32(b, off);
		esz = FW_E_SIZE(h);
		type = FW_E_TYPE(h);
		if ((off & 3u) || (esz & 3u) || esz < 4 || off + esz > img->size)
			return "entry size/alignment";
		if (type == FW_T_IFACE) {
			struct fw_sec s;
			uint32_t sz;

			if (esz < 4 + 20)
				return "iface entry too short";
			s.flags = fw_rd32(b, off + 4);
			s.va0 = fw_rd32(b, off + 8);
			s.va1 = fw_rd32(b, off + 12);
			s.d0 = fw_rd32(b, off + 16);
			s.d1 = fw_rd32(b, off + 20);
			if (s.d1 < s.d0 || s.va1 < s.va0 || s.d1 > len)
				return "section range";
			if ((s.va0 | s.va1) & (FW_PG - 1u))
				return "section va not page aligned";
			if (s.flags & ~FW_S_SUPPORTED)
				return "section flags";
			if (s.flags & FW_S_PROT) {
				img->n_prot++;
			} else {
				if (s.va0 == FW_SHARED_VA && !(s.flags & FW_S_SHARED))
					return "shared region not SHARED";
				sz = s.va1 - s.va0;
				if (s.d1 - s.d0 > sz)
					return "section data larger than section";
				if (sz) {
					if (s.va1 > FW_VA_LIMIT)
						return "section va above plan limit";
					for (unsigned i = 0; i < img->n; i++)
						if (s.va0 < img->s[i].va1 && img->s[i].va0 < s.va1)
							return "sections overlap";
					if (img->n >= FW_MAX_SECS)
						return "too many sections";
					if (sz > FW_DATA_BYTES - used)
						return "sections exceed the data area";
					s.off = used;
					used += sz;
					if (s.va0 == FW_SHARED_VA) {
						img->shared = img->n;
						have_shared = 1;
					}
					img->s[img->n++] = s;
				}
			}
		} else if (type == FW_T_BUILD_INFO) {
			if (esz >= 12)
				img->build_off = fw_rd32(b, off + 4);
		} else if (type > 4 && type != FW_T_BUILD_INFO && !(h & FW_E_OPTIONAL)) {
			return "unsupported non-optional entry";
		} else {
			img->n_other++;
		}
		off += esz;
	}
	if (!have_shared)
		return "no shared section";
	img->data_used = used;
	return 0;
}

/* L3 descriptor for one page of section s at physical pa (K get_mmu_flags + entry_set_ate, system coherency NONE). */
static inline uint64_t fw_pte(uint32_t flags, uint64_t pa)
{
	uint64_t e = pa | PTE_AF | PTE_ATE_L3;
	uint32_t cm = flags & FW_S_CACHE_MASK;

	e |= (uint64_t)(cm == FW_S_CACHED ? MEMATTR_IDX_CACHED : MEMATTR_IDX_NC) << 2;
	if (flags & FW_S_WR)
		e |= PTE_RW;
	else if (flags & FW_S_RD)
		e |= PTE_RO;
	if (!(flags & FW_S_EX))
		e |= PTE_NX;
	return e;
}

/* Global interface offsets (P panthor_fw.h:194-277) */
#define GLB_CTL_VERSION		0x00u
#define GLB_CTL_FEATURES	0x04u
#define GLB_CTL_INPUT_VA	0x08u
#define GLB_CTL_OUTPUT_VA	0x0Cu
#define GLB_CTL_GROUP_NUM	0x10u
#define GLB_CTL_GROUP_STRIDE	0x14u
#define GLB_IN_REQ		0x00u
#define GLB_IN_ACK_IRQ_MASK	0x04u
#define GLB_IN_PROGRESS_TIMER	0x10u
#define GLB_IN_POWEROFF_TIMER	0x14u
#define GLB_IN_CORE_EN_LO	0x18u
#define GLB_IN_CORE_EN_HI	0x1Cu
#define GLB_IN_IDLE_TIMER	0x80u
#define GLB_IN_BYTES		0x84u
#define GLB_OUT_ACK		0x00u
#define GLB_OUT_HALT_STATUS	0x10u
#define GLB_OUT_BYTES		0x14u
#define GLB_HALT_BIT		(1u << 0)
#define GLB_CFG_PROGRESS	(1u << 1)
#define GLB_CFG_ALLOC_EN	(1u << 2)
#define GLB_CFG_POWEROFF	(1u << 3)
#define GLB_COUNTER_EN		(1u << 7)
#define GLB_PING		(1u << 8)
#define GLB_IDLE_EN		(1u << 10)
#define GLB_STATE_MASK		(7u << 12)
#define GLB_STATE_HALT		(1u << 12)
#define GLB_IDLE		(1u << 26)
#define CSF_VERSION(ma, mi)	(((uint32_t)(ma) << 24) | ((uint32_t)(mi) << 16))

/* toggle_reqs (P panthor_fw.h:432-441): req bits in mask := NOT ack bits */
static inline uint32_t fw_toggle(uint32_t req, uint32_t ack, uint32_t mask)
{
	return (req & ~mask) | (~ack & mask);
}

/* the glb interface VAs must lie inside the shared section with room for the struct (P :875-889) */
static inline int fw_iface_ok(uint32_t va, uint32_t bytes, uint32_t sh0, uint32_t sh1)
{
	return va >= sh0 && va < sh1 && bytes <= sh1 - va && !(va & 3u);
}

/* Timer words (P panthor_fw_conv_timeout, system timer source): ceil(us * cntfrq / (1e6 << 10)) */
static inline uint32_t fw_timer(uint32_t us, uint64_t cntfrq)
{
	uint64_t d = 1000000ull << 10;

	return (uint32_t)(((uint64_t)us * cntfrq + d - 1) / d) & 0x7FFFFFFFu;
}

/* --- hardware stage (gpufw.c) --- */
int gpu_fw_run(void);
int gpu_fw_w32_allowed(uintptr_t pa, uint32_t v, uintptr_t scratch);
const uint8_t *gpu_fw_blob(uint32_t *len);	/* shim.c: the blob build.sh appended after _end ("PIXCSFFW" + u64 length), 0 if absent */
uintptr_t gpu_fw_scratch(void);			/* shim.c: FW_SCRATCH_BYTES, 4 KiB aligned, zeroed .bss */
void gpu_fw_cache_clean(uintptr_t pa, uint32_t len);	/* shim.c: dc civac range + dsb */
