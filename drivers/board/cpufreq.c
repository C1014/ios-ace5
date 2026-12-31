/*
 * The clock speed of the processor cores the kernel runs on: the feature "cpufreq-epss", on every Snapdragon since
 * the SDM845.
 *
 *   cpufreq=1      every group of cores that has a core of ours is asked for the top row of its table
 *
 * The boot loader leaves each group of cores at a modest frequency and expects the operating
 * system to ask for more. That is one register write: the hardware (EPSS on the SM8350 and every
 * chip after it, the OSM's firmware on the SDM845 to the SM8250) has a table of frequencies per
 * group and switches the clock source and the supply voltage by itself when told which row is
 * wanted. There is no reason for us ever to want less than the
 * top row, for every group that has a core of ours in it (one core, unless boot-arg cpus=N
 * says more).
 *
 * Register layouts: board/cpufreq_hw.h (Linux drivers/cpufreq/qcom-cpufreq-hw.c, both of its variants). A group
 * whose hardware is not in charge of its clock (the block's enable bit clear) is left alone, as Linux leaves it.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/board/input.h>
#include <sys/systm.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>  /* xnu-12377: the KMA flags and kmem_alloc moved to the internal header */

#include "kernel.h"
#include "board.h"
#include "cpufreq_hw.h"
#include "kconfig.h"
#include "log.h"
#include "mmio.h"
#include "time.h"
#include "doze.h"

extern void hakios_tl(const char *format, ...) __printflike(1, 2);   /* the kernel's log beside the console (input.c) */

/* (the loader's log as well: this runs early, and the kernel's own log of a run keeps only its end) */
#define tell hakios_say

/*
 * Where the block is, which layout it has and which cores each of its groups ("domains") has is the board's
 * data (board/board.h; soc.dtsi, cpufreq { }): on the two phones this was written for, three EPSS groups of
 * 0x1000 at 0x18591000 -- four small cores, three big, one biggest.
 */
#define CPUFREQ_GROUPS          HAKIOS_CPU_GROUPS

static const struct cpufreq_hw_layout *layout = &cpufreq_hw_layouts[HAKIOS_CPUFREQ_EPSS];  /* (the board's, at the start) */

/* a group's block mapped, or 0 when the hardware is not in charge of the group's clock (Linux refuses such a group too) */
static vm_offset_t
domain_map(uint32_t domain)
{
	const struct hakios_board *board = hakios_board();
	vm_offset_t base = ml_io_map(cpufreq_hw_domain(board, domain), cpufreq_hw_map_size(board));

	return (rd(base + layout->enable) & 1) ? base : 0;
}

/*
 * the top row of a group's table (it ends by repeating its last row), and its frequency; and, for the log, each row's core
 * count as one digit (CPUFREQ_HW_CORE_COUNT: rows of count 1 are the ones Linux keeps out as turbo), "4441" for four rows
 */
static uint32_t
table_top(vm_offset_t base, uint32_t *top_khz, char counts[CPUFREQ_HW_ROWS + 1])
{
	uint32_t top = 0;

	*top_khz = 0;
	counts[0] = 0;
	for (uint32_t row = 0; row < CPUFREQ_HW_ROWS; row++) {
		uint32_t entry = rd(base + cpufreq_hw_row(layout, row));
		uint32_t khz = cpufreq_hw_khz(entry);

		if (row > 0 && khz <= *top_khz) {
			break;
		}
		top = row;
		*top_khz = khz;
		counts[row] = (char)('0' + CPUFREQ_HW_CORE_COUNT(entry));
		counts[row + 1] = 0;
	}
	return top;
}

/* How fast a simple loop runs, in thousands of iterations per millisecond. */
static uint32_t
loop_speed(void)
{
	volatile uint64_t sink = 0;
	uint64_t start = mach_absolute_time(), nanos;

	for (uint32_t i = 0; i < 2000000; i++) {
		sink += i;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - start, &nanos);
	return nanos ? (uint32_t)(2000000ULL * 1000 / nanos) : 0;
}

/*
 * The group of the core with that number in its MPIDR (the device tree's "reg": the number is the second
 * field), by the board's data; -1 for a core the board's groups do not reach.
 */
static int
domain_of(uint32_t phys_id)
{
	return hakios_board_cpu_group_of((phys_id >> 8) & 0xff);
}

static void
raise_domain(uint32_t domain, uint32_t cores)
{
	uint32_t top = 0, top_khz = 0, was;
	char counts[CPUFREQ_HW_ROWS + 1];
	bool turbo = false;
	vm_offset_t base;

	base = domain_map(domain);
	if (base == 0) {
		tell("cpufreq: group %u (%u of our cores): the hardware is not in charge of its clock: left alone\n", domain, cores);
		return;
	}
	top = table_top(base, &top_khz, counts);
	was = rd(base + layout->perf_state);
	wr(base + layout->perf_state, top);
	sleep_ms(20);
	tell("cpufreq: group %u (%u of our cores): row %u -> %u of the frequency table, %u MHz\n", domain, cores, was, top,
	    top_khz / 1000);
	/* (only looked at: whether the top rows are ones Linux would leave out, which a phone's log is to tell) */
	for (unsigned i = 0; counts[i] != 0; i++) {
		turbo |= counts[i] == '0' + CPUFREQ_HW_TURBO;
	}
	tell("cpufreq: group %u: the rows' core counts %s%s\n", domain, counts, turbo ? " (1: a row Linux leaves out as turbo)" : "");
}

/*
 * The L3 cache's clock, for a look (boot-arg l3=1: raised to its top row; l3_probe=1: its table, the block's words that
 * are not 0, and a load chasing through 2 MB -- past L2, inside L3 -- before and after). Its EPSS block, the device
 * tree's epss_l3_cpu ("qcom,lahaina-epss-l3-cpu", reg 0x18590000 0x4000), sits just before the cores' groups and has
 * their layout: the table at +0x100 (300-1516 MHz here), the row wanted at +0x320 (upstream Linux's sc7280/sm8250
 * epss-l3), which the boot loader leaves at row 0. Raising it changed nothing measured: the chase 7.28 ns against 7.21
 * after, SpringBoard's turn after a tap on an icon 188-193 ms against 190-230 (logs/182753-run.log in hakios-sm7325;
 * a first look, 8.11 against 6.83, did not come again). So it is left where the boot loader put it.
 */
#define L3_EPSS                 0x18590000
#define L3_CHASE_BYTES          (2u << 20)
#define L3_CHASE_STEPS          (1u << 20)

static uint64_t
l3_chase_ns(vm_offset_t buffer)
{
	uint64_t began, t = 0;
	volatile uint64_t *at = (volatile uint64_t *)buffer;

	for (uint32_t i = 0; i < L3_CHASE_STEPS / 8; i++) {
		at = (volatile uint64_t *)(uintptr_t)*at;       /* (warm) */
	}
	began = mach_absolute_time();
	for (uint32_t i = 0; i < L3_CHASE_STEPS; i++) {
		at = (volatile uint64_t *)(uintptr_t)*at;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - began, &t);
	(void)at;
	return t * 100 / L3_CHASE_STEPS;        /* hundredths of a ns a load */
}

