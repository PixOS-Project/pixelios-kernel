#pragma once
#include <stdint.h>

/*
 * gpucs.h - stage (d0) of device/google/cheetah/docs/GPU-G710-2026-11-21.md: one command stream group (CSG 0) with one command stream (CS 0)
 * in its own GPU address space (AS1) runs an 8-instruction program that stores one constant (build.sh --gpu-cs, gs201, with --gpu-fw).
 * Pure layout + encodings (host-tested by gpufw_host_test.c).
 *
 * Sources [read from source]:
 *  P  = Linux v7.3 panthor (c03c1a14): panthor_fw.h:15-192 (user io pages, CS control/input/output, CSG input/output), panthor_fw.c:215-216
 *       (CSG at shared + 0x1000 + i*group_stride, CS control at CSG control + 0x40 + j*stream_stride), panthor_sched.c:1185-1211 (cs_slot_prog),
 *       :1439-1471 (csg_slot_prog), :2365-2395 (start order), :1451-1457 of panthor_fw.c (CSG doorbells via GLB doorbell_req), :3223-3270 (job words).
 *  X  = Mesa 26.3.1 src/panfrost/genxml/v10.xml: opcodes :535-575, MOVE48 :593-597, MOVE32 :599-603, WAIT :605-609, STORE_MULTIPLE :703-709,
 *       FLUSH_CACHE2 :757-765, flush modes :515-524.
 */

/* layout of the CS region (after the firmware scratch), offsets */
#define CS_AS1_L0	0x00000u
#define CS_AS1_L1	0x01000u
#define CS_AS1_L2	0x02000u
#define CS_AS1_L3	0x03000u
#define CS_RING		0x04000u
#define CS_TARGET	0x05000u
#define CS_IO_IN	0x06000u
#define CS_IO_OUT	0x07000u
#define CS_SUSP		0x08000u	/* up to 0x8000 */
#define CS_PROTM	0x10000u	/* up to 0x10000 */
#define CS_BYTES	0x20000u
#define CS_SUSP_MAX	0x8000u
#define CS_PROTM_MAX	0x10000u

/* GPU VAs: AS1 (the group's space) and AS0 (MCU) */
#define CS_VA_TARGET	0x00100000u
#define CS_VA_RING	0x00101000u
#define CS_RING_BYTES	0x1000u
#define CS_MCU_IO	0x05000000u	/* panthor puts kernel BOs above the shared region (panthor_fw.c:1519-1522); our choice of VA */
#define CS_MCU_SUSP	0x05010000u
#define CS_MCU_PROTM	0x05020000u

/* interface offsets (P panthor_fw.h) */
#define CSG_CTL_FEATURES	0x00u
#define CSG_CTL_INPUT_VA	0x04u
#define CSG_CTL_OUTPUT_VA	0x08u
#define CSG_CTL_SUSPEND		0x0Cu
#define CSG_CTL_PROTM		0x10u
#define CSG_CTL_STREAM_NUM	0x14u
#define CSG_CTL_STREAM_STRIDE	0x18u
#define CS_CTL_FEATURES		0x00u
#define CS_CTL_INPUT_VA		0x04u
#define CS_CTL_OUTPUT_VA	0x08u
#define CSG_IN_REQ		0x00u
#define CSG_IN_ACK_IRQ_MASK	0x04u
#define CSG_IN_DOORBELL_REQ	0x08u
#define CSG_IN_ALLOW_COMPUTE	0x20u
#define CSG_IN_ALLOW_FRAGMENT	0x28u
#define CSG_IN_ALLOW_OTHER	0x30u
#define CSG_IN_ENDPOINT_REQ	0x34u
#define CSG_IN_SUSPEND_BUF	0x40u
#define CSG_IN_PROTM_BUF	0x48u
#define CSG_IN_CONFIG		0x50u
#define CSG_IN_BYTES		0x58u
#define CSG_OUT_ACK		0x00u
#define CSG_OUT_DOORBELL_ACK	0x08u
#define CSG_OUT_STATUS_STATE	0x18u
#define CSG_OUT_BYTES		0x20u
#define CS_IN_REQ		0x00u
#define CS_IN_CONFIG		0x04u
#define CS_IN_ACK_IRQ_MASK	0x0Cu
#define CS_IN_RING_BASE		0x10u
#define CS_IN_RING_SIZE		0x18u
#define CS_IN_RING_INPUT	0x30u
#define CS_IN_RING_OUTPUT	0x38u
#define CS_IN_BYTES		0x40u
#define CS_OUT_ACK		0x00u
#define CS_OUT_CMD_PTR		0x40u
#define CS_OUT_WAIT		0x48u
#define CS_OUT_SCOREBOARDS	0x5Cu
#define CS_OUT_BLOCKED		0x60u
#define CS_OUT_FAULT		0x80u
#define CS_OUT_FATAL		0x84u
#define CS_OUT_FAULT_INFO	0x88u
#define CS_OUT_FATAL_INFO	0x90u
#define CS_OUT_BYTES		0x98u
#define GLB_IN_DOORBELL_REQ	0x08u
#define GLB_OUT_DOORBELL_ACK	0x08u

