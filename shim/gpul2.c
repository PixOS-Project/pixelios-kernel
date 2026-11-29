/*
 * gpul2.c - opt-in Mali-G710 L2 power cycle on gs201 (see gpul2.h). Freestanding, no static state.
 * HARDWARE WRITER: stays on a local wip branch until an independent review (AGENTS.md rule 8).
 *
 * Sequence = Linux v7.3 panthor (drivers/gpu/drm/panthor, commit c03c1a14) [read from source]:
 *  ON   panthor_gpu_l2_power_on (panthor_gpu.c:~300-318): COHERENCY_PROTOCOL = selected_coherency
 *       (panthor_gpu_coherency_set :60-64; NONE = 31 unless the DT node is dma-coherent :466-477;
 *       the cheetah mali node has no dma-coherent, kernel-devicetree.dts l. 8716-8746), L2 config
 *       only for an ASN hash (soc data, not used here), then panthor_gpu_block_power_on
 *       (:253-283): wait the PWRTRANS bit clear, write L2_PWRON = 1 (l2 mask 1, :317), wait
 *       L2_READY, 20 ms timeout.
 *  OFF  panthor_gpu_l2_power_off (:287) -> panthor_gpu_block_power_off (:209-): wait PWRTRANS
 *       clear, L2_PWROFF = l2_present, wait READY clear.
 * Registers (panthor_gpu_regs.h): GPU_ID 0x0, GPU_IRQ_RAWSTAT 0x20, GPU_STATUS 0x34,
 * GPU_FAULT_STATUS 0x3C, SHADER/TILER/L2_PRESENT 0x100/0x110/0x120, SHADER/TILER/L2_READY
 * 0x140/0x150/0x160, L2_PWRON 0x1A0, L2_PWROFF 0x1E0, SHADER/L2_PWRTRANS 0x200/0x220,
 * COHERENCY_FEATURES/PROTOCOL 0x300/0x304; MCU_STATUS 0x704 (panthor_fw_regs.h:7-18). The 64-bit
 * registers are written LO only (L2 mask 1, HI words required 0), as gpupower.c on gs101.
 *
 * Differences from panthor, on purpose: no GPU reset, no IRQ clear/mask (we poll; GPU_IRQ_RAWSTAT
 * keeps POWER_CHANGED afterwards), timeout 1 s of CNTPCT instead of 20 ms (a slow first power-up is
 * reported, not treated as a fault). COHERENCY_PROTOCOL is written only when it is not already
 * NONE, and put back at the end.
 * Writes: only through w32 -> gpu_l2_w32_allowed (three LO words), never retried. No GPU_CMD, MMU,
 * MCU, doorbell, PMU, CMU, SMC or ACPM write.
 */
#include <stdint.h>
#include "console.h"
#include "ramlog.h"
#include "gpuprobe.h"
#include "gpul2.h"

#if SOC_GS201 && defined(GPU_MALI)

#define L2_ID		(GPU_MALI + 0x000u)
#define L2_RAWSTAT	(GPU_MALI + 0x020u)
#define L2_STATUS	(GPU_MALI + 0x034u)
#define L2_FAULT	(GPU_MALI + 0x03Cu)
#define L2_SH_PRESENT	(GPU_MALI + 0x100u)
#define L2_L2_PRESENT	(GPU_MALI + 0x120u)
#define L2_L2_PRES_HI	(GPU_MALI + 0x124u)
#define L2_SH_READY	(GPU_MALI + 0x140u)
#define L2_TI_READY	(GPU_MALI + 0x150u)
#define L2_L2_READY	(GPU_MALI + 0x160u)
#define L2_L2_RDY_HI	(GPU_MALI + 0x164u)
#define L2_PWRON	(GPU_MALI + 0x1A0u)
#define L2_PWROFF	(GPU_MALI + 0x1E0u)
#define L2_SH_TRANS	(GPU_MALI + 0x200u)
#define L2_L2_TRANS	(GPU_MALI + 0x220u)
#define L2_L2_TR_HI	(GPU_MALI + 0x224u)
#define L2_COH_FEAT	(GPU_MALI + 0x300u)
#define L2_COH_PROT	(GPU_MALI + 0x304u)
#define L2_MCU_STATUS	(GPU_MALI + 0x704u)

#define COH_ACE_LITE	0u
#define COH_NONE	31u
/* GPU_IRQ_RESET_COMPLETED, panthor_gpu_regs.h; observed 0x100 after ABL */
#define RAW_RESET_DONE	0x100u
#define L2_WAIT_S	1u
#define L2_POLLS	2000000u

int32_t gpu_l2_w32_allowed(uintptr_t pa, uint32_t v)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	if (pa == L2_PWRON || pa == L2_PWROFF)
		return v == GPU_L2_PRESENT;
	if (pa == L2_COH_PROT)
		return v == COH_NONE || v == COH_ACE_LITE;
	return 0;
}