static void
l3_raise(void)
{
	const struct cpufreq_hw_layout *l3 = &cpufreq_hw_layouts[HAKIOS_CPUFREQ_EPSS];  /* (EPSS's, on either kind of chip) */
	uint32_t enabled = 0, probe = 0, top = 0, top_khz = 0, was, lines = L3_CHASE_BYTES / 64, seed = 12345;
	vm_offset_t base, buffer = 0;
	char line[600];
	int used = 0;

	PE_parse_boot_argn("l3", &enabled, sizeof(enabled));
	PE_parse_boot_argn("l3_probe", &probe, sizeof(probe));
	if (enabled == 0 && probe == 0) {
		return;
	}
	if (hakios_board()->cpufreq.epss != L3_EPSS + 0x1000) {
		tell("l3: not this SoC's layout (the cores' EPSS at %#x): left alone\n", hakios_board()->cpufreq.epss);
		return;
	}
	base = ml_io_map(L3_EPSS, 0x1000);
	for (uint32_t row = 0; row < CPUFREQ_HW_ROWS; row++) {
		uint32_t khz = cpufreq_hw_khz(*(volatile uint32_t *)(base + cpufreq_hw_row(l3, row)));

		if (row > 0 && khz <= top_khz) {
			break;
		}
		top = row;
		top_khz = khz;
		used += snprintf(line + used, sizeof(line) - (size_t)used, " %u:%u", row, khz / 1000);
	}
	if (probe) {
		tell("l3: frequency table (row:MHz)%s\n", line);
		used = 0;
		for (uint32_t off = 0; off < 0x400 && used < (int)sizeof(line) - 24; off += 4) {
			uint32_t w;

			if (off >= 0x100 && off < 0x300) {
				continue;
			}
			w = *(volatile uint32_t *)(base + off);
			if (w != 0) {
				used += snprintf(line + used, sizeof(line) - (size_t)used, " %x=%x", off, w);
			}
		}
		tell("l3: words not 0:%s\n", line);
		if (kmem_alloc(kernel_map, &buffer, L3_CHASE_BYTES, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_DIAG) == KERN_SUCCESS) {
			/* a random cycle through every 64-byte line: each load waits for the one before */
			static uint32_t perm[L3_CHASE_BYTES / 64];

			for (uint32_t i = 0; i < lines; i++) perm[i] = i;
			for (uint32_t i = lines - 1; i > 0; i--) {
				uint32_t j, t;

				seed = seed * 1103515245u + 12345u;
				j = (seed >> 8) % (i + 1);
				t = perm[i]; perm[i] = perm[j]; perm[j] = t;
			}
			for (uint32_t i = 0; i < lines; i++) {
				*(uint64_t *)(buffer + 64ull * perm[i]) = buffer + 64ull * perm[(i + 1) % lines];
			}
			tell("l3: a load through 2 MB: %llu/100 ns\n", l3_chase_ns(buffer));
		}
	}
	was = *(volatile uint32_t *)(base + l3->perf_state);
	if (enabled != 0) {
		*(volatile uint32_t *)(base + l3->perf_state) = top;
		delay_for_interval(20, NSEC_PER_MSEC);
		tell("l3: row %u -> %u of its frequency table, %u MHz\n", was, top, top_khz / 1000);
	}
	if (buffer != 0) {
		if (enabled != 0) {
			tell("l3: a load through 2 MB now: %llu/100 ns\n", l3_chase_ns(buffer));
		}
		kmem_free(kernel_map, buffer, L3_CHASE_BYTES);
	}
}

/*
 * The system cache (LLCC: between the cores' L3 and the memory, shared with the GPU and the rest; Linux
 * drivers/soc/qcom/llcc-qcom.c with sc7280's table, the device tree's "qcom,sc7280-llcc" at 0x9200000, 0x9280000
 * and the broadcast block at 0x9600000). Nothing here programmed it: whether the processors' slice is in use is
 * whatever the boot loader left. Boot-arg llcc=1: a look (the block's version, its banks, each slice's attributes
 * and state); llcc=2: the processors' slice (1) and the one of the SMMU's table walks (13) programmed as Linux does
 * and activated, the GPU's two (11, 12) programmed only (activating those is the GPU's own business), and a load
 * chasing through 1-6 MB before and after. The slices activated here are taken back on the way to the loader.
 * What it found here (logs/194716-run.log in hakios-sm7325): version 2.0, two banks, no slice programmed or active.
 * With the processors' slice on, the kernel's chase through 3 MB took 20.7 ns a load against 25.8 (1-2 MB and 4-6 MB
 * the same), but nothing else measured moved: SpringBoard's turn after a tap on an icon 180-190 ms against 196-197,
 * the gap before the opening animation 225-233 ms against 192-242. So it is left off, as the L3's clock is.
 */
#define LLCC_BANK0              0x09200000
#define LLCC_BCAST              0x09600000
#define LLCC_SIZE               0x58000
#define LLCC_HW_INFO            0x30000         /* (broadcast) the version: 0xMMmmpp00 */
#define LLCC_STATUS0            0x3000c         /* (a bank) [31:28] the number of banks */
#define LLCC_ACT_CTRL(n)        ((n) * 0x1000)  /* [0] trigger, [2:1] opcode: 1 activate, 2 deactivate */
#define LLCC_ACT_STATUS(n)      (4 + (n) * 0x1000)      /* [0] active, [1] inactive */
#define LLCC_ATTR0(n)           (0x21000 + 8 * (n))     /* [15:0] reserved ways, [31:16] bonus ways */
#define LLCC_ATTR1(n)           (0x21004 + 8 * (n))     /* [1:0] mode, [2] probe target, [3] fixed, [6:4] priority, [31:16] lines a bank */
#define LLCC_DIS_CAP_ALLOC      0x21f00
#define LLCC_PCB_ACT            0x21f04         /* a bit a slice: kept through a power collapse */
#define LLCC_WRSC_EN            0x21f20
#define LLCC_WRSC_CACHEABLE_EN  0x21f2c
#define LLCC_CHASE_MAX          (6u << 20)

static const struct llcc_slice {
	uint8_t id, priority, fixed, retain, activate;
	uint16_t kb;
} llcc_slices[] = {
	{ 1, 1, 0, 1, 1, 768 },         /* CPUSS: the processors */
	{ 11, 1, 1, 1, 0, 256 },        /* GPUHTW: the GPU's SMMU table walks */
	{ 12, 1, 0, 1, 0, 512 },        /* GPU */
	{ 13, 1, 1, 0, 1, 256 },        /* MMUHWT: the system SMMU's table walks */
};
static vm_offset_t llcc_bcast;
static bool llcc_activated;

static void
llcc_chain(vm_offset_t buffer, uint32_t *perm, uint32_t bytes)
{
	uint32_t lines = bytes / 64, seed = 12345;

	for (uint32_t i = 0; i < lines; i++) perm[i] = i;
	for (uint32_t i = lines - 1; i > 0; i--) {
		uint32_t j, t;

		seed = seed * 1103515245u + 12345u;
		j = (seed >> 8) % (i + 1);
		t = perm[i]; perm[i] = perm[j]; perm[j] = t;
	}
	for (uint32_t i = 0; i < lines; i++) {
		*(uint64_t *)(buffer + 64ull * perm[i]) = buffer + 64ull * perm[(i + 1) % lines];
	}
}