#define CSG_STATE_MASK		7u
#define CSG_STATE_TERMINATE	0u
#define CSG_STATE_START		1u
#define CSG_EP_CONFIG		(1u << 4)
#define CS_STATE_MASK		7u
#define CS_STATE_START		1u
#define CS_IDLE_SYNC_WAIT	(1u << 8)
#define CS_IDLE_EMPTY		(1u << 10)
#define CS_FATAL_BIT		(1u << 30)
#define CS_FAULT_BIT		(1u << 31)
/* endpoint_req (P panthor_fw.h:165-172): compute cores 7:0, fragment 15:8, tiler 19:16, priority 31:28 (Mesa passes all cores, 1 tiler, prio 0xF) */
static inline uint32_t cs_ep_req(unsigned cores)
{
	return (cores & 0xFFu) | ((cores & 0xFFu) << 8) | (1u << 16) | (0xFu << 28);
}

/* CS instructions (X): one 64-bit word, opcode 63:56 */
static inline uint64_t cs_move48(unsigned rd, uint64_t imm) { return (1ull << 56) | ((uint64_t)(rd & 0xFFu) << 48) | (imm & 0xFFFFFFFFFFFFull); }
static inline uint64_t cs_move32(unsigned rd, uint32_t imm) { return (2ull << 56) | ((uint64_t)(rd & 0xFFu) << 48) | imm; }
static inline uint64_t cs_wait(uint32_t mask) { return (3ull << 56) | ((uint64_t)(mask & 0xFFFFu) << 16); }
static inline uint64_t cs_store_multiple(unsigned base, unsigned addr, uint32_t mask, int16_t off)
{
	return (21ull << 56) | ((uint64_t)(base & 0xFFu) << 48) | ((uint64_t)(addr & 0xFFu) << 40) | ((uint64_t)(mask & 0xFFFFu) << 16) | (uint16_t)off;
}
/* L2 / LSC: 0 none, 1 clean, 3 clean+invalidate; other: 0 none, 2 invalidate */
static inline uint64_t cs_flush_cache2(unsigned l2, unsigned lsc, unsigned other, uint32_t wait, unsigned flush_id_reg, unsigned signal)
{
	return (36ull << 56) | ((uint64_t)(signal & 0xFu) << 48) | ((uint64_t)(flush_id_reg & 0xFFu) << 40) | ((uint64_t)(wait & 0xFFFFu) << 16) |
	       ((other & 0xFu) << 8) | ((lsc & 0xFu) << 4) | (l2 & 0xFu);
}
static inline uint64_t cs_error_barrier(void) { return 47ull << 56; }

#define CS_MAGIC	0x50495845u	/* "EXIP" */
#define CS_PROG_WORDS	8u
/* the program: store CS_MAGIC to CS_VA_TARGET, flush, end (P :3223-3270 / Mesa pan_csf.c end-of-batch flush) */
static inline void cs_program(uint64_t w[CS_PROG_WORDS])
{
	w[0] = cs_move48(0, CS_VA_TARGET);
	w[1] = cs_move32(2, CS_MAGIC);
	w[2] = cs_store_multiple(2, 0, 1, 0);
	w[3] = cs_wait(0xFF);
	w[4] = cs_move32(3, 0);
	w[5] = cs_flush_cache2(1, 1, 2, 0, 3, 0);
	w[6] = cs_wait(0xFF);
	w[7] = cs_error_barrier();
}
