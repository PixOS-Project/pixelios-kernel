/*
 * gpufw.c - Mali-G710 CSF firmware boot on gs201, stage (c) (see gpufw.h). HARDWARE WRITER, local
 * wip only until an independent review
 * (AGENTS.md rule 8). Freestanding, no static state; the shim runs with the CPU MMU off here
 * (Device memory: no CPU caching of the scratch).
 *
 * Sequence (P = Linux v7.3 panthor, cited per step):
 * 0. precheck (zero writes): the stage-(b) state (gate open, GPU_ID / L2_PRESENT == soc.json, L2 +
 * cores off, idle, no fault, RAWSTAT 0x100,
 * MCU disabled), AS0 unmapped and idle, the blob parses (fw_parse) and the plan fits the scratch.
 * 1. RAM only: copy every non-PROT IFACE section into the scratch, build L0..L3 tables mapping each
 * page at its MCU VA (panthor_fw_load_section_entry
 *     :640-686, our tables in K's format), clean the scratch to the point of coherency.
 * 2. COHERENCY_PROTOCOL = NONE (if not), L2_PWRON = 1, wait L2_READY (panthor_gpu_l2_power_on, P
 * panthor_gpu.c:300-318).
 * 3. AS0: TRANSTAB = L0 table, MEMATTR, TRANSCFG = AARCH64_4K | PTW WB | R_ALLOCATE, AS_COMMAND =
 * UPDATE, wait AS_STATUS.ACTIVE clear
 * (K kbase_mmu_hw_configure hw_direct.c:323-358; P panthor_mmu_as_enable :608-620, MCU VM = AS0
 * :759-761).
 * 4. MCU_CONTROL = AUTO (2), wait JOB_INT_RAWSTAT bit 31 (GLOBAL_IF) up to 1 s (P panthor_fw_start
 * :1127-1160).
 * 5. read the global control interface from the shared section (P :1010-1059); if version != 0 and
 * the input/output VAs are inside it:
 * global init (P panthor_fw_init_global_iface :1061-1096: core_en_mask, timers, ack_irq_mask,
 * IDLE_EN|COUNTER_EN, toggle CFG bits,
 * doorbell 0), then PING (toggle GLB_PING, doorbell 0, wait ack == req for the bit, P :1459-1481).
 * 6. stop, always once the MCU was started: GLB halt request + doorbell, wait MCU_STATUS == HALT (P
 * panthor_fw_halt_mcu / _wait_mcu_halted),
 * MCU_CONTROL = DISABLE, wait MCU_STATUS == DISABLED (P panthor_fw_stop); AS0 TRANSCFG = UNMAPPED +
 * UPDATE; L2_PWROFF; coherency restored.
 * Not done (P does them, not needed to see the firmware answer): GPU reset, IRQ enable/clear,
 * CSG/CS setup, trace buffers, CONFIG entries,
 * protected mode, perf counters, devfreq.
 * Writes: registers only through w32 -> gpu_fw_w32_allowed (exact address/value pairs below); RAM
 * only inside the scratch (plain stores
 * through ram32, bounds-checked against the scratch).
 */
#include <stdint.h>
#include "console.h"
#include "ramlog.h"
#include "gpuprobe.h"
#include "gpul2.h"
#include "gpufw.h"
#ifdef GPU_CS
#include "gpucs.h"
/* + the CS region (gpucs.h), shim.c sizes .gpufw to match */
#define FW_RAM_BYTES	(FW_SCRATCH_BYTES + CS_BYTES)
#else
#define FW_RAM_BYTES	FW_SCRATCH_BYTES
#endif

#if SOC_GS201 && defined(GPU_MALI) && defined(GPU_ID_EXPECT)

#define R(o)		(GPU_MALI + (uintptr_t)(o))
#define G_RAWSTAT	R(0x020u)
#define G_STATUS	R(0x034u)
#define G_FAULT		R(0x03Cu)
#define G_SH_PRESENT	R(0x100u)
#define G_L2_PRESENT	R(0x120u)
#define G_SH_READY	R(0x140u)
#define G_TI_READY	R(0x150u)
#define G_L2_READY	R(0x160u)
#define G_L2_ON		R(0x1A0u)
#define G_L2_OFF	R(0x1E0u)
#define G_SH_TRANS	R(0x200u)
#define G_L2_TRANS	R(0x220u)
#define G_COH		R(0x304u)
#define G_MCU_CTRL	R(0x700u)
#define G_MCU_STATUS	R(0x704u)
#define G_JOB_RAW	R(0x1000u)
#define G_MMU_RAW	R(0x2000u)
#define A_TT_LO		R(0x2400u)	/* AS0 (P panthor_mmu_regs.h: MMU_AS(0) = 0x2400) */
#define A_TT_HI		R(0x2404u)
#define A_MA_LO		R(0x2408u)
#define A_MA_HI		R(0x240Cu)
#define A_CMD		R(0x2418u)
#define A_FSTAT		R(0x241Cu)
#define A_FADDR_LO	R(0x2420u)
#define A_FADDR_HI	R(0x2424u)
#define A_STATUS	R(0x2428u)
#define A_TC_LO		R(0x2430u)
#define A_TC_HI		R(0x2434u)
#define A_FEXTRA_LO	R(0x2438u)	/* AS_FAULTEXTRA (P panthor_mmu_regs.h: MMU_AS + 0x38) */
#define A_FEXTRA_HI	R(0x243Cu)
#define G_DOORBELL0	R(0x80000u)	/* CSF_DOORBELL(0), P panthor_fw_regs.h:26 */
/* AS1 = MMU_AS(1) = 0x2400 + (1 << 6) (P panthor_mmu_regs.h:13-49), --gpu-cs only */
#define B_TT_LO		R(0x2440u)
#define B_TT_HI		R(0x2444u)
#define B_MA_LO		R(0x2448u)
#define B_MA_HI		R(0x244Cu)
#define B_CMD		R(0x2458u)
#define B_FSTAT		R(0x245Cu)
#define B_FADDR_LO	R(0x2460u)
#define B_STATUS	R(0x2468u)
#define B_TC_LO		R(0x2470u)
#define B_TC_HI		R(0x2474u)