static void
llcc_chase_all(vm_offset_t buffer, uint32_t *perm, const char *when)
{
	static const uint32_t sizes[] = { 1u << 20, 2u << 20, 3u << 20, 4u << 20, 6u << 20 };
	char line[200];
	int used = 0;

	for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		llcc_chain(buffer, perm, sizes[i]);
		used += snprintf(line + used, sizeof(line) - (size_t)used, " %u KB %llu/100 ns,", sizes[i] >> 10,
		    l3_chase_ns(buffer));
	}
	tell("llcc: a load chasing through%s %s\n", line, when);
}

static bool
llcc_act(uint32_t id, bool activate)
{
	volatile uint32_t *ctrl = (volatile uint32_t *)(llcc_bcast + LLCC_ACT_CTRL(id));
	volatile uint32_t *status = (volatile uint32_t *)(llcc_bcast + LLCC_ACT_STATUS(id));
	uint32_t opcode = activate ? 1u << 1 : 2u << 1, waiting_for = activate ? 2u : 1u;

	*ctrl = opcode | 1;             /* the trigger up, then down (Linux: llcc_update_act_ctrl()) */
	*ctrl = opcode;
	for (int i = 0; i < 2000; i++) {        /* (reads only, no delay: this runs with interrupts off as well) */
		if ((*status & waiting_for) == 0) {
			return true;
		}
	}
	return false;
}

static void
llcc_setup(void)
{
	uint32_t mode = 0, version, banks;
	vm_offset_t bank0, buffer = 0;
	uint32_t *perm = NULL;

	PE_parse_boot_argn("llcc", &mode, sizeof(mode));
	if (mode == 0) {
		return;
	}
	/* (an SM8250's OSM is where an SM7325's EPSS is, and its slices are not these) */
	if (hakios_board()->cpufreq.epss != L3_EPSS + 0x1000 || hakios_board()->cpufreq.block != HAKIOS_CPUFREQ_EPSS) {
		tell("llcc: not this SoC (the cores' %s at %#x): left alone\n", layout->name, hakios_board()->cpufreq.epss);
		return;
	}
	llcc_bcast = ml_io_map(LLCC_BCAST, LLCC_SIZE);
	bank0 = ml_io_map(LLCC_BANK0, LLCC_SIZE);
	version = *(volatile uint32_t *)(llcc_bcast + LLCC_HW_INFO);
	banks = *(volatile uint32_t *)(bank0 + LLCC_STATUS0) >> 28;
	tell("llcc: version %#x, %u banks; kept through power collapse %#x, writes' slices %#x/%#x, no capacity %#x\n",
	    version, banks, *(volatile uint32_t *)(llcc_bcast + LLCC_PCB_ACT), *(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_EN),
	    *(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_CACHEABLE_EN), *(volatile uint32_t *)(llcc_bcast + LLCC_DIS_CAP_ALLOC));
	for (uint32_t id = 0; id < 32; id++) {
		uint32_t a0 = *(volatile uint32_t *)(llcc_bcast + LLCC_ATTR0(id)), a1 = *(volatile uint32_t *)(llcc_bcast + LLCC_ATTR1(id));
		uint32_t st = *(volatile uint32_t *)(llcc_bcast + LLCC_ACT_STATUS(id));

		if (a0 != 0 || a1 != 0 || (st & 1) != 0) {
			tell("llcc: slice %2u: %s, ways %#x+%#x, priority %u%s, %u KB\n", id, st & 1 ? "ACTIVE" : st & 2 ? "inactive" : "state 0",
			    a0 & 0xffff, a0 >> 16, (a1 >> 4) & 7, a1 & 8 ? " fixed" : "", (a1 >> 16) * 64 * (banks ? banks : 1) / 1024);
		}
	}
	if (mode != 2) {
		return;
	}
	if (version >= 0x04010000 || banks == 0 || banks > 4) {
		tell("llcc: not the block this was written for: left alone\n");
		return;
	}
	if (kmem_alloc(kernel_map, &buffer, LLCC_CHASE_MAX, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_DIAG) != KERN_SUCCESS ||
	    kmem_alloc(kernel_map, (vm_offset_t *)&perm, LLCC_CHASE_MAX / 64 * sizeof(uint32_t), KMA_KOBJECT | KMA_DATA,
	    VM_KERN_MEMORY_DIAG) != KERN_SUCCESS) {
		if (buffer != 0) {
			kmem_free(kernel_map, buffer, LLCC_CHASE_MAX);
		}
		buffer = 0;
	}
	if (buffer != 0) {
		llcc_chase_all(buffer, perm, "before");
	}
	for (unsigned i = 0; i < sizeof(llcc_slices) / sizeof(llcc_slices[0]); i++) {
		const struct llcc_slice *s = &llcc_slices[i];
		uint32_t lines = s->kb * 1024u / banks / 64, bit = 1u << s->id;

		*(volatile uint32_t *)(llcc_bcast + LLCC_ATTR1(s->id)) = (uint32_t)s->fixed << 3 | (uint32_t)s->priority << 4 | lines << 16;
		*(volatile uint32_t *)(llcc_bcast + LLCC_ATTR0(s->id)) = 0x3fu << 16;
		*(volatile uint32_t *)(llcc_bcast + LLCC_DIS_CAP_ALLOC) &= ~bit;
		*(volatile uint32_t *)(llcc_bcast + LLCC_PCB_ACT) = (*(volatile uint32_t *)(llcc_bcast + LLCC_PCB_ACT) & ~bit) |
		    (s->retain ? bit : 0);
		if (version >= 0x02000000) {
			*(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_EN) &= ~bit;
		}
		if (version >= 0x02010000) {
			*(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_CACHEABLE_EN) &= ~bit;
		}
		if (s->activate) {
			bool done = llcc_act(s->id, true);

			llcc_activated = llcc_activated || done;
			tell("llcc: slice %u (%u KB) activated: %s, state %#x\n", s->id, s->kb, done ? "yes" : "NO",
			    *(volatile uint32_t *)(llcc_bcast + LLCC_ACT_STATUS(s->id)));
		}
	}
	if (buffer != 0) {
		llcc_chase_all(buffer, perm, "after");
		kmem_free(kernel_map, buffer, LLCC_CHASE_MAX);
		kmem_free(kernel_map, (vm_offset_t)perm, LLCC_CHASE_MAX / 64 * sizeof(uint32_t));
	}
}

/* On the way back to the loader (interrupts off): the slices activated above, deactivated. */
static void
llcc_quiesce(void)
{
	if (!llcc_activated) {
		return;
	}
	llcc_activated = false;
	for (unsigned i = 0; i < sizeof(llcc_slices) / sizeof(llcc_slices[0]); i++) {
		if (llcc_slices[i].activate) {
			(void)llcc_act(llcc_slices[i].id, false);
		}
	}
	tell("llcc: the slices activated at boot deactivated for the loader\n");
}