/* noinline keeps the one try_write32 call site inside this symbol. */
__attribute__((noinline)) static int32_t w32(uintptr_t pa, uint32_t v)
{
	if (!gpu_l2_w32_allowed(pa, v))
		return -2;
	return try_write32(pa, v) ? 0 : -1;
}

static uint32_t put_txt(char *dst, uint32_t cap, uint32_t pos, const char *s)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	while (*s && pos + 1 < cap)
		dst[pos++] = *s++;
	return pos;
}

static uint32_t put_hex(char *dst, uint32_t cap, uint32_t pos, uint64_t v, uint32_t digits)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	static const char hex[] = "0123456789ABCDEF";

	for (uint32_t i = 0; i < digits && pos + 1 < cap; i++)
		dst[pos++] = hex[(v >> (4 * (digits - 1 - i))) & 0xf];
	return pos;
}

static void emit(char *buf, uint32_t pos)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	if (pos >= RAMLOG_LINE_MAX)
		pos = RAMLOG_LINE_MAX - 1;
	buf[pos] = 0;
	con_str("GPU", buf);
}

static void say(const char *a, const char *b)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	char line[RAMLOG_LINE_MAX];
	uint32_t p = put_txt(line, sizeof(line), 0, "L2 ");

	p = put_txt(line, sizeof(line), p, a);
	p = put_txt(line, sizeof(line), p, b);
	emit(line, p);
}

static void dump(const char *pre, const char *name, uintptr_t pa)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	char line[RAMLOG_LINE_MAX];
	uint32_t v;
	int32_t ok = try_read32(pa, &v);
	uint32_t p = put_txt(line, sizeof(line), 0, "L2 ");

	p = put_txt(line, sizeof(line), p, pre);
	p = put_txt(line, sizeof(line), p, name);
	p = put_txt(line, sizeof(line), p, " pa=");
	p = put_hex(line, sizeof(line), p, pa, 9);
	if (ok) {
		p = put_txt(line, sizeof(line), p, " v=");
		p = put_hex(line, sizeof(line), p, v, 8);
	} else {
		p = put_txt(line, sizeof(line), p, " unreadable");
	}
	emit(line, p);
}

static void dump_all(const char *pre)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	dump(pre, "L2_READY", L2_L2_READY);
	dump(pre, "L2_PWRTRANS", L2_L2_TRANS);
	dump(pre, "SHADER_READY", L2_SH_READY);
	dump(pre, "TILER_READY", L2_TI_READY);
	dump(pre, "SHADER_PWRTRANS", L2_SH_TRANS);
	dump(pre, "GPU_IRQ_RAWSTAT", L2_RAWSTAT);
	dump(pre, "GPU_STATUS", L2_STATUS);
	dump(pre, "GPU_FAULTSTATUS", L2_FAULT);
	dump(pre, "COHERENCY_PROTOCOL", L2_COH_PROT);
	dump(pre, "MCU_STATUS", L2_MCU_STATUS);
}

/* an unreadable word or any other value than want fails */
static int32_t is(uintptr_t pa, uint32_t want)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint32_t v;

	return try_read32(pa, &v) && v == want;
}

/* L2_READY == want and no L2 transition pending, within L2_WAIT_S of CNTPCT; *ticks = elapsed */
static int32_t wait_l2(uint32_t want, uint64_t *ticks)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint64_t t0 = touch_ticks(), lim = counter_freq() * L2_WAIT_S;

	for (uint32_t i = 0; i < L2_POLLS; i++) {
		*ticks = touch_ticks() - t0;
		if (is(L2_L2_READY, want) && is(L2_L2_TRANS, 0))
			return 1;
		if (*ticks > lim)
			return 0;
	}
	return 0;
}

static int32_t wait_trans_clear(void)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint64_t t0 = touch_ticks(), lim = counter_freq() * L2_WAIT_S;

	for (uint32_t i = 0; i < L2_POLLS; i++) {
		if (is(L2_L2_TRANS, 0))
			return 1;
		if (touch_ticks() - t0 > lim)
			return 0;
	}
	return 0;
}

/* Read-only. NULL = every precondition holds (the observed post-ABL state),
	else the reason; *coh = COHERENCY_PROTOCOL. */
