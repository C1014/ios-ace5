/*
 * memory_sm8650.c (giuliac, 2026-12-28): the SM8650's system cache (LLCC, between the processors' L3 and the memory, shared with the GPU and
 * the rest) given the slices Android's kernel gives it when it starts, and the memory's speed.
 *
 * The boot loader leaves every slice unprogrammed and inactive: the processors then get nothing of the cache. What is written is what
 * Linux writes (drivers/soc/qcom/llcc-qcom.c, read for facts: version 5.0, four banks, broadcast registers at 0x25800000; the sizes are its
 * table for this chip): the processors' (1), the SMMU's table walks' (18), the write cache's (31), each activated at once.
 *
 *   llcc=1      a look: every slice's attributes and state
 *   llcc=2      ... and those three programmed and activated; deactivated on the way back to the loader
 *   membench=8  measured, one after another in one start: votes for the memory's bandwidth (board/ddr.c) from little to the most, then
 *               the most with the slices: a load chasing through 1 to 48 MB, and copying (everything put back after it)
 */
#include <kern/clock.h>
#include <kern/processor.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>

#include "kernel.h"
#include "board.h"
#include "log.h"
#define HAKIOS_MMIO_SYNC
#include "mmio.h"

#define tell hakios_say

extern processor_t thread_bind(processor_t processor);
extern bool hakios_ddr_vote(uint32_t vote);     /* board/ddr.c: 0: back to what is left for the loader */
void hakios_sm8650_memory_init(void);
void hakios_sm8650_memory_quiesce(void);

#define LLCC_PHYS               0x25800000UL
#define LLCC_BYTES              0x80000
#define ACT_CTRL(n)             (llcc + 0x1000UL * (n))         /* [0] trigger, [2:1] 1 activate, 2 deactivate */
#define ACT_STATUS(n)           (llcc + 0x1000UL * (n) + 4)     /* [0] active, [1] inactive, [4] the last order carried out */
#define ACT_CLEAR(n)            (llcc + 0x1000UL * (n) + 8)
#define ATTR0(n)                (llcc + 0x21000 + 8UL * (n))    /* reserved ways */
#define ATTR1(n)                (llcc + 0x21004 + 8UL * (n))    /* [3] fixed size, [6:4] priority, [31:16] lines a bank */
#define ATTR2(n)                (llcc + 0x21100 + 4UL * (n))    /* bonus ways */
#define STALE_EN                (llcc + 0x21f0c)                /* a bit a slice */
#define HW_INFO                 (llcc + 0x34000)
#define STATUS0                 (llcc + 0x3400c)                /* [31:28] banks */

static vm_offset_t llcc;
static uint32_t banks;
static bool active;

static const struct slice {
	uint8_t id, priority;
	bool fixed, stale;
	uint32_t kb;
	const char *whose;
} slices[] = {
	{ 1, 1, false, true, 5120, "the processors" }, { 18, 1, true, false, 768, "the SMMU's table walks" }, { 31, 1, true, false, 512, "the write cache" },
};

static bool
order(uint32_t id, bool on)
{
	uint32_t opcode = on ? 1u << 1 : 2u << 1, status = 0;
	bool done = false;

	wr(ACT_CTRL(id), opcode | 1);
	wr(ACT_CTRL(id), opcode);
	for (int i = 0; i < 20000 && !done; i++) {
		status = rd(ACT_STATUS(id));
		done = (status & 1u << 4) != 0 && (status & (on ? 2u : 1u)) == 0;
	}
	wr(ACT_CLEAR(id), 1);
	return done;
}

static bool
map(void)
{
	if (llcc == 0) {
		llcc = ml_io_map(LLCC_PHYS, LLCC_BYTES);
		banks = llcc != 0 ? rd(STATUS0) >> 28 : 0;
	}
	return llcc != 0 && banks != 0 && banks <= 8 && rd(HW_INFO) >> 24 == 5;
}

static void
slices_on(bool on)
{
	for (unsigned i = 0; i < sizeof(slices) / sizeof(slices[0]); i++) {
		const struct slice *s = &slices[i];
		bool done;

		if (on) {
			wr(ATTR1(s->id), s->kb * 1024 / banks / 64 << 16 | (uint32_t)s->priority << 4 | (uint32_t)s->fixed << 3);
			wr(ATTR0(s->id), 0);
			wr(ATTR2(s->id), 0xffffff);
			wr(STALE_EN, (rd(STALE_EN) & ~(1u << s->id)) | (uint32_t)s->stale << s->id);
		}
		done = order(s->id, on);
		tell("llcc: slice %u (%s, %u KB) %s: %s, state %#x\n", s->id, s->whose, s->kb, on ? "activated" : "deactivated",
		    done ? "yes" : "NO", rd(ACT_STATUS(s->id)));
	}
	active = on;
}

/* ---- membench=8 ---------------------------------------------------------------------------------------- */

#define CHASE_MOST              (48u << 20)
static volatile bool bench_done;