/*
 * The small cores parked while the big ones have room (boot-arg park_small=0: not). The scheduler of this kernel
 * (Clutch, on a configuration without SMT) treats every core alike, so the window server's and SpringBoard's threads
 * landed on the Cortex-A55s as often as anywhere, some two and a half times slower than on a Cortex-A78 -- the 16.5
 * kernel made each small core the SMT sibling of a big one, which Clutch refuses ("The clutch scheduler does not
 * support CONFIG_SCHED_SMT"). Measured on the phone (rc.jobs.fps, the 0.7 s after each gesture): with the three small
 * cores, 47.8 frames a second on the home screen's pages and 19 gaps of 50 ms or more; with cpus=4, the big ones alone,
 * 51.5 and 6 (logs/110921-run.log, logs/112454-run.log). The small cores are not taken away, though: they are left out
 * of the scheduler's recommended cores (as Apple's performance controller does with cores it wants idle) while the big
 * ones have time to spare, and recommended again as soon as every big core was busy for most of PARK_MS -- a build or
 * a burst of compiles gets all seven, a gesture the four. The scheduler's own failsafe gives every core back to a
 * real-time thread that would otherwise wait.
 */
#define PARK_MS                 8               /* how often the big cores' load is looked at */
#define PARK_BUSY               85              /* % busy of the least busy big core: every big core is taken */
#define PARK_CALM               60              /* % busy of the least busy big core under which the small ones go again */
#define PARK_CALM_TIMES         8               /* ... that many looks in a row (64 ms) */
extern void sched_perfcontrol_update_recommended_cores(uint32_t recommended_cores);
extern bool ml_cpu_idle_time(int cpu_id, uint64_t *idle);    /* osfmk/arm64/machine_routines.c (patches/0002) */

static struct {
	uint32_t looks, unparked, parks;        /* since the last line in the log */
} park_stat;
static bool park_wanted;

/*
 * The speed of each group of cores by its load (boot-arg cpu_gov=0: every group at its top row all along, as
 * before). With cpufreq=1 every group was raised to its top row and kept there: idle cores too stood at the top
 * row's voltage, and the SoC ran at 81-86 C on rc.jobs.fps (its thermal lines, logs/140658-run.log), where its
 * own limits hardware held the big cores to 2131 of 2400 MHz and the prime to 2208. Now, at every look (PARK_MS),
 * each group the kernel has all of is set to the lowest row of its table that covers what its busiest core did
 * at the speed it had, with GOV_HEADROOM_PCT to spare: up at once, to the top at once from GOV_UP_BUSY, and down
 * only after GOV_DOWN_LOOKS looks wanted it, to the most any of them wanted. A group with a core the kernel has
 * not got -- the small one, whose core 0 is the loader's, serving the flash while the kernel runs -- stays at
 * its top row. Not with thermal=2, which holds the rows back itself. At the run's end every group is put back
 * at its top row (hakios_ddr_quiesce, on every way back).
 */
#define GOV_HEADROOM_PCT        125
#define GOV_UP_BUSY             90
#define GOV_DOWN_LOOKS          4
#define GOV_ROWS                40
static struct gov_group {
	vm_offset_t base;               /* 0: not governed */
	uint32_t rows, khz[GOV_ROWS], top, row, down_looks, down_most;
	uint32_t held;                  /* (cpu_cap) the row the heat allows now, at most `top` */
	uint32_t cores;                 /* the kernel's cores in it, by cpu number */
	uint64_t looks_at[GOV_ROWS];    /* (for the log: how many looks at each row) */
} gov[CPUFREQ_GROUPS];
static bool gov_on;
/*
 * (giuliac, 12-31) What the cores use, reckoned: for each look, each core's share of it busy, times what Android's own table says of a core of its
 * kind (live.dts, dynamic-power-coefficient: 238 for the five A720, 588 for the X4), times the row's speed, times the square of the row's
 * voltage (EPSS keeps it beside the speeds, 0x200, in mV; Linux's reg_volt_lut). No leakage, and none of the rest of the chip: a number to compare one
 * way of choosing speeds with another by, which neither the heat nor the plug gives (the battery charges over both).
 *
 * cpu_ab=SECONDS (tests, 0: off): the ways in ab_ways[] in turn, so many seconds each, round and round in one run: the same apps, the same
 * hands, the same warmth. What each used and how its frames came is said after every round ("ab: ...", all since the start).
 */
#define EPSS_VOLT               0x200
static const uint32_t giuliac_coefficient[CPUFREQ_GROUPS] = { 100, 238, 238, 588 };     /* (the groups in soc.dtsi's order) */
static uint32_t row_mw[CPUFREQ_GROUPS][GOV_ROWS];       /* a core busy at that row */
static uint64_t used_uj[CPUFREQ_GROUPS];                /* since the last line in the log */
static TUNABLE(uint32_t, cpu_ab, "cpu_ab", 0);
extern void hakios_fast_cores_name(uint32_t named);
static const struct ab_way {
	const char *name;
	uint32_t boost, boost_ms;       /* MHz and for how long after a touch, all groups but the prime's ... */
	uint32_t prime_boost;           /* ... and the prime's (0: by its load alone) */
	uint32_t prime_most;            /* MHz; 0: no limit of its own */
	uint32_t fast;                  /* the cores the programs' own work goes to first, as fast_cores= */
	uint32_t burst;                 /* MHz: no faster in the first burst_looks looks (8 ms) in which a core has all it can do; 0: at once */
	uint32_t burst_looks;
	uint32_t heavy;                 /* MHz: the prime's most, and the programs' work there first, while one core has nearly all it can do; 0: never */
} ab_ways[] = {
	{ "as it was", 2900, 700, 2900, 0, 0x80, 0, 0, 0 },
	{ "new", 2300, 700, 0, 2500, 0x1c, 2300, 4, 0 },
	{ "new, heavy 3200", 2300, 700, 0, 2500, 0x1c, 2300, 4, 3200 },
	{ "new, heavy 2700", 2300, 700, 0, 2500, 0x1c, 2300, 4, 2700 },
};
/*
 * (12-31) The way in force without cpu_ab. A program's work comes in bursts of a few milliseconds, each of which had the governor go to the top row at
 * once, where the voltage is the highest: 212 pJ a cycle at 2.9 GHz for an A720, 157 at 2.3, 124 at 1.8 (the X4: 493, 376, 301). So
 * cpu_burst=MHZ: a core that has all it can do gets no more than that for its first cpu_burst_ms (32), and the top after it, for what takes
 * long (a program that starts). cpu_prime=MHZ: the most for the prime core's group, which no touch raises then: for spare_cores=, what the others have no
 * room for. 0 (the default) is as before, for each.
 */