#define AS_CMD_UPDATE	1u
#define MCU_AUTO	2u
#define MCU_DISABLE	0u
#define MCU_ST_DISABLED	0u
#define MCU_ST_HALT	2u
#define JOB_GLOBAL_IF	(1u << 31)
#define COH_NONE	31u
#define RAW_RESET_DONE	0x100u
#define POLLS		4000000u

int32_t gpu_fw_w32_allowed(uintptr_t pa, uint32_t v, uintptr_t scratch)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint64_t l0 = (uint64_t)scratch;

	if (pa == G_COH)
		return v == COH_NONE || v == 0u;
	if (pa == G_L2_ON || pa == G_L2_OFF)
		return v == GPU_L2_PRESENT;
	if (pa == A_TT_LO)
		return v == (uint32_t)l0;
	if (pa == A_TT_HI)
		return v == (uint32_t)(l0 >> 32);
	if (pa == A_MA_LO)
		return v == FW_MEMATTR_LO;
	if (pa == A_MA_HI)
		return v == FW_MEMATTR_HI;
	if (pa == A_TC_LO)
		return v == FW_TRANSCFG_ON || v == FW_TRANSCFG_OFF;
	if (pa == A_TC_HI)
		return v == 0u;
	if (pa == A_CMD)
		return v == AS_CMD_UPDATE;
	if (pa == G_MCU_CTRL)
		return v == MCU_AUTO || v == MCU_DISABLE;
	if (pa == G_DOORBELL0)
		return v == 1u;
#ifdef GPU_CS
	{
		uint64_t as1 = (uint64_t)scratch + FW_SCRATCH_BYTES + CS_AS1_L0;

		if (pa == B_TT_LO)
			return v == (uint32_t)as1;
		if (pa == B_TT_HI)
			return v == (uint32_t)(as1 >> 32);
		if (pa == B_MA_LO)
			return v == FW_MEMATTR_LO;
		if (pa == B_MA_HI)
			return v == FW_MEMATTR_HI;
		if (pa == B_TC_LO)
			return v == FW_TRANSCFG_ON || v == FW_TRANSCFG_OFF;
		if (pa == B_TC_HI)
			return v == 0u;
		if (pa == B_CMD)
			return v == AS_CMD_UPDATE;
	}
#endif
	return 0;
}

__attribute__((noinline)) static int32_t w32(uintptr_t pa, uint32_t v, uintptr_t scratch)
{
	if (!gpu_fw_w32_allowed(pa, v, scratch))
		return -2;
	return try_write32(pa, v) ? 0 : -1;
}

/* RAM store inside the scratch only (4-byte aligned). */
static void ram32(uintptr_t scratch, uintptr_t pa, uint32_t v)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	if (pa >= scratch && pa + 4u <= scratch + FW_RAM_BYTES && !(pa & 3u))
		*(volatile uint32_t *)pa = v;
}

static uint32_t ramr32(uintptr_t pa)
{
	/* style-allow: assert audited writer object (gpufw.o): no shim_assert_fail in its symbols */
	return *(volatile const uint32_t *)pa;
}

static uint32_t put_txt(char *d, uint32_t cap, uint32_t p, const char *s)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	while (*s && p + 1 < cap)
		d[p++] = *s++;
	return p;
}

static uint32_t put_hex(char *d, uint32_t cap, uint32_t p, uint64_t v, uint32_t digits)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	static const char hex[] = "0123456789ABCDEF";

	for (uint32_t i = 0; i < digits && p + 1 < cap; i++)
		d[p++] = hex[(v >> (4 * (digits - 1 - i))) & 0xf];
	return p;
}

static void emit(char *buf, uint32_t p)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	if (p >= RAMLOG_LINE_MAX)
		p = RAMLOG_LINE_MAX - 1;
	buf[p] = 0;
	con_str("GPU", buf);
}

static void say(const char *a, const char *b)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	char line[RAMLOG_LINE_MAX];
	uint32_t p = put_txt(line, sizeof(line), 0, "FW ");

	p = put_txt(line, sizeof(line), p, a);
	p = put_txt(line, sizeof(line), p, b);
	emit(line, p);
}

static void say_hex(const char *a, uint64_t v)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	char line[RAMLOG_LINE_MAX];
	uint32_t p = put_txt(line, sizeof(line), 0, "FW ");

	p = put_txt(line, sizeof(line), p, a);
	p = put_txt(line, sizeof(line), p, "=");
	p = put_hex(line, sizeof(line), p, v, v >> 32 ? 16 : 8);
	emit(line, p);
}

static void dump(const char *name, uintptr_t pa)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint32_t v;
	char line[RAMLOG_LINE_MAX];
	uint32_t p = put_txt(line, sizeof(line), 0, "FW ");

	p = put_txt(line, sizeof(line), p, name);
	if (try_read32(pa, &v)) {
		p = put_txt(line, sizeof(line), p, "=");
		p = put_hex(line, sizeof(line), p, v, 8);
	} else {
		p = put_txt(line, sizeof(line), p, " unreadable");
	}
	emit(line, p);
}

static void dump_state(void)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	dump("MCU_STATUS", G_MCU_STATUS);
	dump("JOB_IRQ_RAWSTAT", G_JOB_RAW);
	dump("MMU_IRQ_RAWSTAT", G_MMU_RAW);
	dump("GPU_IRQ_RAWSTAT", G_RAWSTAT);
	dump("GPU_FAULTSTATUS", G_FAULT);
	dump("GPU_STATUS", G_STATUS);
	dump("AS0_STATUS", A_STATUS);
	dump("AS0_FAULTSTATUS", A_FSTAT);
	dump("AS0_FAULTADDR_LO", A_FADDR_LO);
	dump("AS0_FAULTADDR_HI", A_FADDR_HI);
	dump("AS0_FAULTEXTRA_LO", A_FEXTRA_LO);
	dump("AS0_FAULTEXTRA_HI", A_FEXTRA_HI);
	dump("L2_READY", G_L2_READY);
	dump("SHADER_READY", G_SH_READY);
}

