/*
 * gpufw.c - Mali-G710 CSF firmware boot on gs201, stage (c) (see gpufw.h). HARDWARE WRITER, local wip only until an independent review
 * (AGENTS.md rule 8). Freestanding, no static state; the shim runs with the CPU MMU off here (Device memory: no CPU caching of the scratch).
 *
 * Sequence (P = Linux v7.3 panthor, cited per step):
 *  0. precheck (zero writes): the stage-(b) state (gate open, GPU_ID / L2_PRESENT == soc.json, L2 + cores off, idle, no fault, RAWSTAT 0x100,
 *     MCU disabled), AS0 unmapped and idle, the blob parses (fw_parse) and the plan fits the scratch.
 *  1. RAM only: copy every non-PROT IFACE section into the scratch, build L0..L3 tables mapping each page at its MCU VA (panthor_fw_load_section_entry
 *     :640-686, our tables in K's format), clean the scratch to the point of coherency.
 *  2. COHERENCY_PROTOCOL = NONE (if not), L2_PWRON = 1, wait L2_READY (panthor_gpu_l2_power_on, P panthor_gpu.c:300-318).
 *  3. AS0: TRANSTAB = L0 table, MEMATTR, TRANSCFG = AARCH64_4K | PTW WB | R_ALLOCATE, AS_COMMAND = UPDATE, wait AS_STATUS.ACTIVE clear
 *     (K kbase_mmu_hw_configure hw_direct.c:323-358; P panthor_mmu_as_enable :608-620, MCU VM = AS0 :759-761).
 *  4. MCU_CONTROL = AUTO (2), wait JOB_INT_RAWSTAT bit 31 (GLOBAL_IF) up to 1 s (P panthor_fw_start :1127-1160).
 *  5. read the global control interface from the shared section (P :1010-1059); if version != 0 and the input/output VAs are inside it:
 *     global init (P panthor_fw_init_global_iface :1061-1096: core_en_mask, timers, ack_irq_mask, IDLE_EN|COUNTER_EN, toggle CFG bits,
 *     doorbell 0), then PING (toggle GLB_PING, doorbell 0, wait ack == req for the bit, P :1459-1481).
 *  6. stop, always once the MCU was started: GLB halt request + doorbell, wait MCU_STATUS == HALT (P panthor_fw_halt_mcu / _wait_mcu_halted),
 *     MCU_CONTROL = DISABLE, wait MCU_STATUS == DISABLED (P panthor_fw_stop); AS0 TRANSCFG = UNMAPPED + UPDATE; L2_PWROFF; coherency restored.
 * Not done (P does them, not needed to see the firmware answer): GPU reset, IRQ enable/clear, CSG/CS setup, trace buffers, CONFIG entries,
 * protected mode, perf counters, devfreq.
 * Writes: registers only through w32 -> gpu_fw_w32_allowed (exact address/value pairs below); RAM only inside the scratch (plain stores
 * through ram32, bounds-checked against the scratch).
 */
#include <stdint.h>
#include "console.h"
#include "ramlog.h"
#include "gpuprobe.h"
#include "gpul2.h"
#include "gpufw.h"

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

#define AS_CMD_UPDATE	1u
#define MCU_AUTO	2u
#define MCU_DISABLE	0u
#define MCU_ST_DISABLED	0u
#define MCU_ST_HALT	2u
#define JOB_GLOBAL_IF	(1u << 31)
#define COH_NONE	31u
#define RAW_RESET_DONE	0x100u
#define POLLS		4000000u

int gpu_fw_w32_allowed(uintptr_t pa, uint32_t v, uintptr_t scratch)
{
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
	return 0;
}

__attribute__((noinline)) static int w32(uintptr_t pa, uint32_t v, uintptr_t scratch)
{
	if (!gpu_fw_w32_allowed(pa, v, scratch))
		return -2;
	return try_write32(pa, v) ? 0 : -1;
}

