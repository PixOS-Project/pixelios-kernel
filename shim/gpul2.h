#pragma once
#include <stdint.h>

/*
 * gpul2.h - opt-in Mali-G710 (gs201, cheetah) L2-cache power cycle, stage (b) of
 * device/google/cheetah/docs/GPU-G710-2026-11-21.md. Linked only with build.sh --gpu-l2 (gs201; implies --gpu-probe).
 *
 * gpu_l2_cycle(): refuse with ZERO writes unless the GPU is exactly in the state ABL left on the observed run (gate open,
 * GPU_ID / L2_PRESENT == soc.json, L2 and shaders off, nothing in transition, GPU idle, no fault, RAWSTAT == RESET_COMPLETED,
 * MCU disabled, COHERENCY_PROTOCOL NONE or ACE-Lite); then (only if not already NONE) COHERENCY_PROTOCOL = NONE, L2_PWRON = 1,
 * wait L2_READY == 1, report, and ALWAYS L2_PWROFF = 1 + wait, then restore COHERENCY_PROTOCOL. Returns 0 when on and off both
 * succeeded, 1 otherwise (including a refusal).
 * Output: `GPU L2 refused: <reason>`, `GPU L2 <PRE_|UP_|POST_><reg> pa=.. v=..`, `GPU L2 SUMMARY on=<ok|timeout> off=<ok|timeout|skipped|refused>
 * up_ticks=.. down_ticks=.. freq=..`.
 */
int gpu_l2_cycle(void);

/* Pure allowlist (host-tested): 1 if gpul2.c may write v to pa. Exactly three LO words: L2_PWRON = 1, L2_PWROFF = 1,
 * COHERENCY_PROTOCOL in {0 (ACE-Lite), 31 (NONE)}. */
int gpu_l2_w32_allowed(uintptr_t pa, uint32_t v);

/* Fault-guarded 32-bit MMIO accessors (shim.c). try_write32 is called ONLY from w32 in gpul2.c. */
int try_read32(uintptr_t address, uint32_t *value);
int try_write32(uintptr_t address, uint32_t value);

uint64_t touch_ticks(void);	/* CNTPCT (shim.c) */
uint64_t counter_freq(void);	/* console.c */