static int32_t is(uintptr_t pa, uint32_t want)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint32_t v;

	return try_read32(pa, &v) && v == want;
}

/* (reg & mask) == want within 1 s of CNTPCT */
static int32_t wait_reg(uintptr_t pa, uint32_t mask, uint32_t want)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint64_t t0 = touch_ticks(), lim = counter_freq();
	uint32_t v;

	for (uint32_t i = 0; i < POLLS; i++) {
		if (try_read32(pa, &v) && (v & mask) == want)
			return 1;
		if (touch_ticks() - t0 > lim)
			return 0;
	}
	return 0;
}

/* (RAM word & mask) == want within 1 s */
static int32_t wait_ram(uintptr_t pa, uint32_t mask, uint32_t want)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint64_t t0 = touch_ticks(), lim = counter_freq();

	for (uint32_t i = 0; i < POLLS; i++) {
		if ((ramr32(pa) & mask) == want)
			return 1;
		if (touch_ticks() - t0 > lim)
			return 0;
	}
	return 0;
}

static const char *precheck(uint32_t *coh)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint32_t top = 0, emb = 0, mt = 0, mc = 0, ms = 0;
	int32_t top_ok = try_read32(GPU_PMU_G3D_STAT, &top);
	int32_t emb_ok = try_read32(GPU_PMU_EMB_STAT, &emb);
	int32_t mux_ok = 0;
	enum gpu_gate g;

	if (!counter_freq())
		return "no-timer";
	if (top_ok && (top & 1u)) {
		int32_t a = try_read32(GPU_CMU_G3D + 0x620u, &mt);
		int32_t b = try_read32(GPU_CMU_G3D + 0x600u, &mc);
		int32_t c = try_read32(GPU_CMU_G3D + 0x610u, &ms);

		mux_ok = a && b && c;
	}
	g = gpu_gate(top_ok, top, emb_ok, emb, mux_ok, mt, mc, ms);
	if (g != GPU_GATE_OPEN)
		return gpu_gate_name(g);
	if (!is(R(0), GPU_ID_EXPECT))
		return "id-mismatch";
	if (!is(G_L2_PRESENT, GPU_L2_PRESENT))
		return "l2-present-mismatch";
	if (!is(G_L2_READY, 0) || !is(G_L2_TRANS, 0) || !is(G_SH_READY, 0) || !is(G_SH_TRANS, 0)
		|| !is(G_TI_READY, 0))
		return "gpu-not-off";
	if (!is(G_STATUS, 0) || !is(G_FAULT, 0) || !is(G_RAWSTAT, RAW_RESET_DONE))
		return "gpu-not-idle";
	if (!is(G_MCU_STATUS, MCU_ST_DISABLED))
		return "mcu-not-disabled";
	if (!is(A_STATUS, 0) || !is(G_JOB_RAW, 0) || !is(G_MMU_RAW, 0))
		return "as0-or-irq-not-idle";
	if (!try_read32(G_COH, coh) || (*coh != COH_NONE && *coh != 0u))
		return "coherency-unexpected";
	return 0;
}

/* RAM: copy sections, build tables. Returns 0 or why. */
/* one 4 KiB page at MCU VA va (AS0 tables at sc), allocating an L3 table on first use */
static const char *map_page(uintptr_t sc, uint32_t *nl3, uint32_t va, uint64_t pte)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uintptr_t l2e = sc + 2u * FW_PG + 8u * (va >> 21), l3;

	if (!(ramr32(l2e) & 1u)) {
		if (*nl3 >= FW_TBL_PAGES - 3u)
			return "too many L3 tables";
		l3 = sc + (3u + (*nl3)++) * FW_PG;
		ram32(sc, l2e, (uint32_t)l3 | (uint32_t)PTE_VALID_TABLE);
		ram32(sc, l2e + 4u, (uint32_t)((uint64_t)l3 >> 32));
	}
	l3 = (uintptr_t)(ramr32(l2e) & ~0xFFFu) | ((uintptr_t)ramr32(l2e + 4u) << 32);
	ram32(sc, l3 + 8u * ((va >> 12) & 511u), (uint32_t)pte);
	ram32(sc, l3 + 8u * ((va >> 12) & 511u) + 4u, (uint32_t)(pte >> 32));
	return 0;
}

#ifdef GPU_CS
/* --gpu-cs memory: MCU (AS0) mappings of the queue io pages and suspend buffers,
	the group's AS1 tables (ring + target), the program */