static TUNABLE(uint32_t, cpu_burst, "cpu_burst", 0);
static TUNABLE(uint32_t, cpu_burst_ms, "cpu_burst_ms", 32);
static TUNABLE(uint32_t, cpu_prime, "cpu_prime", 0);
/*
 * cpu_heavy=MHZ (0: never): there are programs whose main thread is busy all the time they are scrolled (Calendar: 98 % of a core), and on an A720 they
 * draw 78 frames a second for 104 on the X4. So once one core of the others has had HEAVY_IN % of all it can do, over some HEAVY_LOOKS looks, the
 * programs' work goes to the prime core first and that runs up to MHZ; until the busiest core has been under HEAVY_OUT % for as long, twice.
 */
static TUNABLE(uint32_t, cpu_heavy, "cpu_heavy", 0);
#define HEAVY_LOOKS             16      /* 128 ms */
#define HEAVY_IN                80
#define HEAVY_OUT               50
static uint32_t heavy_load;             /* of the busiest core, in 1/256 %, smoothed */
static uint32_t heavy_calm, heavy_times;
static bool heavy_now;
static uint32_t heavy_named;            /* the cores last named to the scheduler */

static void
heavy_look(const uint32_t *busy, const struct ab_way *way, uint32_t fast)
{
	uint32_t most = 0, named = fast;

	for (uint32_t d = 1; d < CPUFREQ_GROUPS; d++) {
		for (unsigned int i = 0; i < 32; i++) {
			if (((gov[d].cores >> i) & 1) && (d != 3 || heavy_now)) {
				most = MAX(most, busy[i]);
			}
		}
	}
	heavy_load += ((int32_t)(most * 256) - (int32_t)heavy_load) / HEAVY_LOOKS;
	if (way->heavy == 0) {
		heavy_now = false;
	} else if (!heavy_now && heavy_load >= HEAVY_IN * 256) {
		heavy_now = true;
		heavy_calm = 0;
		heavy_times++;
	} else if (heavy_now) {
		heavy_calm = heavy_load < HEAVY_OUT * 256 ? heavy_calm + 1 : 0;
		if (heavy_calm >= 2 * HEAVY_LOOKS) {
			heavy_now = false;
		}
	}
	if (heavy_now) {
		named = 0x80;
	}
	if (named != 0 && named != heavy_named) {
		heavy_named = named;
		hakios_fast_cores_name(named);
	}
}
#define AB_WAYS                 (sizeof(ab_ways) / sizeof(ab_ways[0]))
static struct ab_sum {
	uint64_t ms, uj[CPUFREQ_GROUPS], kcycles[CPUFREQ_GROUPS], touched_ms;
	uint32_t frames[5];             /* under 10, 18, 26, 35 ms after the one before, longer */
} ab_sums[AB_WAYS];
static volatile uint32_t ab_now;
bool hakios_cpu_touched(uint32_t within_ms);

/* (drivers/iokit/MiniIOMobileFramebuffer.cpp) a frame came MS after the one before it */
void hakios_frame_came(uint32_t ms);
void
hakios_frame_came(uint32_t ms)
{
	if (cpu_ab != 0 && hakios_cpu_touched(3000)) {
		ab_sums[ab_now].frames[ms < 10 ? 0 : ms < 18 ? 1 : ms < 26 ? 2 : ms < 35 ? 3 : 4]++;
	}
}

/*
 * (giuliac) cpu_cap=MHZ cpu_gov=1, without cpufreq=1: the same governor, never above MHZ, and lower as the chip warms: GOV_HELD
 * rows (some 200 MHz) for each step of thermal.c's guard (th_gtrip, th_gclear), down to GOV_HELD_LEAST. With thermal=1: thermal=2
 * would write the same registers.
 */
#define GOV_HELD                2
#define GOV_HELD_LEAST          5
static uint32_t gov_cap;                /* MHz; 0: the tables' tops, as the loader's board is raised to */
extern uint32_t hakios_thermal_guard(void);
/*
 * (giuliac) What draws a frame is busy for a few milliseconds and then waits: over a look of 8 ms that is half a load, half a load a
 * middling speed, and at that speed the next frame late (2026-12-28: 44 to 52 of 60 a second while a page moved). So from a touch,
 * and as long as frames follow one another, no group goes under cpu_floor=MHZ (default 1800; 0: by the load alone).
 */
static TUNABLE(uint32_t, gov_floor, "cpu_floor", 1800);
static volatile uint64_t gov_floor_until;
/*
 * (giuliac, 2026-12-28) ... and to cpu_boost=MHZ (default 2900; 0: cpu_floor alone) while a finger is down and for 700 ms after its last
 * report: what a swipe costs the home screen's process comes in two bursts, when it begins and when the page comes to rest some 300 ms
 * after the finger has gone -- 26, 17, 17 ms and then one of 57 to 99 without a frame, at 1800 MHz -- each shorter than the governor needs
 * to see it.
 */
static TUNABLE(uint32_t, gov_boost, "cpu_boost", 2900);
static volatile uint64_t gov_boost_until;
void hakios_ui_active(uint32_t ms);
void
hakios_ui_active(uint32_t ms)
{
	uint64_t span, until;

	nanoseconds_to_absolutetime((uint64_t)ms * NSEC_PER_MSEC, &span);
	until = mach_absolute_time() + span;
	if (until > gov_floor_until) {          /* (two at once: the later end is lost at most for one frame) */
		gov_floor_until = until;
	}
}

/* (giuliac, 2026-12-29, for the GPU's governor) whether a finger was reported in the last so many ms */
static volatile uint64_t gov_touched_at;
bool hakios_cpu_touched(uint32_t within_ms);
bool
hakios_cpu_touched(uint32_t within_ms)
{
	uint64_t at = gov_touched_at, span;

	nanoseconds_to_absolutetime((uint64_t)within_ms * NSEC_PER_MSEC, &span);
	return at != 0 && mach_absolute_time() < at + span;
}

/* from a finger's report (board/input.c) */
void hakios_ui_touched(void);
void
hakios_ui_touched(void)
{
	uint64_t span;

	nanoseconds_to_absolutetime(700ull * NSEC_PER_MSEC, &span);
	gov_touched_at = mach_absolute_time();
	gov_boost_until = gov_touched_at + span;
	hakios_ui_active(700);
}