/* RAM store inside the scratch only (4-byte aligned). */
static void ram32(uintptr_t scratch, uintptr_t pa, uint32_t v)
{
	if (pa >= scratch && pa + 4u <= scratch + FW_SCRATCH_BYTES && !(pa & 3u))
		*(volatile uint32_t *)pa = v;
}

static uint32_t ramr32(uintptr_t pa)
{
	return *(volatile const uint32_t *)pa;
}

static unsigned put_txt(char *d, unsigned cap, unsigned p, const char *s)
{
	while (*s && p + 1 < cap)
		d[p++] = *s++;
	return p;
}

static unsigned put_hex(char *d, unsigned cap, unsigned p, uint64_t v, unsigned digits)
{
	static const char hex[] = "0123456789ABCDEF";

	for (unsigned i = 0; i < digits && p + 1 < cap; i++)
		d[p++] = hex[(v >> (4 * (digits - 1 - i))) & 0xf];
	return p;
}

static void emit(char *buf, unsigned p)
{
	if (p >= RAMLOG_LINE_MAX)
		p = RAMLOG_LINE_MAX - 1;
	buf[p] = 0;
	con_str("GPU", buf);
}

static void say(const char *a, const char *b)
{
	char line[RAMLOG_LINE_MAX];
	unsigned p = put_txt(line, sizeof(line), 0, "FW ");

	p = put_txt(line, sizeof(line), p, a);
	p = put_txt(line, sizeof(line), p, b);
	emit(line, p);
}

static void say_hex(const char *a, uint64_t v)
{
	char line[RAMLOG_LINE_MAX];
	unsigned p = put_txt(line, sizeof(line), 0, "FW ");

	p = put_txt(line, sizeof(line), p, a);
	p = put_txt(line, sizeof(line), p, "=");
	p = put_hex(line, sizeof(line), p, v, v >> 32 ? 16 : 8);
	emit(line, p);
}