static const char *build_cs(uintptr_t sc, uint32_t *nl3)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uintptr_t cs = sc + FW_SCRATCH_BYTES, l3 = cs + CS_AS1_L3;
	/* cache mode NONE -> MEMATTR index 5, NX (fw_pte) */
	const uint32_t rw = FW_S_RD | FW_S_WR, ro = FW_S_RD;
	uint64_t prog[CS_PROG_WORDS];
	const char *why = 0;

	for (uint32_t o = 0; o < 0x2000u && !why; o += FW_PG)
		why = map_page(sc, nl3, CS_MCU_IO + o, fw_pte(rw, (uint64_t)(cs + CS_IO_IN + o)));
	for (uint32_t o = 0; o < CS_SUSP_MAX && !why; o += FW_PG)
		why = map_page(sc, nl3, CS_MCU_SUSP + o, fw_pte(rw, (uint64_t)(cs + CS_SUSP + o)));
	for (uint32_t o = 0; o < CS_PROTM_MAX && !why; o += FW_PG)
		why = map_page(sc, nl3, CS_MCU_PROTM + o, fw_pte(rw, (uint64_t)(cs + CS_PROTM + o)));
	if (why)
		return why;
	/* AS1: L0[0] -> L1, L1[0] -> L2, L2[0] -> L3; L3[0x100] = target, L3[0x101] = ring */
	ram32(sc, cs + CS_AS1_L0, (uint32_t)(cs + CS_AS1_L1) | (uint32_t)PTE_VALID_TABLE);
	ram32(sc, cs + CS_AS1_L0 + 4u, (uint32_t)((uint64_t)(cs + CS_AS1_L1) >> 32));
	ram32(sc, cs + CS_AS1_L1, (uint32_t)(cs + CS_AS1_L2) | (uint32_t)PTE_VALID_TABLE);
	ram32(sc, cs + CS_AS1_L1 + 4u, (uint32_t)((uint64_t)(cs + CS_AS1_L2) >> 32));
	ram32(sc, cs + CS_AS1_L2, (uint32_t)l3 | (uint32_t)PTE_VALID_TABLE);
	ram32(sc, cs + CS_AS1_L2 + 4u, (uint32_t)((uint64_t)l3 >> 32));
	{
		uint64_t t = fw_pte(rw, (uint64_t)(cs + CS_TARGET)), r = fw_pte(ro,
			(uint64_t)(cs + CS_RING));

		ram32(sc, l3 + 8u * (CS_VA_TARGET >> 12), (uint32_t)t);
		ram32(sc, l3 + 8u * (CS_VA_TARGET >> 12) + 4u, (uint32_t)(t >> 32));
		ram32(sc, l3 + 8u * (CS_VA_RING >> 12), (uint32_t)r);
		ram32(sc, l3 + 8u * (CS_VA_RING >> 12) + 4u, (uint32_t)(r >> 32));
	}
	cs_program(prog);
	for (uint32_t i = 0; i < CS_PROG_WORDS; i++) {
		ram32(sc, cs + CS_RING + 8u * i, (uint32_t)prog[i]);
		ram32(sc, cs + CS_RING + 8u * i + 4u, (uint32_t)(prog[i] >> 32));
	}
	return 0;
}
#endif

static const char *build(uintptr_t sc, const uint8_t *b, const struct fw_img *im)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uintptr_t l0 = sc, l1 = sc + FW_PG, l2 = sc + 2u * FW_PG, data = sc + FW_TBL_PAGES * FW_PG;
	uint32_t nl3 = 0;

	/* .gpufw is NOLOAD and not zeroed by start.S */
	for (uintptr_t a = sc; a < sc + FW_RAM_BYTES; a += 4u)
		ram32(sc, a, 0);
	ram32(sc, l0, (uint32_t)l1 | (uint32_t)PTE_VALID_TABLE);
	ram32(sc, l0 + 4u, (uint32_t)((uint64_t)l1 >> 32));
	ram32(sc, l1, (uint32_t)l2 | (uint32_t)PTE_VALID_TABLE);
	ram32(sc, l1 + 4u, (uint32_t)((uint64_t)l2 >> 32));
	for (uint32_t k = 0; k < im->n; k++) {
		const struct fw_sec *s = &im->s[k];
		uintptr_t dst = data + s->off;
		uint32_t n = s->d1 - s->d0;

		for (uint32_t i = 0; i + 4u <= n; i += 4u)
			ram32(sc, dst + i, fw_rd32(b, s->d0 + i));
		if (n & 3u) {	/* tail word, zero-padded (the area is zero) */
			uint32_t w = 0;

			for (uint32_t i = n & ~3u; i < n; i++)
				w |= (uint32_t)b[s->d0 + i] << (8u * (i & 3u));
			ram32(sc, dst + (n & ~3u), w);
		}
		for (uint32_t va = s->va0; va < s->va1; va += FW_PG) {
			const char *why = map_page(sc, &nl3, va, fw_pte(s->flags,
				(uint64_t)(dst + (va - s->va0))));

			if (why)
				return why;
		}
	}
#ifdef GPU_CS
	{
		const char *why = build_cs(sc, &nl3);

		if (why)
			return why;
	}
#endif
	(void)l2;
	gpu_fw_cache_clean(sc, FW_RAM_BYTES);
	return 0;
}

static void report_glb(uintptr_t ctl)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	say_hex("glb version", ramr32(ctl + GLB_CTL_VERSION));
	say_hex("glb features", ramr32(ctl + GLB_CTL_FEATURES));
	say_hex("glb input_va", ramr32(ctl + GLB_CTL_INPUT_VA));
	say_hex("glb output_va", ramr32(ctl + GLB_CTL_OUTPUT_VA));
	say_hex("glb group_num", ramr32(ctl + GLB_CTL_GROUP_NUM));
	say_hex("glb group_stride", ramr32(ctl + GLB_CTL_GROUP_STRIDE));
}

/* CSG control blocks at 0x1000 + i * group_stride of the shared section (P panthor_fw.c:215,
	:891-998; struct panthor_fw_csg_control_iface
 * features, input_va, output_va, suspend_size, protm_suspend_size, stream_num, stream_stride). RAM
 * reads, bounded by the section size. */
static void report_csg(uintptr_t ctl, uint32_t sec_bytes)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint32_t n = ramr32(ctl + GLB_CTL_GROUP_NUM), stride = ramr32(ctl + GLB_CTL_GROUP_STRIDE);

	if (n > 31u)
		n = 31u;
	for (uint32_t i = 0; i < n; i++) {
		uint64_t o = 0x1000u + (uint64_t)i * stride;
		char line[RAMLOG_LINE_MAX];
		uint32_t p;

		if (stride < 28u || o + 28u > sec_bytes) {
			say("csg block outside the shared section, stop", "");
			return;
		}
		p = put_txt(line, sizeof(line), 0, "FW csg");
		p = put_hex(line, sizeof(line), p, i, 2);
		p = put_txt(line, sizeof(line), p, " feat=");
		p = put_hex(line, sizeof(line), p, ramr32(ctl + (uintptr_t)o), 8);
		p = put_txt(line, sizeof(line), p, " in=");
		p = put_hex(line, sizeof(line), p, ramr32(ctl + (uintptr_t)o + 4u), 8);
		p = put_txt(line, sizeof(line), p, " out=");
		p = put_hex(line, sizeof(line), p, ramr32(ctl + (uintptr_t)o + 8u), 8);
		p = put_txt(line, sizeof(line), p, " susp=");
		p = put_hex(line, sizeof(line), p, ramr32(ctl + (uintptr_t)o + 12u), 8);
		p = put_txt(line, sizeof(line), p, " cs=");
		p = put_hex(line, sizeof(line), p, ramr32(ctl + (uintptr_t)o + 20u), 2);
		p = put_txt(line, sizeof(line), p, " cs_stride=");
		p = put_hex(line, sizeof(line), p, ramr32(ctl + (uintptr_t)o + 24u), 4);
		emit(line, p);
	}
}