/* a look's work and what it took, by the row each group had; the next way when its time is up */
static void
used_look(const uint32_t *busy, uint32_t us)
{
	static uint32_t left_ms;
	static unsigned rounds;
	struct ab_sum *s = &ab_sums[ab_now];

	for (uint32_t d = 0; d < CPUFREQ_GROUPS; d++) {
		const struct gov_group *g = &gov[d];

		for (unsigned int i = 0; g->base != 0 && i < 32; i++) {
			if ((g->cores >> i) & 1) {
				const uint64_t uj = (uint64_t)row_mw[d][g->row] * busy[i] * us / 100000;

				used_uj[d] += uj;
				if (cpu_ab == 0 || !hakios_cpu_touched(3000)) {
					continue;
				}
				s->uj[d] += uj;
				s->kcycles[d] += (uint64_t)g->khz[g->row] * busy[i] / 100 * us / 1000000;
			}
		}
	}
	if (cpu_ab == 0) {
		return;
	}
	if (!hakios_cpu_touched(3000)) {
		return;                 /* (only the phone in use is compared, and a way's time only runs then) */
	}
	s->ms += us / 1000;
	s->touched_ms += hakios_cpu_touched(700) ? us / 1000 : 0;
	if (left_ms > us / 1000) {
		left_ms -= us / 1000;
		return;
	}
	left_ms = cpu_ab * 1000;
	ab_now = (ab_now + 1) % AB_WAYS;
	if (ab_now == 0 && ++rounds % 2 == 1) {
		for (uint32_t d = 1; d < CPUFREQ_GROUPS && rounds == 1; d++) {
			for (uint32_t row = 0; row < gov[d].rows; row += 3) {
				hakios_tl("ab: group %u: %u MHz %u mW a core\n", d, gov[d].khz[row] / 1000, row_mw[d][row]);
			}
		}
		for (uint32_t w = 0; w < AB_WAYS; w++) {
			s = &ab_sums[w];
			hakios_tl("ab: %u %s: %llu ms (%llu touched), mJ %llu %llu %llu, Mcycles %llu %llu %llu, frames %u %u %u %u %u\n", w, ab_ways[w].name,
			    s->ms, s->touched_ms, s->uj[1] / 1000, s->uj[2] / 1000, s->uj[3] / 1000, s->kcycles[1] / 1000, s->kcycles[2] / 1000, s->kcycles[3] / 1000, s->frames[0],
			    s->frames[1], s->frames[2], s->frames[3], s->frames[4]);
		}
	}
}

static void
gov_set(struct gov_group *g, uint32_t row)
{
	if (row != g->row) {
		wr(g->base + layout->perf_state, row);
		g->row = row;
	}
}

/* the groups the kernel has every core of: their tables, and the governor on (cpufreq=1 has raised them) */
static void
gov_start(void)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	const struct hakios_board *board = hakios_board();
	uint32_t on = 1, thermal = 1, had[CPUFREQ_GROUPS] = { 0 };

	PE_parse_boot_argn("cpu_gov", &on, sizeof(on));
	PE_parse_boot_argn("thermal", &thermal, sizeof(thermal));
	if (!on || thermal >= 2) {
		printf("cpufreq: every group at its top row (%s)\n", !on ? "cpu_gov=0" : "thermal=2 holds them back itself");
		return;
	}
	for (unsigned int i = 0; i < topology->num_cpus && i < 32; i++) {
		int d = domain_of(topology->cpus[i].phys_id);

		if (d >= 0) {
			gov[d].cores |= 1u << i;
			had[d]++;
		}
	}
	for (uint32_t d = 0; d < CPUFREQ_GROUPS; d++) {
		struct gov_group *g = &gov[d];
		uint32_t top_khz = 0;

		if (had[d] == 0 || had[d] != board->cpufreq.domain_cores[d]) {
			continue;               /* (none of ours, or a core of the loader's in it) */
		}
		g->base = domain_map(d);
		if (g->base == 0) {
			continue;               /* (not the hardware's: raise_domain() has said so) */
		}
		for (uint32_t row = 0; row < GOV_ROWS && row < CPUFREQ_HW_ROWS; row++) {
			uint32_t khz = cpufreq_hw_khz(rd(g->base + cpufreq_hw_row(layout, row)));

			if (row > 0 && khz <= top_khz) {
				break;
			}
			g->khz[row] = top_khz = khz;
			g->rows = row + 1;
			if (strcmp(board->name, "giuliac") == 0) {
				const uint64_t mv = rd(g->base + EPSS_VOLT + 4 * row) & 0xfff;

				row_mw[d][row] = (uint32_t)(giuliac_coefficient[d] * (uint64_t)(khz / 1000) * mv * mv / 1000000000);
				if (row % 4 == 0 || row >= 24) {
					printf("cpufreq: group %u row %u: %u MHz, %llu mV, %u mW a core\n", d, row, khz / 1000, mv, row_mw[d][row]);
				}
			}
		}
		g->top = g->rows - 1;
		while (gov_cap != 0 && g->top > 0 && g->khz[g->top] > gov_cap * 1000) {
			g->top--;
		}
		g->held = g->top;
		/* (an index into khz[] and looks_at[]: never past the table, whatever the register reads; Linux bounds it too) */
		g->row = MIN(rd(g->base + layout->perf_state), g->top);
		gov_on = true;
		printf("cpufreq: group %u (cores %#x) by its load: %u rows, %u to %u MHz\n", d, g->cores, g->rows, g->khz[0] / 1000,
		    g->khz[g->top] / 1000);
	}
}

/* a look: BUSY the share of the last look each core was busy, in percent */
static void
gov_look(const uint32_t *busy)
{
	const struct ab_way own = { "own", gov_boost, 700, cpu_prime != 0 ? 0 : gov_boost, cpu_prime, 0, cpu_burst, cpu_burst_ms / PARK_MS, cpu_heavy };
	static uint32_t fast_given = ~0u;
	const struct ab_way *way = cpu_ab != 0 ? &ab_ways[ab_now] : cpu_burst != 0 || cpu_prime != 0 ? &own : NULL;

	if (fast_given == ~0u) {
		fast_given = 0;
		(void)PE_parse_boot_argn("fast_cores", &fast_given, sizeof(fast_given));
	}
	if (way != NULL) {
		heavy_look(busy, way, cpu_ab != 0 ? way->fast : fast_given);
	}

	for (uint32_t d = 0; d < CPUFREQ_GROUPS; d++) {
		struct gov_group *g = &gov[d];
		uint32_t most = 0, want, need, down;

		if (g->base == 0) {
			continue;
		}
		if (gov_cap != 0) {
			down = hakios_thermal_guard() * GOV_HELD;
			g->held = g->top > down ? g->top - down : 0;
			g->held = MAX(g->held, MIN(GOV_HELD_LEAST, g->top));
			/* (doze.c) with the display dark what runs is nobody's hurry, and the last few hundred MHz cost the most */
			for (uint32_t mhz = way != NULL && d == 3 ? (heavy_now ? way->heavy : way->prime_most) : 0; mhz != 0 && g->held > 0 && g->khz[g->held] > mhz * 1000; g->held--) {
			}
			if (way != NULL && way->burst != 0 && !(heavy_now && d == 3)) {
				static uint32_t full[CPUFREQ_GROUPS];
				uint32_t top = 0;

				for (unsigned int i = 0; i < 32; i++) {
					top = (g->cores >> i) & 1 ? MAX(top, busy[i]) : top;
				}
				full[d] = top >= GOV_UP_BUSY ? full[d] + 1 : 0;
				for (; full[d] <= way->burst_looks && g->held > 0 && g->khz[g->held] > way->burst * 1000; g->held--) {
				}
			}
			for (uint32_t mhz = hakios_doze_mhz(); mhz != 0 && g->held > 0 && g->khz[g->held] > mhz * 1000; g->held--) {
			}
			if (g->row > g->held) {
				gov_set(g, g->held);
			}
		}
		for (unsigned int i = 0; i < 32; i++) {
			if ((g->cores >> i) & 1) {
				most = MAX(most, busy[i]);
			}
		}
		/* what the busiest core did, at the speed it had, with room to spare */
		need = (uint32_t)((uint64_t)g->khz[g->row] * most * GOV_HEADROOM_PCT / 10000);
		for (want = 0; want < g->held && g->khz[want] < need; want++) {
		}
		if (most >= GOV_UP_BUSY) {
			want = g->held;
		}
		if (gov_cap != 0 && gov_floor != 0 && mach_absolute_time() < gov_floor_until) {
			uint32_t floor = 0, mhz = gov_floor;

			if (way != NULL) {
				mhz = d == 3 && way->prime_boost == 0 ? 0 : mhz;
				if (hakios_cpu_touched(way->boost_ms)) {
					mhz = d == 3 ? way->prime_boost : way->boost;
				}
			} else if (gov_boost > mhz && mach_absolute_time() < gov_boost_until) {
				mhz = gov_boost;
			}
			while (floor < g->held && g->khz[floor] < mhz * 1000) {
				floor++;
			}
			want = MAX(want, floor);
		}
		if (want >= g->row) {
			gov_set(g, want);
			g->down_looks = 0;
			g->down_most = 0;
		} else {
			g->down_most = MAX(g->down_most, want);
			if (++g->down_looks >= GOV_DOWN_LOOKS) {
				gov_set(g, g->down_most);
				g->down_looks = 0;
				g->down_most = 0;
			}
		}
		g->looks_at[g->row]++;
	}
}