static uint64_t
chase(vm_offset_t buffer, uint32_t *order_of, uint32_t bytes)
{
	const uint32_t lines = bytes / 64, loads = 2000000;
	uint32_t seed = 12345;
	uint64_t began, ns;
	uintptr_t at = buffer;

	for (uint32_t i = 0; i < lines; i++) {
		order_of[i] = i;
	}
	for (uint32_t i = lines - 1; i > 0; i--) {
		uint32_t j, t;

		seed = seed * 1103515245u + 12345u;
		j = (seed >> 8) % (i + 1);
		t = order_of[i]; order_of[i] = order_of[j]; order_of[j] = t;
	}
	for (uint32_t i = 0; i < lines; i++) {
		*(uintptr_t *)(buffer + 64ull * order_of[i]) = buffer + 64ull * order_of[(i + 1) % lines];
	}
	for (uint32_t i = 0; i < lines; i++) {          /* (once round, for what the caches hold) */
		at = *(volatile uintptr_t *)at;
	}
	began = mach_absolute_time();
	for (uint32_t i = 0; i < loads; i++) {
		at = *(volatile uintptr_t *)at;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
	return ns * 10 / loads;
}

static void
measure(const char *how, vm_offset_t a, uint32_t *b)
{
	static const uint32_t mb[] = { 4, 16, 48 };
	char line[160];
	int used = 0;
	uint64_t began, ns;

	for (unsigned i = 0; i < sizeof(mb) / sizeof(mb[0]); i++) {
		uint64_t tenths = chase(a, b, mb[i] << 20);

		used += snprintf(line + used, sizeof(line) - (size_t)used, " %u MB %llu.%llu,", mb[i], tenths / 10, tenths % 10);
	}
	began = mach_absolute_time();
	for (int i = 0; i < 8; i++) {
		memcpy((void *)(a + (CHASE_MOST >> 1)), (void *)a, 24u << 20);
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
	tell("membench: %s: a load takes ns:%s copying %llu MB/s (core %llu)\n", how, line, 8ull * 24 * 1000000000ull / ns,
	    (__builtin_arm_rsr64("MPIDR_EL1") >> 8) & 0xff);
}

static void
bench(__unused void *arg, __unused wait_result_t result)
{
	vm_offset_t a = 0, b = 0;

	delay_for_interval(500, NSEC_PER_MSEC);
	(void)thread_bind(cpu_to_processor(ml_get_topology_info()->num_cpus - 1));
	thread_block(THREAD_CONTINUE_NULL);
	if (map() && kmem_alloc(kernel_map, &a, CHASE_MOST, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_DIAG) == KERN_SUCCESS &&
	    kmem_alloc(kernel_map, &b, CHASE_MOST / 64 * 4, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_DIAG) == KERN_SUCCESS) {
		static const uint32_t votes[] = { 0, 1024, 2048, 4096, 5000, 6000, 7000, 8192, 10000, 12000, 14000, 0x3fff };
		char how[40];

		for (unsigned i = 0; i < sizeof(votes) / sizeof(votes[0]); i++) {
			(void)hakios_ddr_vote(votes[i]);
			delay_for_interval(20, NSEC_PER_MSEC);
			snprintf(how, sizeof(how), votes[i] != 0 ? "vote %u" : "the loader's own", votes[i]);
			measure(how, a, (uint32_t *)b);
		}
		(void)hakios_ddr_vote(0);
		slices_on(true);
		(void)hakios_ddr_vote(0x3fff);
		measure("the most, and the cache's slices", a, (uint32_t *)b);
		(void)hakios_ddr_vote(0);
		slices_on(false);
	}
	tell("membench: done\n");
	bench_done = true;
	thread_terminate(current_thread());
}

void
hakios_sm8650_memory_init(void)
{
	uint32_t level = 0, test = 0;
	thread_t thread;

	if (hakios_board() == NULL || strcmp(hakios_board()->name, "giuliac") != 0) {
		return;
	}
	PE_parse_boot_argn("membench", &test, sizeof(test));
	if (test == 8) {
		if (kernel_thread_start(bench, NULL, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
			/* (the start waits for it: a test without a system to start is over before it is) */
			for (int i = 0; i < 400 && !bench_done; i++) {
				delay_for_interval(100, NSEC_PER_MSEC);
			}
		}
		return;
	}
	PE_parse_boot_argn("llcc", &level, sizeof(level));
	if (level == 0 || !map()) {
		return;
	}
	for (uint32_t n = 0; n < 32; n++) {
		if (rd(ATTR1(n)) != 0 || (rd(ACT_STATUS(n)) & 1) != 0) {
			tell("llcc: slice %u found: attributes %#x %#x %#x, state %#x\n", n, rd(ATTR1(n)), rd(ATTR0(n)), rd(ATTR2(n)), rd(ACT_STATUS(n)));
		}
	}
	if (level >= 2) {
		slices_on(true);
	}
}

/* On the way back to the loader (interrupts off; board/cpufreq.c) */
void
hakios_sm8650_memory_quiesce(void)
{
	if (active) {
		slices_on(false);
	}
}