#ifdef GPU_CS
static void say_kv(const char *a, uint64_t v)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	say_hex(a, v);
}

/* globally ring the CSG 0 doorbell: toggle GLB doorbell_req bit 0 against doorbell_ack,
	then CSF_DOORBELL(0) (P panthor_fw.c:1451-1457) */
static void glb_ring_csg0(uintptr_t sc, uintptr_t in, uintptr_t out)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint32_t r = ramr32(in + GLB_IN_DOORBELL_REQ);

	ram32(sc, in + GLB_IN_DOORBELL_REQ, (r & ~1u) | (~ramr32(out + GLB_OUT_DOORBELL_ACK) & 1u));
#if defined(__aarch64__)
	__asm__ volatile("dmb osh" ::: "memory");
#else
	__sync_synchronize();	/* host test build */
#endif
	(void)w32(G_DOORBELL0, 1u, sc);
}

static void cs_report(uintptr_t csg_out, uintptr_t cs_out, uintptr_t io_out, uintptr_t target)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	say_kv("cs csg ack", ramr32(csg_out + CSG_OUT_ACK));
	say_kv("cs csg status_state", ramr32(csg_out + CSG_OUT_STATUS_STATE));
	say_kv("cs ack", ramr32(cs_out + CS_OUT_ACK));
	say_kv("cs cmd_ptr", (uint64_t)ramr32(cs_out + CS_OUT_CMD_PTR) |
	    ((uint64_t)ramr32(cs_out + CS_OUT_CMD_PTR + 4u) << 32));
	say_kv("cs status_wait", ramr32(cs_out + CS_OUT_WAIT));
	say_kv("cs scoreboards", ramr32(cs_out + CS_OUT_SCOREBOARDS));
	say_kv("cs blocked_reason", ramr32(cs_out + CS_OUT_BLOCKED));
	say_kv("cs fault", ramr32(cs_out + CS_OUT_FAULT));
	say_kv("cs fatal", ramr32(cs_out + CS_OUT_FATAL));
	say_kv("cs fault_info", (uint64_t)ramr32(cs_out + CS_OUT_FAULT_INFO) |
	    ((uint64_t)ramr32(cs_out + CS_OUT_FAULT_INFO + 4u) << 32));
	say_kv("cs fatal_info", (uint64_t)ramr32(cs_out + CS_OUT_FATAL_INFO) |
	    ((uint64_t)ramr32(cs_out + CS_OUT_FATAL_INFO + 4u) << 32));
	say_kv("cs io extract", ramr32(io_out));
	say_kv("cs io active", ramr32(io_out + 8u));
	say_kv("cs target", ramr32(target));
	dump("MMU_IRQ_RAWSTAT", G_MMU_RAW);
	dump("JOB_IRQ_RAWSTAT", G_JOB_RAW);
	dump("AS1_STATUS", B_STATUS);
	dump("AS1_FAULTSTATUS", B_FSTAT);
	dump("AS1_FAULTADDR_LO", B_FADDR_LO);
	dump("GPU_FAULTSTATUS", G_FAULT);
	dump("SHADER_READY", G_SH_READY);
}

/* stage (d0): CSG 0 / CS 0 in AS1 run the gpucs.h program (store CS_MAGIC at CS_VA_TARGET).
 * 0 = the store landed and the group terminated. */