/*
 * (giuliac, 2026-12-28) The memory's speed by the same looks. The boot loader leaves it at its lowest step (copying 3.6 GB/s, 88 ns and more
 * for a load that misses every cache), and nobody asked for more: Android's kernel does from the processors' load. Measured with
 * membench=8 (board/memory_sm8650.c): vote 2048 10.7 GB/s, 5000 15, 7000 18 and 61 ns, 8192 and more 19 and 60. So: mem_vote=N (default
 * 7000; 0: left alone) from a touch, while frames follow one another, and while a governed core is busy at MEM_FAST_MHZ or more;
 * MEM_MIDDLE for MEM_HOLD looks after that and while there is some work; the loader's when all is quiet. Held at the middle when the
 * chip is hot (thermal.c's guard at MEM_HOT steps).
 */
#define MEM_MIDDLE              2048
#define MEM_FAST_MHZ            1700
#define MEM_HOLD                125             /* looks: a second */
#define MEM_HOT                 7
static TUNABLE(uint32_t, mem_vote, "mem_vote", 7000);
static struct {
	uint32_t now, calm;             /* the vote in force; looks since a higher one than wanted now was wanted */
	uint64_t looks[3], votes;       /* (for the log) */
	bool off;
} mem;
extern bool hakios_ddr_vote(uint32_t vote);     /* board/ddr.c */

/* (power_test=1, sm8850_dsp.c) the memory at the loader's speed from now on */
static volatile bool mem_held_low;
extern void hakios_mem_hold_low(void);
void
hakios_mem_hold_low(void)
{
	mem_held_low = true;
}

static void
mem_look(const uint32_t *busy)
{
	uint32_t want = 0;

	if (mem.off || mem_vote == 0 || gov_cap == 0) {
		return;
	}
	for (uint32_t d = 0; d < CPUFREQ_GROUPS; d++) {
		const struct gov_group *g = &gov[d];

		for (unsigned int i = 0; g->base != 0 && i < 32; i++) {
			if (((g->cores >> i) & 1) == 0) {
				continue;
			}
			if (busy[i] >= 50 && g->khz[g->row] >= MEM_FAST_MHZ * 1000) {
				want = mem_vote;
			} else if (busy[i] >= 10) {
				want = MAX(want, MIN(MEM_MIDDLE, mem_vote));
			}
		}
	}
	if (mach_absolute_time() < gov_floor_until) {
		want = mem_vote;
	}
	if (want > MEM_MIDDLE && hakios_thermal_guard() >= MEM_HOT) {
		want = MEM_MIDDLE;
	}
	if (mem_held_low) {
		want = 0;
		mem.calm = MEM_HOLD;
	}
	if (want < mem.now) {
		/* down a step at a time, and only after a second without need */
		if (++mem.calm < MEM_HOLD) {
			want = mem.now;
		} else if (mem.now > MEM_MIDDLE) {
			want = MIN(MEM_MIDDLE, mem_vote);
		}
	} else {
		mem.calm = 0;
	}
	if (want != mem.now) {
		if (!hakios_ddr_vote(want)) {
			mem.off = true;
			tell("cpufreq: the memory's speed is not to be asked for: left alone\n");
			return;
		}
		mem.now = want;
		mem.calm = 0;
		mem.votes++;
	}
	mem.looks[mem.now > MEM_MIDDLE ? 2 : mem.now != 0 ? 1 : 0]++;
}

/* (every way back to the loader, interrupts off: each governed group at its top row again) */
static void
gov_quiesce(void)
{
	for (uint32_t d = 0; d < CPUFREQ_GROUPS; d++) {
		if (gov[d].base != 0) {
			wr(gov[d].base + layout->perf_state, gov[d].top);
		}
	}
	gov_on = false;
}