static void dump(const char *name, uintptr_t pa)
{
	uint32_t v;
	char line[RAMLOG_LINE_MAX];
	unsigned p = put_txt(line, sizeof(line), 0, "FW ");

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

static int is(uintptr_t pa, uint32_t want)
{
	uint32_t v;

	return try_read32(pa, &v) && v == want;
}

/* (reg & mask) == want within 1 s of CNTPCT */
static int wait_reg(uintptr_t pa, uint32_t mask, uint32_t want)
{
	uint64_t t0 = touch_ticks(), lim = counter_freq();
	uint32_t v;

	for (unsigned i = 0; i < POLLS; i++) {
		if (try_read32(pa, &v) && (v & mask) == want)
			return 1;
		if (touch_ticks() - t0 > lim)
			return 0;
	}
	return 0;
}

/* (RAM word & mask) == want within 1 s */
static int wait_ram(uintptr_t pa, uint32_t mask, uint32_t want)
{
	uint64_t t0 = touch_ticks(), lim = counter_freq();

	for (unsigned i = 0; i < POLLS; i++) {
		if ((ramr32(pa) & mask) == want)
			return 1;
		if (touch_ticks() - t0 > lim)
			return 0;
	}
	return 0;
}

static const char *precheck(uint32_t *coh)
{
	uint32_t top = 0, emb = 0, mt = 0, mc = 0, ms = 0;
	int top_ok = try_read32(GPU_PMU_G3D_STAT, &top);
	int emb_ok = try_read32(GPU_PMU_EMB_STAT, &emb);
	int mux_ok = 0;
	enum gpu_gate g;

	if (!counter_freq())
		return "no-timer";
	if (top_ok && (top & 1u)) {
		int a = try_read32(GPU_CMU_G3D + 0x620u, &mt);
		int b = try_read32(GPU_CMU_G3D + 0x600u, &mc);
		int c = try_read32(GPU_CMU_G3D + 0x610u, &ms);

		mux_ok = a && b && c;
	}
	g = gpu_gate(top_ok, top, emb_ok, emb, mux_ok, mt, mc, ms);
	if (g != GPU_GATE_OPEN)
		return gpu_gate_name(g);
	if (!is(R(0), GPU_ID_EXPECT))
		return "id-mismatch";
	if (!is(G_L2_PRESENT, GPU_L2_PRESENT))
		return "l2-present-mismatch";
	if (!is(G_L2_READY, 0) || !is(G_L2_TRANS, 0) || !is(G_SH_READY, 0) || !is(G_SH_TRANS, 0) || !is(G_TI_READY, 0))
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
static const char *build(uintptr_t sc, const uint8_t *b, const struct fw_img *im)
{
	uintptr_t l0 = sc, l1 = sc + FW_PG, l2 = sc + 2u * FW_PG, data = sc + FW_TBL_PAGES * FW_PG;
	unsigned nl3 = 0;

	for (uintptr_t a = sc; a < sc + FW_SCRATCH_BYTES; a += 4u)	/* .gpufw is NOLOAD and not zeroed by start.S */
		ram32(sc, a, 0);
	ram32(sc, l0, (uint32_t)l1 | (uint32_t)PTE_VALID_TABLE);
	ram32(sc, l0 + 4u, (uint32_t)((uint64_t)l1 >> 32));
	ram32(sc, l1, (uint32_t)l2 | (uint32_t)PTE_VALID_TABLE);
	ram32(sc, l1 + 4u, (uint32_t)((uint64_t)l2 >> 32));
	for (unsigned k = 0; k < im->n; k++) {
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
			uintptr_t l2e = l2 + 8u * (va >> 21), l3;
			uint64_t pte = fw_pte(s->flags, (uint64_t)(dst + (va - s->va0)));

			if (!(ramr32(l2e) & 1u)) {
				if (nl3 >= FW_TBL_PAGES - 3u)
					return "too many L3 tables";
				l3 = sc + (3u + nl3++) * FW_PG;
				ram32(sc, l2e, (uint32_t)l3 | (uint32_t)PTE_VALID_TABLE);
				ram32(sc, l2e + 4u, (uint32_t)((uint64_t)l3 >> 32));
			}
			l3 = (uintptr_t)(ramr32(l2e) & ~0xFFFu) | ((uintptr_t)ramr32(l2e + 4u) << 32);
			ram32(sc, l3 + 8u * ((va >> 12) & 511u), (uint32_t)pte);
			ram32(sc, l3 + 8u * ((va >> 12) & 511u) + 4u, (uint32_t)(pte >> 32));
		}
	}
	gpu_fw_cache_clean(sc, FW_SCRATCH_BYTES);
	return 0;
}

static void report_glb(uintptr_t ctl)
{
	say_hex("glb version", ramr32(ctl + GLB_CTL_VERSION));
	say_hex("glb features", ramr32(ctl + GLB_CTL_FEATURES));
	say_hex("glb input_va", ramr32(ctl + GLB_CTL_INPUT_VA));
	say_hex("glb output_va", ramr32(ctl + GLB_CTL_OUTPUT_VA));
	say_hex("glb group_num", ramr32(ctl + GLB_CTL_GROUP_NUM));
	say_hex("glb group_stride", ramr32(ctl + GLB_CTL_GROUP_STRIDE));
}

/* CSG control blocks at 0x1000 + i * group_stride of the shared section (P panthor_fw.c:215, :891-998; struct panthor_fw_csg_control_iface
 * features, input_va, output_va, suspend_size, protm_suspend_size, stream_num, stream_stride). RAM reads, bounded by the section size. */
static void report_csg(uintptr_t ctl, uint32_t sec_bytes)
{
	uint32_t n = ramr32(ctl + GLB_CTL_GROUP_NUM), stride = ramr32(ctl + GLB_CTL_GROUP_STRIDE);

	if (n > 31u)
		n = 31u;
	for (uint32_t i = 0; i < n; i++) {
		uint64_t o = 0x1000u + (uint64_t)i * stride;
		char line[RAMLOG_LINE_MAX];
		unsigned p;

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

int gpu_fw_run(void)
{
	uintptr_t sc = gpu_fw_scratch();
	uint32_t len = 0, coh = 0;
	const uint8_t *b = gpu_fw_blob(&len);
	struct fw_img im;
	const char *why;
	const char *res_boot = "no", *res_ping = "not-tried", *res_stop = "ok";
	uintptr_t sh, ctl, in = 0, out = 0;
	uint32_t ver = 0, sh_mask = 0;
	int coh_set = 0, ok = 0, have_state = 0;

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
	ctl = sh;	/* the global control interface sits at the start of the shared section (P :1014-1016) */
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
	/* kbase order (kbase_mmu_hw_configure hw_direct.c:348-350): TRANSCFG, TRANSTAB, MEMATTR, then UPDATE */
	if (w32(A_TC_LO, FW_TRANSCFG_ON, sc) || w32(A_TC_HI, 0, sc) ||
	    w32(A_TT_LO, (uint32_t)(uint64_t)sc, sc) || w32(A_TT_HI, (uint32_t)((uint64_t)sc >> 32), sc) ||
	    w32(A_MA_LO, FW_MEMATTR_LO, sc) || w32(A_MA_HI, FW_MEMATTR_HI, sc) || w32(A_CMD, AS_CMD_UPDATE, sc) ||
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
	if (ver != 0 && fw_iface_ok(ramr32(ctl + GLB_CTL_INPUT_VA), GLB_IN_BYTES, im.s[im.shared].va0, im.s[im.shared].va1) &&
	    fw_iface_ok(ramr32(ctl + GLB_CTL_OUTPUT_VA), GLB_OUT_BYTES, im.s[im.shared].va0, im.s[im.shared].va1)) {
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
		ram32(sc, in + GLB_IN_ACK_IRQ_MASK, GLB_CFG_ALLOC_EN | GLB_PING | GLB_CFG_PROGRESS | GLB_CFG_POWEROFF | GLB_IDLE_EN | GLB_IDLE |
						     (have_state ? GLB_STATE_MASK : 0u));
		req = ramr32(in + GLB_IN_REQ);
		ack = ramr32(out + GLB_OUT_ACK);
		req = (req & ~(GLB_IDLE_EN | GLB_COUNTER_EN)) | GLB_IDLE_EN | GLB_COUNTER_EN;
		req = fw_toggle(req, ack, GLB_CFG_ALLOC_EN | GLB_CFG_POWEROFF | GLB_CFG_PROGRESS);
		ram32(sc, in + GLB_IN_REQ, req);
		(void)w32(G_DOORBELL0, 1u, sc);
		say(wait_ram(out + GLB_OUT_ACK, GLB_CFG_ALLOC_EN | GLB_CFG_POWEROFF | GLB_CFG_PROGRESS,
			     req & (GLB_CFG_ALLOC_EN | GLB_CFG_POWEROFF | GLB_CFG_PROGRESS)) ? "cfg acked" : "cfg NOT acked", "");
		/* PING (P :1459-1481) */
		req = fw_toggle(ramr32(in + GLB_IN_REQ), ramr32(out + GLB_OUT_ACK), GLB_PING);
		ram32(sc, in + GLB_IN_REQ, req);
		(void)w32(G_DOORBELL0, 1u, sc);
		res_ping = wait_ram(out + GLB_OUT_ACK, GLB_PING, req & GLB_PING) ? "acked" : "timeout";
		say_hex("glb req", ramr32(in + GLB_IN_REQ));
		say_hex("glb ack", ramr32(out + GLB_OUT_ACK));
		ok = res_ping[0] == 'a';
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
		unsigned p = put_txt(line, sizeof(line), 0, "FW SUMMARY boot=");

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

int gpu_fw_w32_allowed(uintptr_t pa, uint32_t v, uintptr_t scratch)
{
	(void)pa;
	(void)v;
	(void)scratch;
	return 0;
}

int gpu_fw_run(void)
{
	con_str("GPU", "FW refused: not a gs201 build");
	return 1;
}

#endif