static int32_t cs_test(uintptr_t sc, uintptr_t sh, uint32_t sh0, uint32_t sh1, uintptr_t in,
	uintptr_t out)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	/* style-allow: func-len one linear program sequence (describe, AS1, CS/CSG slots, ring, wait,
	 * report, terminate) whose undo is its own as1_off label; a split would move the undo away */
	uintptr_t cs = sc + FW_SCRATCH_BYTES, csg_ctl = sh + 0x1000u, cs_ctl = csg_ctl + 0x40u;
	uintptr_t csg_in, csg_out, cs_in, cs_out, target = cs + CS_TARGET, io_in = cs + CS_IO_IN,
		io_out = cs + CS_IO_OUT;
	uint32_t susp = ramr32(csg_ctl + CSG_CTL_SUSPEND), protm = ramr32(csg_ctl + CSG_CTL_PROTM),
		feat = ramr32(cs_ctl + CS_CTL_FEATURES);
	uint32_t cores = 0, shp = 0, req, ack, rc = 1;
	const char *res = "timeout";

	say_kv("cs csg0 features", ramr32(csg_ctl + CSG_CTL_FEATURES));
	say_kv("cs csg0 suspend_size", susp);
	say_kv("cs csg0 protm_suspend_size", protm);
	say_kv("cs cs0 features", feat);
	say_kv("cs cs0 input_va", ramr32(cs_ctl + CS_CTL_INPUT_VA));
	say_kv("cs cs0 output_va", ramr32(cs_ctl + CS_CTL_OUTPUT_VA));
	if (!fw_iface_ok(ramr32(csg_ctl + CSG_CTL_INPUT_VA), CSG_IN_BYTES, sh0, sh1)
		|| !fw_iface_ok(ramr32(csg_ctl + CSG_CTL_OUTPUT_VA), CSG_OUT_BYTES, sh0, sh1) ||
	    !fw_iface_ok(ramr32(cs_ctl + CS_CTL_INPUT_VA), CS_IN_BYTES, sh0, sh1)
	    	|| !fw_iface_ok(ramr32(cs_ctl + CS_CTL_OUTPUT_VA), CS_OUT_BYTES, sh0, sh1)) {
		say("cs refused: ", "CSG0/CS0 interface outside the shared section");
		return 1;
	}
	if (susp > CS_SUSP_MAX || (feat & 0xFFu) + 1u < 8u) {
		say("cs refused: ", "suspend size or CS register count");
		return 1;
	}
	csg_in = sh + (ramr32(csg_ctl + CSG_CTL_INPUT_VA) - sh0);
	csg_out = sh + (ramr32(csg_ctl + CSG_CTL_OUTPUT_VA) - sh0);
	cs_in = sh + (ramr32(cs_ctl + CS_CTL_INPUT_VA) - sh0);
	cs_out = sh + (ramr32(cs_ctl + CS_CTL_OUTPUT_VA) - sh0);
	(void)try_read32(G_SH_PRESENT, &shp);
	cores = gpu_popcount32(shp);
	/* 1. AS1 (kbase order) */
	if (w32(B_TC_LO, FW_TRANSCFG_ON, sc) || w32(B_TC_HI, 0, sc) || w32(B_TT_LO,
		(uint32_t)(uint64_t)(cs + CS_AS1_L0), sc) ||
	    w32(B_TT_HI, (uint32_t)((uint64_t)(cs + CS_AS1_L0) >> 32), sc) || w32(B_MA_LO,
	    	FW_MEMATTR_LO, sc) || w32(B_MA_HI, FW_MEMATTR_HI, sc) ||
	    w32(B_CMD, AS_CMD_UPDATE, sc) || !wait_reg(B_STATUS, 1u, 0u)) {
		say("cs: AS1 setup failed", "");
		goto as1_off;
	}
/* 2. queue: input insert = program length, extract = output extract = 0 (the CS region is zero) */

	ram32(sc, io_in + 0u, CS_PROG_WORDS * 8u);
	/* 3. CS 0 (P cs_slot_prog_locked :1185-1211) */
	ram32(sc, cs_in + CS_IN_CONFIG, 1u | (1u << 8));
	ram32(sc, cs_in + CS_IN_ACK_IRQ_MASK, 0xFFFFFFFFu);
	ram32(sc, cs_in + CS_IN_RING_BASE, CS_VA_RING);
	ram32(sc, cs_in + CS_IN_RING_BASE + 4u, 0);
	ram32(sc, cs_in + CS_IN_RING_SIZE, CS_RING_BYTES);
	ram32(sc, cs_in + CS_IN_RING_INPUT, CS_MCU_IO);
	ram32(sc, cs_in + CS_IN_RING_INPUT + 4u, 0);
	ram32(sc, cs_in + CS_IN_RING_OUTPUT, CS_MCU_IO + 0x1000u);
	ram32(sc, cs_in + CS_IN_RING_OUTPUT + 4u, 0);
	req = ramr32(cs_in + CS_IN_REQ);
	ram32(sc, cs_in + CS_IN_REQ, (req & ~(CS_STATE_MASK | CS_IDLE_SYNC_WAIT | CS_IDLE_EMPTY)) |
	    CS_STATE_START | CS_IDLE_SYNC_WAIT | CS_IDLE_EMPTY);
	/* 4. CSG 0 (P csg_slot_prog_locked :1439-1471) */
	ram32(sc, csg_in + CSG_IN_ALLOW_COMPUTE, shp);
	ram32(sc, csg_in + CSG_IN_ALLOW_COMPUTE + 4u, 0);
	ram32(sc, csg_in + CSG_IN_ALLOW_FRAGMENT, shp);
	ram32(sc, csg_in + CSG_IN_ALLOW_FRAGMENT + 4u, 0);
	ram32(sc, csg_in + CSG_IN_ALLOW_OTHER, 1u);
	ram32(sc, csg_in + CSG_IN_ENDPOINT_REQ, cs_ep_req(cores));
	ram32(sc, csg_in + CSG_IN_SUSPEND_BUF, CS_MCU_SUSP);
	ram32(sc, csg_in + CSG_IN_SUSPEND_BUF + 4u, 0);
	ram32(sc, csg_in + CSG_IN_PROTM_BUF, protm && protm <= CS_PROTM_MAX ? CS_MCU_PROTM : 0u);
	ram32(sc, csg_in + CSG_IN_PROTM_BUF + 4u, 0);
	ram32(sc, csg_in + CSG_IN_CONFIG, 1u);	/* AS1 */
	ram32(sc, csg_in + CSG_IN_ACK_IRQ_MASK, 0xFFFFFFFFu);
	req = ramr32(csg_in + CSG_IN_DOORBELL_REQ);
	ram32(sc, csg_in + CSG_IN_DOORBELL_REQ,
		(req & ~1u) | (~ramr32(csg_out + CSG_OUT_DOORBELL_ACK) & 1u));
	/* 5. START + endpoint config (P :2379-2385) */
	req = ramr32(csg_in + CSG_IN_REQ);
	ack = ramr32(csg_out + CSG_OUT_ACK);
	req = (req & ~(CSG_STATE_MASK | CSG_EP_CONFIG)) | CSG_STATE_START | (~ack & CSG_EP_CONFIG);
	ram32(sc, csg_in + CSG_IN_REQ, req);
	/* 6. ring */
	glb_ring_csg0(sc, in, out);
	/* 7. wait for the START ack, then for the store */
	say(wait_ram(csg_out + CSG_OUT_ACK, CSG_STATE_MASK | CSG_EP_CONFIG,
		req & (CSG_STATE_MASK | CSG_EP_CONFIG)) ? "cs: CSG0 START acked" :
	    (wait_ram(csg_out + CSG_OUT_ACK, CSG_STATE_MASK, CSG_STATE_START) ?
		"cs: CSG0 state START acked (EP_CONFIG not)" : "cs: CSG0 START NOT acked"), "");
	if (wait_ram(target, 0xFFFFFFFFu, CS_MAGIC)) {
		res = "stored";
		rc = 0;
	} else if ((ramr32(cs_in + CS_IN_REQ) ^ ramr32(cs_out + CS_OUT_ACK)) &
	    (CS_FAULT_BIT | CS_FATAL_BIT)) {
		res = "cs-fault";
	}
	(void)wait_ram(io_out, 0xFFFFFFFFu, CS_PROG_WORDS * 8u);
	cs_report(csg_out, cs_out, io_out, target);
	/* 8. TERMINATE the group, stop the CS (P :2293-2295, cs_slot_reset_locked :1233-1235) */
	req = ramr32(csg_in + CSG_IN_REQ);
	ram32(sc, csg_in + CSG_IN_REQ, (req & ~CSG_STATE_MASK) | CSG_STATE_TERMINATE);
	glb_ring_csg0(sc, in, out);
	if (!wait_ram(csg_out + CSG_OUT_ACK, CSG_STATE_MASK, CSG_STATE_TERMINATE)) {
		say("cs: CSG0 TERMINATE NOT acked", "");
		rc = 1;
	} else {
		say("cs: CSG0 terminated", "");
	}
	req = ramr32(cs_in + CS_IN_REQ);
	ram32(sc, cs_in + CS_IN_REQ, req & ~CS_STATE_MASK);
	say("cs SUMMARY result=", res);