static void
park_thread(void *arg __unused, wait_result_t wr __unused)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	uint64_t idle_before[MAX_CPUS] = { 0 }, then = mach_absolute_time(), said = then, ten;
	uint32_t big = 0, all = 0, calm = 0;
	bool parked;

	for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CPUS && i < 32; i++) {
		all |= 1u << i;
		if (topology->cpus[i].l2_access_penalty == 0) {
			big |= 1u << i;
		}
	}
	const bool parking = park_wanted && big != all && big != 0;

	if (!parking && !gov_on) {
		return;
	}
	nanoseconds_to_absolutetime(10 * NSEC_PER_SEC, &ten);
	parked = parking;
	if (parking) {
		sched_perfcontrol_update_recommended_cores(big);
		park_stat.parks++;
		printf("cpufreq: small cores %#x parked while the big ones (%#x) have room (park_small=0: not)\n", all & ~big, big);
	}
	for (;;) {
		uint64_t now, least = 100;
		uint32_t busy_of[32] = { 0 };

		hakios_doze_sleep(PARK_MS);
		now = mach_absolute_time();
		for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CPUS && i < 32; i++) {
			uint64_t idle = 0, busy;

			if (!ml_cpu_idle_time((int)i, &idle)) {
				continue;
			}
			busy = (now - then) > (idle - idle_before[i]) ? (now - then) - (idle - idle_before[i]) : 0;
			idle_before[i] = idle;
			busy_of[i] = (uint32_t)MIN(100, 100 * busy / (now - then));
			if ((big >> i) & 1) {
				least = MIN(least, 100 * busy / (now - then));
			}
		}
		{
			uint64_t ns = 0;

			absolutetime_to_nanoseconds(now - then, &ns);
			used_look(busy_of, (uint32_t)(ns / NSEC_PER_USEC));
		}
		then = now;
		park_stat.looks++;
		if (gov_on) {
			gov_look(busy_of);
			mem_look(busy_of);
		}
		if (!parking) {
			/* (no parking: the governor alone) */
		} else if (parked && least >= PARK_BUSY) {
			sched_perfcontrol_update_recommended_cores(all);
			parked = false;
			calm = 0;
			park_stat.unparked++;
		} else if (!parked) {
			calm = least < PARK_CALM ? calm + 1 : 0;
			if (calm >= PARK_CALM_TIMES) {
				sched_perfcontrol_update_recommended_cores(big);
				parked = true;
				park_stat.parks++;
			}
		}
		if (now - said >= ten) {
			char rows[96] = "";
			size_t at = 0;

			/* (and how many looks each governed group spent at each row, its top last: "g1 0:12 7:30 ...") */
			for (uint32_t d = 0; gov_on && d < CPUFREQ_GROUPS && at < sizeof(rows) - 16; d++) {
				if (gov[d].base == 0) {
					continue;
				}
				at += (size_t)snprintf(rows + at, sizeof(rows) - at, " g%u", d);
				for (uint32_t r = 0; r < gov[d].rows && at < sizeof(rows) - 12; r++) {
					if (gov[d].looks_at[r] != 0) {
						at += (size_t)snprintf(rows + at, sizeof(rows) - at, " %u:%llu", r, gov[d].looks_at[r]);
					}
				}
				memset(gov[d].looks_at, 0, sizeof(gov[d].looks_at));
			}
			hakios_tl("tl: k %u looks, %u times the small cores taken, %u times parked again;%s\n", park_stat.looks,
			    park_stat.unparked, park_stat.parks, rows);
			hakios_tl("tl: e the cores used, reckoned: %llu mW (%llu %llu, prime %llu); heavy %u times\n", (used_uj[1] + used_uj[2] + used_uj[3]) / 10000,
			    used_uj[1] / 10000, used_uj[2] / 10000, used_uj[3] / 10000, heavy_times);
			memset(used_uj, 0, sizeof(used_uj));
			if (mem.votes != 0) {
				hakios_tl("tl: m memory: %llu looks at the loader's speed, %llu at the middle, %llu at %u; %llu votes\n", mem.looks[0],
				    mem.looks[1], mem.looks[2], mem_vote, mem.votes);
				memset(mem.looks, 0, sizeof(mem.looks));
			}
			memset(&park_stat, 0, sizeof(park_stat));
			said = now;
		}
	}
}

static void
park_start(void)
{
	uint32_t on = 1;
	thread_t thread;

	PE_parse_boot_argn("park_small", &on, sizeof(on));
	park_wanted = on != 0;
	if ((park_wanted || gov_on) && kernel_thread_start(park_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

/* every group back at its top row and the cache slices as the boot loader left them, for the loader (hakios_ddr_quiesce) */
void
hakios_cpufreq_quiesce(void)
{
	if (gov_on) {
		gov_quiesce();
	}
	llcc_quiesce();
	{
		extern void hakios_sm8650_memory_quiesce(void);         /* (giuliac) board/memory_sm8650.c */

		hakios_sm8650_memory_quiesce();
	}
}

/*
 * (giuliac) cpu_cap=MHZ, without cpufreq=1: each group brought down to the fastest row of its table that is not above MHZ.
 * The bootloader of a phone may leave the groups near their top rows (rows 12, 31, 28 and 34 on the OnePlus Ace 5), where all
 * cores busy took the chip to 95 C in 20 s of Darwin's start. Only ever down: a group already at or below it is left as it is.
 * thermal=2 looks at the rows after this and never raises a group above them.
 */
static void
cap_domains(uint32_t mhz)
{
	layout = cpufreq_hw_layout(hakios_board());
	for (uint32_t domain = 0; domain < hakios_board_cpu_groups(); domain++) {
		vm_offset_t base = domain_map(domain);
		uint32_t top, top_khz, was, row = 0;
		char counts[CPUFREQ_HW_ROWS + 1];

		if (base == 0) {
			tell("cpufreq: cap: group %u: the hardware is not in charge of its clock: left alone\n", domain);
			continue;
		}
		top = table_top(base, &top_khz, counts);
		was = rd(base + layout->perf_state);
		for (uint32_t i = 1; i <= top && cpufreq_hw_khz(rd(base + cpufreq_hw_row(layout, i))) <= mhz * 1000; i++) {
			row = i;
		}
		if (was <= top && row < was) {
			wr(base + layout->perf_state, row);
			sleep_ms(5);
		}
		tell("cpufreq: cap %u MHz: group %u: row %u -> %u of %u, %u MHz\n", mhz, domain, was,
		    rd(base + layout->perf_state), top, cpufreq_hw_khz(rd(base + cpufreq_hw_row(layout, row < was ? row : was <= top ? was : top))) / 1000);
	}
}

void
hakios_cpufreq_init(void)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	uint32_t enabled = 0, cores[CPUFREQ_GROUPS] = { 0 }, before, here;

	hakios_cpuload_start();
	PE_parse_boot_argn("cpufreq", &enabled, sizeof(enabled));
	if (CONFIG_QCOM_DDR_VOTE) {
		hakios_ddr_init(enabled != 0);  /* (the memory first, as before: bsd/dev/board/ddr.c) */
	}
	if (!enabled) {
		uint32_t cap = 0;
		extern void hakios_sm8650_memory_init(void);    /* (giuliac) board/memory_sm8650.c: llcc=2, membench=8 */

		hakios_sm8650_memory_init();
		if (PE_parse_boot_argn("cpu_cap", &cap, sizeof(cap)) && cap != 0 && hakios_board_has(HAKIOS_HAS_CPUFREQ_EPSS)) {
			uint32_t by_load = 0;

			cap_domains(cap);
			if (PE_parse_boot_argn("cpu_gov", &by_load, sizeof(by_load)) && by_load != 0) {
				gov_cap = cap;
				gov_start();
			}
		}
		park_start();           /* (the small cores parked all the same: no clocks are touched for that) */
		return;
	}
	if (!hakios_board_has(HAKIOS_HAS_CPUFREQ_EPSS)) {
		tell("cpufreq: disabled: this board's board.dts lists no \"cpufreq-epss\"\n");
		park_start();
		return;
	}
	layout = cpufreq_hw_layout(hakios_board());
	for (unsigned int i = 0; i < topology->num_cpus; i++) {
		int domain = domain_of(topology->cpus[i].phys_id);

		if (domain >= 0) {
			cores[domain]++;
		}
	}
	/* (whichever core this thread happens to be on, and stays on or not: it only goes to the log) */
	here = (uint32_t)(__builtin_arm_rsr64("MPIDR_EL1") >> 8) & 0xff;
	before = loop_speed();
	for (uint32_t domain = 0; domain < CPUFREQ_GROUPS; domain++) {
		if (cores[domain] != 0) {
			raise_domain(domain, cores[domain]);
		}
	}
	tell("cpufreq: on core %u a loop ran at %u, now at %u\n", here, before, loop_speed());
	hakios_membench();                      /* (after the cores' clocks: bsd/dev/board/bench.c) */
	l3_raise();
	llcc_setup();
	/* the groups by their load from here on (cpu_gov), and the small cores parked (park_small): one thread looks */
	gov_start();
	park_start();
}