static const char *precheck(uint32_t *coh)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint32_t top = 0, emb = 0, mt = 0, mc = 0, ms = 0, sh = 0;
	int32_t top_ok = try_read32(GPU_PMU_G3D_STAT, &top);
	int32_t emb_ok = try_read32(GPU_PMU_EMB_STAT, &emb);
	int32_t mux_ok = 0;
	enum gpu_gate g;

	if (!counter_freq())
		return "no-timer";
	if (top_ok && (top & 1u)) {	/* CMU_G3D is inside the top domain (as gpu_probe) */
		int32_t a = try_read32(GPU_CMU_G3D + 0x620u, &mt);
		int32_t b = try_read32(GPU_CMU_G3D + 0x600u, &mc);
		int32_t c = try_read32(GPU_CMU_G3D + 0x610u, &ms);

		mux_ok = a && b && c;
	}
	g = gpu_gate(top_ok, top, emb_ok, emb, mux_ok, mt, mc, ms);
	if (g != GPU_GATE_OPEN)
		return gpu_gate_name(g);
	if (!is(L2_ID, GPU_ID_EXPECT))
		return "id-mismatch";
	if (!is(L2_L2_PRESENT, GPU_L2_PRESENT) || !is(L2_L2_PRES_HI, 0))
		return "l2-present-mismatch";
	if (!try_read32(L2_SH_PRESENT, &sh) || sh == 0)
		return "shader-present-unreadable";
	if (!is(L2_L2_READY, 0) || !is(L2_L2_RDY_HI, 0) || !is(L2_L2_TRANS, 0) || !is(L2_L2_TR_HI, 0))
		return "l2-not-off";
	if (!is(L2_SH_READY, 0) || !is(L2_SH_TRANS, 0) || !is(L2_TI_READY, 0))
		return "cores-not-off";
	if (!is(L2_STATUS, 0))
		return "gpu-status-nonzero";
	if (!is(L2_FAULT, 0))
		return "gpu-fault";
	if (!is(L2_RAWSTAT, RAW_RESET_DONE))
		return "rawstat-unexpected";
	if (!is(L2_MCU_STATUS, 0))
		return "mcu-not-disabled";
	if (!try_read32(L2_COH_PROT, coh) || (*coh != COH_NONE && *coh != COH_ACE_LITE))
		return "coherency-unexpected";
	return 0;
}

static void summary(const char *on, const char *off, uint64_t up, uint64_t down)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	char line[RAMLOG_LINE_MAX];
	uint32_t p = put_txt(line, sizeof(line), 0, "L2 SUMMARY on=");

	p = put_txt(line, sizeof(line), p, on);
	p = put_txt(line, sizeof(line), p, " off=");
	p = put_txt(line, sizeof(line), p, off);
	p = put_txt(line, sizeof(line), p, " up_ticks=");
	p = put_hex(line, sizeof(line), p, up, 8);
	p = put_txt(line, sizeof(line), p, " down_ticks=");
	p = put_hex(line, sizeof(line), p, down, 8);
	p = put_txt(line, sizeof(line), p, " freq=");
	p = put_hex(line, sizeof(line), p, counter_freq(), 8);
	emit(line, p);
}

int32_t gpu_l2_cycle(void)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	uint32_t coh = 0, rdy = 0;
	uint64_t up = 0, down = 0;
	const char *why = precheck(&coh);
	const char *on = "timeout", *off = "skipped";
	int32_t coh_set = 0;

	if (why) {
		say("refused: ", why);
		say("no write was made", "");
		return 1;
	}
	dump_all("PRE_");
	if (coh != COH_NONE) {
		if (w32(L2_COH_PROT, COH_NONE)) {
			say("refused: ", "coherency write failed");
			return 1;
		}
		coh_set = 1;
	}
	/* ON (panthor_gpu_block_power_on): the transition bit was checked clear by precheck */
	if (w32(L2_PWRON, GPU_L2_PRESENT) == 0 && wait_l2(GPU_L2_PRESENT, &up))
		on = "ok";
	dump_all("UP_");
/* OFF, always (panthor_gpu_block_power_off): drain the transition, write only from
 * READY == present, never from a partial state */

	if (!wait_trans_clear()) {
		off = "timeout";
	} else if (!try_read32(L2_L2_READY, &rdy)) {
		off = "refused";
	} else if (rdy == GPU_L2_PRESENT) {
		off = (w32(L2_PWROFF, GPU_L2_PRESENT) == 0 && wait_l2(0, &down)) ? "ok" : "timeout";
	} else if (rdy != 0) {
		off = "refused";
	}
	if (coh_set)
		(void)w32(L2_COH_PROT, coh);
	dump_all("POST_");
	summary(on, off, up, down);
	return (on[0] == 'o' && (off[0] == 'o' || off[0] == 's')) ? 0 : 1;
}

#else	/* not gs201: no writer exists */

int32_t gpu_l2_w32_allowed(uintptr_t pa, uint32_t v)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	(void)pa;
	(void)v;
	return 0;
}

int32_t gpu_l2_cycle(void)
{
	/* style-allow: assert audited object, no shim_assert_fail in its symbols */
	con_str("GPU", "L2 refused: not a gs201 build");
	return 1;
}

#endif