as1_off:
	(void)w32(B_TC_LO, FW_TRANSCFG_OFF, sc);
	(void)w32(B_TC_HI, 0, sc);
	(void)w32(B_CMD, AS_CMD_UPDATE, sc);
	(void)wait_reg(B_STATUS, 1u, 0u);
	return (int32_t)rc;
}
#endif

int32_t gpu_fw_run(void)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	/* style-allow: func-len one linear bring-up (blob, precheck, tables, L2, AS0, MCU, global init,
	 * ping, stop) whose error paths are its own undo chain (goto l2_off/as_off); that is the
	 * reviewed unit */
	uintptr_t sc = gpu_fw_scratch();
	uint32_t len = 0, coh = 0;
	const uint8_t *b = gpu_fw_blob(&len);
	struct fw_img im;
	const char *why;
	const char *res_boot = "no", *res_ping = "not-tried", *res_stop = "ok";
	uintptr_t sh, ctl, in = 0, out = 0;
	uint32_t ver = 0, sh_mask = 0;
	int32_t coh_set = 0, ok = 0, have_state = 0;

	if (!b) {
		say("refused: ", "no firmware blob in the image (build.sh --gpu-fw FILE)");
		return 1;
	}
	why = fw_parse(b, len, &im);
	if (why) {
		say("refused: blob: ", why);
		return 1;
	}
	say_hex("blob bytes", len);
	say_hex("blob hdr minor", im.minor);
	say_hex("blob version_hash", im.hash);
	say_hex("sections", im.n);
	say_hex("prot sections skipped", im.n_prot);
	say_hex("data bytes", im.data_used);
	say_hex("scratch", (uint64_t)sc);
	why = precheck(&coh);
	if (why) {
		say("refused: ", why);
		say("no write was made", "");
		return 1;
	}
	why = build(sc, b, &im);
	if (why) {
		say("refused: plan: ", why);
		return 1;
	}
	sh = sc + FW_TBL_PAGES * FW_PG + im.s[im.shared].off;
	/* the global control interface sits at the start of the shared section (P :1014-1016) */
	ctl = sh;
	if (coh != COH_NONE) {
		if (w32(G_COH, COH_NONE, sc))
			return 1;
		coh_set = 1;
	}
	if (w32(G_L2_ON, GPU_L2_PRESENT, sc) || !wait_reg(G_L2_READY, 0xFFFFFFFFu, GPU_L2_PRESENT)) {
		say("L2 did not come up", "");
		dump_state();
		goto l2_off;
	}
	dump("MMU_IRQ_RAWSTAT after L2 on", G_MMU_RAW);
/* kbase order (kbase_mmu_hw_configure hw_direct.c:348-350): TRANSCFG, TRANSTAB, MEMATTR, then
 * UPDATE */

	if (w32(A_TC_LO, FW_TRANSCFG_ON, sc) || w32(A_TC_HI, 0, sc) ||
	    w32(A_TT_LO, (uint32_t)(uint64_t)sc, sc) || w32(A_TT_HI, (uint32_t)((uint64_t)sc >> 32),
	    	sc) ||
	    w32(A_MA_LO, FW_MEMATTR_LO, sc) || w32(A_MA_HI, FW_MEMATTR_HI, sc) || w32(A_CMD,
	    	AS_CMD_UPDATE, sc) ||
	    !wait_reg(A_STATUS, 1u, 0u)) {
		say("AS0 setup failed", "");
		dump_state();
		goto as_off;
	}
	dump("MMU_IRQ_RAWSTAT after AS0 update", G_MMU_RAW);
	dump("AS0_TRANSTAB_LO", A_TT_LO);
	dump("AS0_TRANSCFG_LO", A_TC_LO);	/* the stage-(c) bus-error bit: AS setup or firmware? */
	/* 4. boot the MCU */
	if (w32(G_MCU_CTRL, MCU_AUTO, sc)) {
		say("MCU_CONTROL write failed", "");
		goto as_off;
	}
	if (wait_reg(G_JOB_RAW, JOB_GLOBAL_IF, JOB_GLOBAL_IF))
		res_boot = "global-if";
	else
		res_boot = "timeout";
	dump_state();
	report_glb(ctl);
	report_csg(ctl, im.s[im.shared].va1 - im.s[im.shared].va0);
	ver = ramr32(ctl + GLB_CTL_VERSION);
	have_state = ver >= CSF_VERSION(4, 1);
	if (ver != 0 && fw_iface_ok(ramr32(ctl + GLB_CTL_INPUT_VA), GLB_IN_BYTES, im.s[im.shared].va0,
		im.s[im.shared].va1) &&
	    fw_iface_ok(ramr32(ctl + GLB_CTL_OUTPUT_VA), GLB_OUT_BYTES, im.s[im.shared].va0,
	    	im.s[im.shared].va1)) {
		uint32_t req, ack;

		in = sh + (ramr32(ctl + GLB_CTL_INPUT_VA) - im.s[im.shared].va0);
		out = sh + (ramr32(ctl + GLB_CTL_OUTPUT_VA) - im.s[im.shared].va0);
		/* 5. global init (P :1061-1096) */
		try_read32(G_SH_PRESENT, &sh_mask);
		ram32(sc, in + GLB_IN_CORE_EN_LO, sh_mask);
		ram32(sc, in + GLB_IN_CORE_EN_HI, 0);
		ram32(sc, in + GLB_IN_POWEROFF_TIMER, fw_timer(10000u, counter_freq()));
		ram32(sc, in + GLB_IN_PROGRESS_TIMER, (uint32_t)((5ull * 500 * 1024 * 1024) >> 10));
		ram32(sc, in + GLB_IN_IDLE_TIMER, fw_timer(800u, counter_freq()));
		ram32(sc, in + GLB_IN_ACK_IRQ_MASK,
			GLB_CFG_ALLOC_EN | GLB_PING | GLB_CFG_PROGRESS | GLB_CFG_POWEROFF | GLB_IDLE_EN |
			GLB_IDLE | (have_state ? GLB_STATE_MASK : 0u));
		req = ramr32(in + GLB_IN_REQ);
		ack = ramr32(out + GLB_OUT_ACK);
		req = (req & ~(GLB_IDLE_EN | GLB_COUNTER_EN)) | GLB_IDLE_EN | GLB_COUNTER_EN;
		req = fw_toggle(req, ack, GLB_CFG_ALLOC_EN | GLB_CFG_POWEROFF | GLB_CFG_PROGRESS);
		ram32(sc, in + GLB_IN_REQ, req);
		(void)w32(G_DOORBELL0, 1u, sc);
		say(wait_ram(out + GLB_OUT_ACK, GLB_CFG_ALLOC_EN | GLB_CFG_POWEROFF | GLB_CFG_PROGRESS,
			     req & (GLB_CFG_ALLOC_EN | GLB_CFG_POWEROFF | GLB_CFG_PROGRESS)) ?
		    "cfg acked" : "cfg NOT acked", "");
		/* PING (P :1459-1481) */
		req = fw_toggle(ramr32(in + GLB_IN_REQ), ramr32(out + GLB_OUT_ACK), GLB_PING);
		ram32(sc, in + GLB_IN_REQ, req);
		(void)w32(G_DOORBELL0, 1u, sc);
		res_ping = wait_ram(out + GLB_OUT_ACK, GLB_PING, req & GLB_PING) ? "acked" : "timeout";
		say_hex("glb req", ramr32(in + GLB_IN_REQ));
		say_hex("glb ack", ramr32(out + GLB_OUT_ACK));
		ok = res_ping[0] == 'a';
#ifdef GPU_CS
		if (ok)
			ok = cs_test(sc, sh, im.s[im.shared].va0, im.s[im.shared].va1, in, out) == 0;
#endif
	}
	/* 6. stop */
	if (out) {
		uint32_t req = ramr32(in + GLB_IN_REQ);

		req = have_state ? ((req & ~GLB_STATE_MASK) | GLB_STATE_HALT) : (req | GLB_HALT_BIT);
		ram32(sc, in + GLB_IN_REQ, req);
		(void)w32(G_DOORBELL0, 1u, sc);
		if (!wait_reg(G_MCU_STATUS, 0xFFFFFFFFu, MCU_ST_HALT))
			res_stop = "halt-timeout";
		say_hex("glb halt_status", ramr32(out + GLB_OUT_HALT_STATUS));
	}
	(void)w32(G_MCU_CTRL, MCU_DISABLE, sc);
	if (!wait_reg(G_MCU_STATUS, 0xFFFFFFFFu, MCU_ST_DISABLED))
		res_stop = "disable-timeout";
as_off:
	(void)w32(A_TC_LO, FW_TRANSCFG_OFF, sc);
	(void)w32(A_TC_HI, 0, sc);
	(void)w32(A_CMD, AS_CMD_UPDATE, sc);
	(void)wait_reg(A_STATUS, 1u, 0u);
l2_off:
	if (wait_reg(G_L2_TRANS, 0xFFFFFFFFu, 0) && is(G_L2_READY, GPU_L2_PRESENT)) {
		(void)w32(G_L2_OFF, GPU_L2_PRESENT, sc);
		(void)wait_reg(G_L2_READY, 0xFFFFFFFFu, 0);
	}
	if (coh_set)
		(void)w32(G_COH, coh, sc);
	dump_state();
	{
		char line[RAMLOG_LINE_MAX];
		uint32_t p = put_txt(line, sizeof(line), 0, "FW SUMMARY boot=");

		p = put_txt(line, sizeof(line), p, res_boot);
		p = put_txt(line, sizeof(line), p, " version=");
		p = put_hex(line, sizeof(line), p, ver, 8);
		p = put_txt(line, sizeof(line), p, " ping=");
		p = put_txt(line, sizeof(line), p, res_ping);
		p = put_txt(line, sizeof(line), p, " stop=");
		p = put_txt(line, sizeof(line), p, res_stop);
		emit(line, p);
	}
	return ok ? 0 : 1;
}

#else

int32_t gpu_fw_w32_allowed(uintptr_t pa, uint32_t v, uintptr_t scratch)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	(void)pa;
	(void)v;
	(void)scratch;
	return 0;
}

int32_t gpu_fw_run(void)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	con_str("GPU", "FW refused: not a gs201 build");
	return 1;
}

#endif
