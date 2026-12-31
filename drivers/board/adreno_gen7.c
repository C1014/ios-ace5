/*
 * adreno_gen7.c (giuliac, 2026-12-28): the Adreno 750 (chip id 0x43051401, "gen7-9-1") of the OnePlus Ace 5 (SM8650), for
 * upstream's 12377 kernel. Board feature "gpu-gen7"; drivers/board/adreno.c hands hakios_gpu_* here on such a board.
 *
 * Made from adreno_gen8.c (the Xiaomi 17 Pro Max's Adreno 840, itself from dada's Adreno 830 driver; APSL 2.0), whose shape and
 * whose parts that are the same on both generations it keeps: the SMMU's tables, the GMU's queues, the zap shader, the
 * addresses handed to clients, the governor. What is this generation's follows Linux 7.0's msm driver, the public
 * description of it (a6xx_gmu.c, a6xx_hfi.c, a6xx_gpu.c; a6xx_catalog.c's 0x43051401), gpucc-sm8650.c and the phone's own
 * device tree: speeds, levels, bandwidths, the zap shader's memory. Written for xnu, not copied. The secure request of phase 3 is
 * the one tycykp's UniXNU-OnePlus-Ace5 documents from OnePlus's driver (giulia_gpu_scm.h, BSD-2-Clause-Patent).
 *
 * Only with boot-arg gpu=1 (every phase, and the GPU kept for the system) or gpu7=N, which runs phases 1..N, stops at the first
 * that fails and undoes them. Each says what it is about to touch ("dgpu: " in the loader's log):
 *   1  power: GCC's votes and clocks, the CX power switch, PLL1 (the GMU's clock comes from it), the GMU's, its bus's and the
 *      SMMU's clocks; the GMU's crystal counter seen counting
 *   2  the GMU's memory and firmware (fw/gmu_gen70900.bin)
 *   3  the GMU started, its message queues
 *   4  its tables (speeds and levels, bus votes), "start", and the 3D core's power
 *   5  the 3D core's memory, microcode (gen70900_sqe.fw) and registers; its command processor started
 *   6  the zap shader (gen70900_zap.mbn), out of secure mode, a word written on command
 * One ring; no preemption (the Xiaomi's has it), no power collapse between frames, no adaptive clock.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>          /* (12377: kmem_alloc, KMA_*) */

#include "adreno_gen7_regs.h"
#include "gpu_picture.h"

extern void hakios_tl(const char *format, ...) __printflike(1, 2);
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_wcomb(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t va);
extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);

#define say(...) hakios_tl("dgpu: " __VA_ARGS__)

static uint32_t phase;                  /* the one being performed */

/* ---- registers ------------------------------------------------------------------------------------ */

/*
 * One plain load or store a register: some of what is touched (the SMMU's global registers) may be
 * the hypervisor's imitation, which copes only with the simplest instruction forms.
 */
static uint32_t __attribute__((noinline))
rd(vm_offset_t address)
{
	uint32_t value;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (address) : "memory");
	return value;
}

static void __attribute__((noinline))
wr(vm_offset_t address, uint32_t value)
{
	__asm__ volatile ("str %w0, [%1]" : : "r" (value), "r" (address) : "memory");
}

static bool gen7_by_gpu;                /* (12377) started by gpu=1 rather than gpu7=N */

static void
sleep_us(uint32_t us)
{
	delay_for_interval(us, NSEC_PER_USEC);
}

static void
sleep_ms(uint32_t ms)
{
	delay_for_interval(ms, NSEC_PER_MSEC);
}

/* A moment for the loader, which follows our log from another core, to note what was just said. */
static void
hold(void)
{
	sleep_ms(30);
}

#define GCC_PHYS                0x00100000UL
#define GCC_SIZE                0x80000UL
#define GCC_APCS_CLK_VOTE       0x52000         /* bit 15 GPLL0 to the GPU, bit 16 its divided tap */
#define GCC_GPU_MEMNOC_GFX_CBCR 0x71010         /* gcc-pineapple.c */
#define GCC_GPU_SNOC_DVM_CBCR   0x71018
#define GCC_DDRSS_GPU_AXI_CBCR  0x71154

#define GPUCC_PHYS              0x03d90000UL
#define GPUCC_SIZE              0xa000UL
#define PLL1                    0x1000          /* gpucc-sm8650.c, a Lucid OLE PLL (clk-alpha-pll.c) */
#define PLL_MODE                0x00
#define PLL_OPMODE              0x04
#define PLL_L                   0x10
#define PLL_ALPHA               0x14
#define PLL_USER_CTL            0x18
#define PLL_USER_CTL_U          0x1c
#define PLL_CONFIG_CTL          0x20
#define PLL_CONFIG_CTL_U        0x24
#define PLL_CONFIG_CTL_U1       0x28
#define PLL_TEST_CTL            0x2c
#define PLL_TEST_CTL_U          0x30
#define PLL_TEST_CTL_U1         0x34
#define PLL_TEST_CTL_U2         0x38
#define PLL_OUTCTRL             (1u << 0)
#define PLL_RESET_N             (1u << 2)
#define PLL_LOCK_DET            (1u << 31)
#define CX_GDSCR                0x9108
#define GMU_RCGR                0x9318          /* gpu_cc_gmu_clk_src: +0 command, +4 source and divider */
#define HUB_RCGR                0x93ec          /* gpu_cc_hub_clk_src */
#define RCG_UPDATE              (1u << 0)
#define RCG_CFG_MASK            0x71fu          /* [4:0] 2*divider-1, [10:8] source */
#define CBCR_ENABLE             (1u << 0)
#define CBCR_OFF                (1u << 31)
#define GDSC_SW_COLLAPSE        (1u << 0)
#define GDSC_RETAIN_FF_ENABLE   (1u << 11)
#define GDSC_POWER_ON           (1u << 31)

#define GPU_PHYS                0x03d00000UL
#define GPU_SIZE                0xa0000UL       /* the 3D core, the GMU, its RPMh channel, the GX clock controller, cx_misc */
#define RSCC_OFFSET             0x50000UL       /* sm8650.dtsi, reg "rscc" */
#define CX_MISC_OFFSET          0x9e000UL
#define GX_GDSCR_OFFSET         0x9905cUL       /* in gpucc here (0x3d90000 + 0x905c) */

#define SMMU_PHYS               0x03da0000UL
#define SMMU_SIZE               0x40000UL

#define PDC_PHYS                0x0b280000UL    /* sm8650.dtsi, reg "gmu_pdc" */
#define PDC_SIZE                0x10000UL

#define CMD_DB_PHYS             0x81c60000UL    /* dt: aop_cmd_db_region */
#define CMD_DB_SIZE             0x20000UL

static vm_offset_t gcc, gpucc, gpu, smmu;

static uint32_t
G(uint32_t reg)                         /* a register of the GPU block, by its word number */
{
	return rd(gpu + 4UL * reg);
}

static void
Gw(uint32_t reg, uint32_t value)
{
	wr(gpu + 4UL * reg, value);
}

static uint32_t
R(uint32_t reg)                         /* the GMU's RPMh channel */
{
	return rd(gpu + RSCC_OFFSET + 4UL * reg);
}

static void
Rw(uint32_t reg, uint32_t value)
{
	wr(gpu + RSCC_OFFSET + 4UL * reg, value);
}

/* (a6xx_gmu.xml names these for the A6XX alone; Linux writes them on the A7XX at the same place) */
#define GMU_CX_FAL_INTF         0x1f8f0
#define GMU_RPMH_POWER_STATE    0x1f8ec
#define GMU_CX_FALNEXT_INTF     0x1f8f1

static uint32_t
X(uint32_t reg)                         /* cx_misc */
{
	return rd(gpu + CX_MISC_OFFSET + 4UL * reg);
}

static bool
wait_bits(vm_offset_t address, uint32_t mask, uint32_t value, uint32_t ms)
{
	for (uint32_t i = 0; i < ms * 10; i++) {
		if ((rd(address) & mask) == value) {
			return true;
		}
		sleep_us(100);
	}
	return (rd(address) & mask) == value;
}

static bool
clock_on(vm_offset_t cbcr, const char *name, bool must)
{
	wr(cbcr, rd(cbcr) | CBCR_ENABLE);
	if (wait_bits(cbcr, CBCR_OFF, 0, 2)) {
		return true;
	}
	say("%u: %s stays off (%08x)%s\n", phase, name, rd(cbcr), must ? "" : ", not relied on");
	return !must;
}

static bool
rcg_set(uint32_t rcgr, uint32_t cfg, const char *name)
{
	uint32_t was = rd(gpucc + rcgr + 4);

	wr(gpucc + rcgr + 4, (was & ~RCG_CFG_MASK) | cfg);
	wr(gpucc + rcgr, rd(gpucc + rcgr) | RCG_UPDATE);
	if (!wait_bits(gpucc + rcgr, RCG_UPDATE, 0, 5)) {
		say("%u: %s does not take its source (cmd %08x cfg %08x)\n", phase, name, rd(gpucc + rcgr), rd(gpucc + rcgr + 4));
		return false;
	}
	return true;
}

static bool
cx_on(void)
{
	return (rd(gpucc + CX_GDSCR) & GDSC_POWER_ON) != 0;
}

/* ---- phase 1: power and clocks ---------------------------------------------------------------------- */

static bool cx_off_done, gmu_runs, gmu_space_on, core_powered;

/*
 * The GPU's PLL1 as Linux configures and enables a Lucid OLE PLL, with gpucc-sm8650.c's values: 0x1b + 0x1555/65536 times
 * 19.2 MHz, 520 MHz; half of it is the GMU's 260 MHz, the lower of its two speeds (dt qcom,gmu-freq-table).
 */
static bool
pll1_on(void)
{
	vm_offset_t p = gpucc + PLL1;

	if ((rd(p + PLL_OPMODE) & 1) && (rd(p + PLL_MODE) & PLL_OUTCTRL)) {
		say("%u: PLL1 runs already (mode %08x L %08x)\n", phase, rd(p + PLL_MODE), rd(p + PLL_L));
		return true;
	}
	wr(p + PLL_L, 0x1b | 0x44u << 16 | 0x44u << 24);        /* with the two calibration values */
	wr(p + PLL_ALPHA, 0x1555);
	wr(p + PLL_CONFIG_CTL, 0x20485699);
	wr(p + PLL_CONFIG_CTL_U, 0x00182261);
	wr(p + PLL_CONFIG_CTL_U1, 0x82aa299c);
	wr(p + PLL_USER_CTL, 0x00000000);
	wr(p + PLL_USER_CTL_U, 0x00000005);
	wr(p + PLL_TEST_CTL, 0x00000000);
	wr(p + PLL_TEST_CTL_U, 0x00000003);
	wr(p + PLL_TEST_CTL_U1, 0x00009000);
	wr(p + PLL_TEST_CTL_U2, 0x00000034);
	wr(p + PLL_MODE, rd(p + PLL_MODE) & ~PLL_OUTCTRL);
	wr(p + PLL_OPMODE, 0);                  /* standby */
	wr(p + PLL_MODE, rd(p + PLL_MODE) | PLL_RESET_N);
	wr(p + PLL_OPMODE, 1);                  /* run */
	if (!wait_bits(p + PLL_MODE, PLL_LOCK_DET, PLL_LOCK_DET, 10)) {
		say("%u: PLL1 does not lock (mode %08x)\n", phase, rd(p + PLL_MODE));
		return false;
	}
	wr(p + PLL_USER_CTL, rd(p + PLL_USER_CTL) | 7);         /* main, even, odd outputs */
	wr(p + PLL_MODE, rd(p + PLL_MODE) | PLL_OUTCTRL);
	say("%u: PLL1 locked: mode %08x L %08x user %08x\n", phase, rd(p + PLL_MODE), rd(p + PLL_L), rd(p + PLL_USER_CTL));
	return true;
}

static bool
phase_power(void)
{
	uint32_t before, after;
	uint64_t t0, nanos;

	say("1: GCC: GPLL0 votes, the GPU's bus clocks\n");
	hold();
	wr(gcc + GCC_APCS_CLK_VOTE, rd(gcc + GCC_APCS_CLK_VOTE) | 1u << 15 | 1u << 16);
	clock_on(gcc + GCC_GPU_MEMNOC_GFX_CBCR, "gcc gpu_memnoc_gfx", false);
	clock_on(gcc + GCC_GPU_SNOC_DVM_CBCR, "gcc gpu_snoc_dvm", false);
	clock_on(gcc + GCC_DDRSS_GPU_AXI_CBCR, "gcc ddrss_gpu_axi", false);

	say("1: CX power switch (%08x)\n", rd(gpucc + CX_GDSCR));
	hold();
	if (!cx_on()) {
		wr(gpucc + CX_GDSCR, (rd(gpucc + CX_GDSCR) | GDSC_RETAIN_FF_ENABLE) & ~GDSC_SW_COLLAPSE);
		wait_bits(gpucc + CX_GDSCR, GDSC_POWER_ON, GDSC_POWER_ON, 10);
	}
	if (!cx_on()) {
		say("1: CX does not come on (%08x)\n", rd(gpucc + CX_GDSCR));
		return false;
	}
	cx_off_done = false;
	if (rd(gpu + GX_GDSCR_OFFSET) & GDSC_POWER_ON) {
		say("1: THE 3D CORE HAS POWER ALREADY (gx %08x): an earlier kernel left it; not starting over it\n",
		    rd(gpu + GX_GDSCR_OFFSET));
		return false;
	}
	say("1: PLL1 (for the GMU's 260 MHz)\n");
	hold();
	if (!pll1_on()) {
		return false;
	}
	say("1: GMU clock from PLL1 halved, hub clock 200 MHz from GPLL0; gpucc clocks on\n");
	hold();
	if (!rcg_set(GMU_RCGR, 3u << 8 | 3, "gmu_clk_src") || !rcg_set(HUB_RCGR, 5u << 8 | 5, "hub_clk_src")) {
		return false;
	}
	/* (its crystal's always-on branch: Linux finds it running, here nobody has been before) */
	if (!clock_on(gpucc + 0x9004, "cxo_aon", false) || !clock_on(gpucc + 0x911c, "ahb", false) || !clock_on(gpucc + 0x9144, "cxo", true) ||
	    !clock_on(gpucc + 0x900c, "demet", false) || !clock_on(gpucc + 0x93e8, "hub_aon", true) ||
	    !clock_on(gpucc + 0x9148, "hub_cx_int", true) || !clock_on(gpucc + 0x913c, "cx_gmu", true) ||
	    !clock_on(gpucc + 0x9150, "memnoc_gfx", false) || !clock_on(gpucc + 0x7000, "smmu vote", false)) {
		return false;
	}
	say("1: clocks: cxo_aon %08x cxo %08x ahb %08x cx_gmu %08x hub_aon %08x hub_cx_int %08x demet %08x memnoc %08x\n",
	    rd(gpucc + 0x9004), rd(gpucc + 0x9144), rd(gpucc + 0x911c), rd(gpucc + 0x913c), rd(gpucc + 0x93e8), rd(gpucc + 0x9148),
	    rd(gpucc + 0x900c), rd(gpucc + 0x9150));
	say("1: gcc: gpu_cfg_ahb %08x memnoc %08x snoc_dvm %08x ddrss_axi %08x vote %08x\n", rd(gcc + 0x71004),
	    rd(gcc + GCC_GPU_MEMNOC_GFX_CBCR), rd(gcc + GCC_GPU_SNOC_DVM_CBCR), rd(gcc + GCC_DDRSS_GPU_AXI_CBCR),
	    rd(gcc + GCC_APCS_CLK_VOTE));
	t0 = mach_absolute_time();
	before = G(G7_GMU_ALWAYS_ON_COUNTER_L);
	sleep_ms(10);
	after = G(G7_GMU_ALWAYS_ON_COUNTER_L);
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &nanos);
	say("1: GMU crystal counter: %u Hz; sysreset %08x, fw version word %08x\n",
	    nanos ? (uint32_t)((uint64_t)(after - before) * NSEC_PER_SEC / nanos) : 0, G(G7_GMU_CM3_SYSRESET),
	    G(G7_GMU_CORE_FW_VERSION));
	say("1: the GPU's SMMU: idr0 %08x idr1 %08x cr0 %08x\n", rd(smmu + 0x20), rd(smmu + 0x24), rd(smmu));
	if (after == before) {
		/* (this chip's, seen 2026-12-28, stands still while the GMU is held in reset; phase 2 reads back what it writes) */
		say("1: the counter stands still: looked at again once the GMU runs\n");
	}
	/* (4K pages, 32 before the contexts: what the code below counts on) */
	if ((rd(smmu + 0x24) >> 31) != 0 || (rd(smmu + 0x24) >> 28 & 7) != 4) {
		say("1: the SMMU is not laid out as this driver has it\n");
		return false;
	}
	return true;
}

/* ---- memory the GPU block reaches through its SMMU ---------------------------------------------------- */

/*
 * As in redwood_adreno.c (where this was found out on the Adreno 642L): three levels of 4K pages,
 * 39 bits of address, one SMMU context per address space, a stream table entry sending a stream
 * through it. dada's device tree: streams 0 (the 3D core), 1 (its LPAC), 2 (secure), 5 (the GMU),
 * all with mask 0.
 */
#define PTE_TABLE               3ull
#define PTE_PAGE                3ull
#define PTE_UNPRIVILEGED        (1ull << 6)
#define PTE_READ_ONLY           (1ull << 7)
#define PTE_SHARED              (2ull << 8)
#define PTE_ACCESSED            (1ull << 10)
#define PTE_NOT_GLOBAL          (1ull << 11)
#define PTE_ADDRESS             0x0000fffffffff000ull
#define PTE_GMU                 (PTE_SHARED | PTE_ACCESSED | PTE_NOT_GLOBAL)
#define PTE_CORE                (PTE_GMU | PTE_UNPRIVILEGED)

#define SMMU_SMR(n)             (0x800 + 4 * (n))
#define SMMU_S2CR(n)            (0xc00 + 4 * (n))
#define SMMU_CBAR(n)            (4 * (n))               /* in the second page */
#define SMMU_CBA2R(n)           (0x800 + 4 * (n))       /* in the second page */
#define SMMU_S2CR_FAULT         (2u << 16)
#define SMMU_SMR_VALID          (1u << 31)
#define SMMU_CBAR_STAGE_1       (1u << 16 | 3u << 8 | 0xfu << 12)
#define SMMU_CB_SCTLR           0x00
#define SMMU_CB_TCR2            0x10
#define SMMU_CB_TTBR0           0x20
#define SMMU_CB_TTBR1           0x28
#define SMMU_CB_TCR             0x30
#define SMMU_CB_MAIR0           0x38
#define SMMU_CB_MAIR1           0x3c
#define SMMU_CB_FSR             0x58
#define SMMU_CB_FAR             0x60
#define SMMU_CB_FSYNR0          0x68
#define SMMU_CB_FSYNR1          0x6c
#define SMMU_CB_TLBIASID        0x610
#define SMMU_CB_TLBSYNC         0x7f0
#define SMMU_CB_TLBSTATUS       0x7f4
#define SMMU_SCTLR_ON           (1u << 0 | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 12)
#define SMMU_TCR_39_BITS        (25u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23)
#define SMMU_TCR2               (1u | 1u << 4 | 7u << 15)
#define SMMU_MAIR0              0xf404ff44
#define SMMU_FSR_ALL            0xc00001fe

static const uint32_t smmu_page = 0x1000, smmu_pages = 32;      /* idr1 0x40000015: 4K pages, 32 before the contexts */

static void
to_memory(vm_offset_t start, vm_size_t size)
{
	for (vm_offset_t line = start & ~(vm_offset_t)63; line < start + size; line += 64) {
		__asm__ volatile ("dc civac, %0" : : "r" (line));
	}
	__asm__ volatile ("dsb sy");
}

/*
 * The tables of a GPU address space (4 KB granule, 39 bits, three levels). 8192 tables: the last level's map 2 MB each, so the
 * space reaches 16 GB (DADA_ADDRESSES_SIZE; it was 2048 tables and 3.5 GB, one space for every client, which the system's
 * Metal clients filled: posters and widgets were refused buffers of 4 MB). A table is found from the address an entry holds
 * by a hash (it was a walk of every table, twice for each 4 KB page mapped), and only the tables written since the last commit
 * are pushed out of the cache to the SMMU (it was every table, up to 8 MB, after each buffer mapped or unmapped).
 */
#define SPACE_TABLES            16384           /* (2026-12-29: twice as many, for the programs' own windows, BoardGPU.cpp) */
#define SPACE_HASH              32768           /* a power of two, twice SPACE_TABLES */

struct gpu_space {
	const char *name;
	uint32_t context, control, table_count;
	uint64_t *root;
	struct {
		uint64_t phys;
		uint64_t *table;
	} tables[SPACE_TABLES];
	uint16_t hash[SPACE_HASH];              /* by physical page: the table's index + 1, 0 none */
	uint16_t dirty[SPACE_TABLES];           /* the indexes written since the last commit */
	uint32_t dirty_count;
	uint8_t is_dirty[SPACE_TABLES];
};

static void
space_dirty(struct gpu_space *space, uint32_t index)
{
	if (!space->is_dirty[index]) {
		space->is_dirty[index] = 1;
		space->dirty[space->dirty_count++] = (uint16_t)index;
	}
}

/* the index of the table at `phys`, or -1 */
static int
space_find(struct gpu_space *space, uint64_t phys)
{
	for (uint32_t i = (uint32_t)(phys >> 12) & (SPACE_HASH - 1), n = 0; n < SPACE_HASH; i = (i + 1) & (SPACE_HASH - 1), n++) {
		uint32_t at = space->hash[i];

		if (at == 0) {
			return -1;
		}
		if (space->tables[at - 1].phys == phys) {
			return (int)(at - 1);
		}
	}
	return -1;
}

/* a new zeroed table, -1 if none is left */
static int
space_new_table(struct gpu_space *space)
{
	static vm_offset_t spare;
	static unsigned spare_left;
	uint64_t *table;
	uint32_t index;

	if (space->table_count == SPACE_TABLES) {
		return -1;
	}
	if (spare_left == 0) {
		if (kmem_alloc(kernel_map, &spare, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) !=
		    KERN_SUCCESS) {
			return -1;
		}
		spare_left = PAGE_SIZE / 4096;
	}
	table = (uint64_t *)(spare + PAGE_SIZE - 4096 * spare_left--);
	index = space->table_count++;
	space->tables[index].phys = kvtophys((vm_offset_t)table);
	space->tables[index].table = table;
	for (uint32_t i = (uint32_t)(space->tables[index].phys >> 12) & (SPACE_HASH - 1);; i = (i + 1) & (SPACE_HASH - 1)) {
		if (space->hash[i] == 0) {
			space->hash[i] = (uint16_t)(index + 1);
			break;
		}
	}
	space_dirty(space, index);
	return (int)index;
}

/* the table `entry` of table `parent` points to, made if there is none; -1 if none can be */
static int
space_next(struct gpu_space *space, uint32_t parent, uint64_t *entry)
{
	int index;

	if (*entry & 1) {
		return space_find(space, *entry & PTE_ADDRESS);
	}
	index = space_new_table(space);
	if (index >= 0) {
		*entry = space->tables[index].phys | PTE_TABLE;
		space_dirty(space, parent);
	}
	return index;
}

/* the last-level table for `address` (made if `make`), its index in *at; NULL if there is none */
static uint64_t *
space_leaf(struct gpu_space *space, uint64_t address, bool make, uint32_t *at)
{
	int level2, level3;

	if (address >> 39) {
		return NULL;
	}
	if (space->root == NULL) {
		if (!make || space_new_table(space) != 0) {     /* the root is table 0 (space_on reads tables[0]) */
			return NULL;
		}
		space->root = space->tables[0].table;
	}
	if (!make && !(space->root[address >> 30 & 0x1ff] & 1)) {
		return NULL;
	}
	level2 = space_next(space, 0, &space->root[address >> 30 & 0x1ff]);
	if (level2 < 0 || (!make && !(space->tables[level2].table[address >> 21 & 0x1ff] & 1))) {
		return NULL;
	}
	level3 = space_next(space, (uint32_t)level2, &space->tables[level2].table[address >> 21 & 0x1ff]);
	if (level3 < 0) {
		return NULL;
	}
	*at = (uint32_t)level3;
	return space->tables[level3].table;
}

static bool
space_map(struct gpu_space *space, uint64_t address, uint64_t phys, uint64_t attributes)
{
	uint32_t at;
	uint64_t *level3 = space_leaf(space, address, true, &at);

	if (level3 == NULL) {
		return false;
	}
	level3[address >> 12 & 0x1ff] = phys | attributes | PTE_PAGE;
	space_dirty(space, at);
	return true;
}

static void
space_commit(struct gpu_space *space)
{
	for (uint32_t i = 0; i < space->dirty_count; i++) {
		to_memory((vm_offset_t)space->tables[space->dirty[i]].table, 4096);
		space->is_dirty[space->dirty[i]] = 0;
	}
	space->dirty_count = 0;
}

struct gpu_block {
	uint64_t address;               /* the GPU's */
	uint32_t size;
	vm_offset_t memory;             /* ours */
};

static bool
block_new(struct gpu_space *space, struct gpu_block *block, uint64_t address, uint32_t size, uint64_t attributes)
{
	block->address = address;
	block->size = (size + 4095) & ~4095u;
	if (kmem_alloc(kernel_map, &block->memory, round_page(block->size), KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		say("%u: no memory for %#x bytes\n", phase, block->size);
		return false;
	}
	for (uint32_t offset = 0; offset < block->size; offset += 4096) {
		if (!space_map(space, address + offset, kvtophys(block->memory + offset), attributes)) {
			say("%u: no page table for %#llx\n", phase, address + offset);
			return false;
		}
	}
	to_memory(block->memory, block->size);
	return true;
}

/* A view without this processor's cache, for memory both sides write a word at a time: blocks in one piece. */
static vm_offset_t
block_uncached(const struct gpu_block *block)
{
	uint64_t phys = kvtophys(block->memory);

	for (uint32_t offset = 0; offset < block->size; offset += 4096) {
		if (kvtophys(block->memory + offset) != phys + offset) {
			return 0;
		}
	}
	return ml_io_map_wcomb(phys, block->size);
}

static uint32_t
smmu_context(const struct gpu_space *space)
{
	return (smmu_pages + space->context) * smmu_page;
}

static bool
space_faulted(const struct gpu_space *space)
{
	uint32_t context = smmu_context(space), status = rd(smmu + context + SMMU_CB_FSR);

	if ((status & SMMU_FSR_ALL) == 0) {
		return false;
	}
	say("%u: THE SMMU REFUSED %s: fsr %08x far %08x%08x fsynr0 %08x\n", phase, space->name, status,
	    rd(smmu + context + SMMU_CB_FAR + 4), rd(smmu + context + SMMU_CB_FAR), rd(smmu + context + SMMU_CB_FSYNR0));
	return true;
}

static bool
space_on(struct gpu_space *space, uint32_t match, uint32_t stream)
{
	uint32_t context = smmu_context(space);
	uint64_t root = space->tables[0].phys | (uint64_t)space->context << 48;
	uint32_t smr = SMMU_SMR_VALID | stream;

	space_commit(space);
	wr(smmu + context + SMMU_CB_SCTLR, 0);
	wr(smmu + smmu_page + SMMU_CBA2R(space->context), 1);           /* 64-bit */
	wr(smmu + smmu_page + SMMU_CBAR(space->context), SMMU_CBAR_STAGE_1);
	wr(smmu + context + SMMU_CB_TCR2, SMMU_TCR2);
	wr(smmu + context + SMMU_CB_TCR, SMMU_TCR_39_BITS);
	wr(smmu + context + SMMU_CB_TTBR0, (uint32_t)root);
	wr(smmu + context + SMMU_CB_TTBR0 + 4, (uint32_t)(root >> 32));
	wr(smmu + context + SMMU_CB_TTBR1, 0);
	wr(smmu + context + SMMU_CB_TTBR1 + 4, 0);
	wr(smmu + context + SMMU_CB_MAIR0, SMMU_MAIR0);
	wr(smmu + context + SMMU_CB_MAIR1, 0);
	wr(smmu + context + SMMU_CB_FSR, SMMU_FSR_ALL);
	wr(smmu + context + SMMU_CB_TLBIASID, space->context);
	wr(smmu + context + SMMU_CB_TLBSYNC, 1);
	if (!wait_bits(smmu + context + SMMU_CB_TLBSTATUS, 1, 0, 100)) {
		say("%u: the SMMU does not finish a TLB sync\n", phase);
		return false;
	}
	wr(smmu + context + SMMU_CB_SCTLR, SMMU_SCTLR_ON | space->control);
	wr(smmu + SMMU_S2CR(match), space->context);
	wr(smmu + SMMU_SMR(match), smr);
	if (rd(smmu + SMMU_SMR(match)) != smr || (rd(smmu + SMMU_S2CR(match)) & 0x300ff) != space->context ||
	    !(rd(smmu + context + SMMU_CB_SCTLR) & 1) || rd(smmu + context + SMMU_CB_TTBR0) != (uint32_t)root) {
		say("%u: the SMMU did not take it: smr %08x s2cr %08x cbar %08x sctlr %08x ttbr0 %08x\n", phase,
		    rd(smmu + SMMU_SMR(match)), rd(smmu + SMMU_S2CR(match)), rd(smmu + smmu_page + SMMU_CBAR(space->context)),
		    rd(smmu + context + SMMU_CB_SCTLR), rd(smmu + context + SMMU_CB_TTBR0));
		return false;
	}
	say("%u: stream %u goes through context %u (%s), %u tables\n", phase, stream, space->context, space->name,
	    space->table_count);
	return true;
}

static void
space_off(struct gpu_space *space, uint32_t match)
{
	wr(smmu + SMMU_SMR(match), 0);
	wr(smmu + SMMU_S2CR(match), SMMU_S2CR_FAULT);
	wr(smmu + smmu_context(space) + SMMU_CB_SCTLR, 0);
}

/* ---- phase 2: the GMU's memory and firmware ----------------------------------------------------------- */

/*
 * Linux's a6xx_gmu_init for a7xx: "dummy" 16K at 0x60000000 (the firmware asks for its two
 * pages there), "debug" 28K at 0x60400000, the instruction cache 16M - 16K at 0x4000 (the firmware's
 * code blocks and the memory it asks for at 0x100000, 0x200000, 0x300000 lie in it), and a log and
 * the message table wherever: here after the dummy.
 */
#define GMU_STREAM              5
#define GMU_MATCH               1
#define GMU_ITCM_ADDRESS        0x00000000u
#define GMU_DTCM_ADDRESS        0x10004000u
#define GMU_TCM_SIZE            0x4000u
#define GMU_ICACHE_ADDRESS      0x00004000u
#define GMU_ICACHE_SIZE         (0x1000000u - 0x4000u)
#define GMU_DUMMY_ADDRESS       0x60000000u
#define GMU_DUMMY_SIZE          0x4000u
#define GMU_LOG_ADDRESS         0x60004000u
#define GMU_LOG_SIZE            0x4000u
#define GMU_HFI_ADDRESS         0x60008000u
#define GMU_HFI_SIZE            0x4000u
#define GMU_DEBUG_ADDRESS       0x60400000u
#define GMU_DEBUG_SIZE          0x7000u

static struct gpu_space gmu_space = { .name = "the GMU", .context = 1 };
static struct gpu_block gmu_icache, gmu_dummy, gmu_log, gmu_hfi, gmu_debug;
static const uint8_t *gmu_firmware;
static uint64_t gmu_firmware_size;

struct fw_block {
	uint32_t address, size, type, value;
};

static const uint8_t *
image_file(const char *name, uint64_t *size)
{
	const uint8_t *data = hakios_image_file("fw", name, size, NULL);

	if (data == NULL) {
		say("%u: no fw/%s in the small image\n", phase, name);
	}
	return data;
}

static bool
in_block(const struct gpu_block *b, uint32_t address, uint32_t size)
{
	return address >= b->address && address + size <= b->address + b->size;
}

static bool
phase_gmu_firmware(void)
{
	struct gpu_block *blocks[] = { &gmu_icache, &gmu_dummy, &gmu_debug };
	uint32_t wrong = 0, words = 0, in_memory = 0;

	if (!cx_on()) {
		return false;
	}
	gmu_firmware = image_file("gmu_gen70900.bin", &gmu_firmware_size);
	if (gmu_firmware == NULL) {
		return false;
	}
	say("2: memory for the GMU, its page tables\n");
	if (!block_new(&gmu_space, &gmu_icache, GMU_ICACHE_ADDRESS, GMU_ICACHE_SIZE, PTE_GMU) ||
	    !block_new(&gmu_space, &gmu_dummy, GMU_DUMMY_ADDRESS, GMU_DUMMY_SIZE, PTE_GMU) ||
	    !block_new(&gmu_space, &gmu_log, GMU_LOG_ADDRESS, GMU_LOG_SIZE, PTE_GMU) ||
	    !block_new(&gmu_space, &gmu_hfi, GMU_HFI_ADDRESS, GMU_HFI_SIZE, PTE_GMU) ||
	    !block_new(&gmu_space, &gmu_debug, GMU_DEBUG_ADDRESS, GMU_DEBUG_SIZE, PTE_GMU)) {
		return false;
	}

	say("2: the GMU's processor held in reset; its firmware, %llu bytes, into its memories\n", gmu_firmware_size);
	hold();
	Gw(G7_GMU_CM3_SYSRESET, 1);
	for (int pass = 0; pass < 2; pass++) {
		for (uint64_t at = 0; at + sizeof(struct fw_block) <= gmu_firmware_size;) {
			struct fw_block block;
			const uint8_t *data = gmu_firmware + at + sizeof(block);

			memcpy(&block, gmu_firmware + at, sizeof(block));
			at += sizeof(block) + block.size;
			if (at > gmu_firmware_size) {
				say("2: the file ends inside a block\n");
				return false;
			}
			if (block.size == 0) {
				continue;
			}
			if (block.address - GMU_ITCM_ADDRESS < GMU_TCM_SIZE || block.address - GMU_DTCM_ADDRESS < GMU_TCM_SIZE) {
				uint32_t reg = block.address < GMU_DTCM_ADDRESS ?
				    G7_GMU_CM3_ITCM_START + (block.address - GMU_ITCM_ADDRESS) / 4 :
				    G7_GMU_CM3_DTCM_START + (block.address - GMU_DTCM_ADDRESS) / 4;

				for (uint32_t offset = 0; offset + 4 <= block.size; offset += 4) {
					uint32_t word;

					memcpy(&word, data + offset, 4);
					if (pass == 0) {
						Gw(reg + offset / 4, word);
						words++;
					} else if (G(reg + offset / 4) != word) {
						wrong++;
					}
				}
				continue;
			}
			if (pass == 1) {
				continue;
			}
			for (unsigned i = 0; i <= sizeof(blocks) / sizeof(blocks[0]); i++) {
				if (i == sizeof(blocks) / sizeof(blocks[0])) {
					say("2: a block for %#x (%#x bytes) has no memory\n", block.address, block.size);
					return false;
				}
				if (in_block(blocks[i], block.address, block.size)) {
					memcpy((void *)(blocks[i]->memory + (block.address - blocks[i]->address)), data, block.size);
					in_memory += block.size;
					break;
				}
			}
		}
	}
	to_memory(gmu_icache.memory, gmu_icache.size);
	to_memory(gmu_dummy.memory, gmu_dummy.size);
	to_memory(gmu_debug.memory, gmu_debug.size);
	say("2: %u words through the GMU's registers (%u read back wrong), %u bytes in memory; version word %08x\n", words,
	    wrong, in_memory, G(G7_GMU_CORE_FW_VERSION));
	if (wrong) {
		return false;
	}

	say("2: SMMU context %u for the GMU's stream %u (the first SMMU writes)\n", gmu_space.context, GMU_STREAM);
	hold();
	gmu_space_on = true;
	return space_on(&gmu_space, GMU_MATCH, GMU_STREAM) && !space_faulted(&gmu_space);
}

/* ---- phase 3: the GMU started, its message queues ----------------------------------------------------- */

struct hfi_queue_header {
	uint32_t status, iova, type, size, msg_size, dropped, rx_watermark, tx_watermark, rx_request, tx_request, read_index,
	    write_index;
};
struct hfi_table_header {
	uint32_t version, size, qhdr0_offset, qhdr_size, num_queues, active_queues;
};
#define HFI_QUEUES              3
#define HFI_QUEUE_WORDS         1024

static volatile uint8_t *hfi;           /* the uncached view of the HFI block */

static volatile struct hfi_queue_header *
hfi_header(unsigned n)
{
	return (volatile struct hfi_queue_header *)(hfi + sizeof(struct hfi_table_header)) + n;
}

static volatile uint32_t *
hfi_data(unsigned n)
{
	return (volatile uint32_t *)(hfi + 4096 * (n + 1));
}

#define SCM_64                  (1ull << 30)
#define SCM_SIP                 (2ull << 24)
#define SCM_CALL(service, command) ((uint64_t)(service) << 8 | (command))
#define SCM_INTERRUPTED         1

static int32_t
scm(uint64_t function, uint64_t arguments, uint64_t first, uint64_t second, uint64_t third, uint64_t *answer)
{
	uint64_t session = 0;

	for (int i = 0; i < 100; i++) {
		register uint64_t x0 __asm__("x0") = i == 0 ? function : SCM_INTERRUPTED;
		register uint64_t x1 __asm__("x1") = arguments;
		register uint64_t x2 __asm__("x2") = first;
		register uint64_t x3 __asm__("x3") = second;
		register uint64_t x4 __asm__("x4") = third;
		register uint64_t x5 __asm__("x5") = 0;
		register uint64_t x6 __asm__("x6") = session;
		register uint64_t x7 __asm__("x7") = 0;

		__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3), "+r" (x4), "+r" (x5), "+r" (x6),
		    "+r" (x7) : : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
		session = x6;
		if (x0 != SCM_INTERRUPTED) {
			*answer = x1;
			return (int32_t)x0;
		}
	}
	return -1;
}

static void
gmu_log_tail(void)
{
	const volatile uint32_t *log = (const volatile uint32_t *)gmu_log.memory;
	uint32_t next = G(G7_GMU_GENERAL_9) & 0xffff;

	to_memory(gmu_log.memory, gmu_log.size);
	say("%u: GMU: init %08x hfi %08x g2h %08x ao %08x pwr %08x rpmh %08x log at %u\n", phase,
	    G(G7_GMU_CM3_FW_INIT_RESULT), G(G7_GMU_HFI_CTRL_STATUS), G(G7_GMU_GMU2HOST_INTR_INFO),
	    G(G7_GMU_AO_HOST_INTERRUPT_STATUS), G(G7_GMU_SPTPRAC_PWR_CLK_STATUS), G(GMU_RPMH_POWER_STATE), next);
	for (uint32_t i = next > 16 ? next - 16 : 0; i < next && i + 2 <= GMU_LOG_SIZE / 16; i += 2) {
		say("%u:   log %x %x %x %x | %x %x %x %x\n", phase, log[4 * i], log[4 * i + 1], log[4 * i + 2], log[4 * i + 3],
		    log[4 * i + 4], log[4 * i + 5], log[4 * i + 6], log[4 * i + 7]);
	}
	space_faulted(&gmu_space);
}

/*
 * a6xx_gmu_rpmh_init for a7xx: the GMU's RPMh channel told how to go to sleep and wake with the power controller (the sequence
 * is the RSC's own code), and that controller, whose own code the always-on processor has loaded, switched on.
 */
static void
rscc_setup(void)
{
	static const uint32_t sequence[] = { 0xeaaae5a0, 0xe1a1ebab, 0xa2e0a581, 0xecac82e2, 0x0020edad };
	vm_offset_t pdc = ml_io_map(PDC_PHYS, PDC_SIZE);

	Rw(G7_GPU_RSCC_RSC_STATUS0_DRV0, 1u << 24);     /* its clock gating off */
	Rw(G7_RSCC_PDC_SLAVE_ID_DRV0, 1);
	Rw(G7_RSCC_HIDDEN_TCS_CMD0_DATA, 0);
	Rw(G7_RSCC_HIDDEN_TCS_CMD0_ADDR, 0);
	Rw(G7_RSCC_HIDDEN_TCS_CMD0_DATA + 2, 0);
	Rw(G7_RSCC_HIDDEN_TCS_CMD0_ADDR + 2, 0);
	Rw(G7_RSCC_HIDDEN_TCS_CMD0_DATA + 4, 0x80000021);
	Rw(G7_RSCC_HIDDEN_TCS_CMD0_ADDR + 4, 0);
	Rw(G7_RSCC_OVERRIDE_START_ADDR, 0);
	Rw(G7_RSCC_PDC_SEQ_START_ADDR, 0x4520);
	Rw(G7_RSCC_PDC_MATCH_VALUE_LO, 0x4510);
	Rw(G7_RSCC_PDC_MATCH_VALUE_HI, 0x4514);
	for (unsigned i = 0; i < sizeof(sequence) / sizeof(sequence[0]); i++) {
		Rw(G7_RSCC_SEQ_MEM_0_DRV0_A740 + i, sequence[i]);
	}
	say("3: the power controller (PDC) switched on for the GPU\n");
	hold();
	wr(pdc + 4UL * G7_GPU_SEQ_START_ADDR, 0);
	wr(pdc + 4UL * G7_GPU_ENABLE_PDC, 0x80000001);
}

static bool
phase_gmu_start(void)
{
	uint32_t version, mask, started, result = 0;
	uint64_t answer = ~0ull;
	int32_t r;
	volatile struct hfi_table_header *table;

	if (!gmu_space_on) {
		return false;
	}
	hfi = (volatile uint8_t *)block_uncached(&gmu_hfi);
	if (hfi == NULL) {
		say("3: the HFI block is not in one piece\n");
		return false;
	}
	table = (volatile struct hfi_table_header *)hfi;
	table->version = 0;
	table->size = sizeof(struct hfi_table_header) + HFI_QUEUES * sizeof(struct hfi_queue_header);
	table->qhdr0_offset = sizeof(struct hfi_table_header) / 4;
	table->qhdr_size = sizeof(struct hfi_queue_header) / 4;
	table->num_queues = table->active_queues = HFI_QUEUES;
	for (unsigned i = 0; i < HFI_QUEUES; i++) {
		volatile struct hfi_queue_header *h = hfi_header(i);

		h->iova = GMU_HFI_ADDRESS + 4096 * (i + 1);
		h->type = 10u << 8 | i;
		h->status = 1;
		h->size = HFI_QUEUE_WORDS;
		h->msg_size = h->dropped = 0;
		h->rx_watermark = h->tx_watermark = h->rx_request = 1;
		h->tx_request = 0;
		h->read_index = h->write_index = 0;
	}
	__asm__ volatile ("dsb sy");

	rscc_setup();
	/* a7xx_cx_mem_init: TrustZone sets up the registers only it reaches: always-on, battery current limit, tsense */
	say("3: TrustZone: gpu_init_regs (always-on, bcl, tsense)\n");
	hold();
	r = scm(SCM_64 | SCM_SIP | SCM_CALL(0x28, 1), 1, 1u << 0 | 1u << 1 | 1u << 3, 0, 0, &answer);
	say("3: TrustZone returns %d (%#llx); sw fuse value %08x\n", r, answer, X(G7_CX_MISC_SW_FUSE_VALUE));

	say("3: the GMU's registers before its start (a6xx_gmu_fw_start, a7xx)\n");
	hold();
	Gw(G7_GMU_AO_HOST_INTERRUPT_CLR, 0xffffffff);
	Gw(G7_GMU_AO_HOST_INTERRUPT_MASK, 0xffffffff);
	Gw(G7_GMU_GMU2HOST_INTR_CLR, 0xffffffff);
	Gw(G7_GMU_GMU2HOST_INTR_MASK, 0xffffffff);
	Gw(GMU_CX_FALNEXT_INTF, 1);
	Gw(GMU_CX_FAL_INTF, 1);
	wr(gpu + CX_MISC_OFFSET + 4UL * G7_CX_MISC_TCM_RET_CNTL, 1);    /* its tightly coupled memories kept */
	if (R(G7_GPU_RSCC_RSC_STATUS0_DRV0) & (1u << 16)) {     /* its RPMh channel asleep: wake it (a6xx_rpmh_start) */
		Gw(G7_GMU_RSCC_CONTROL_REQ, 2);
		wait_bits(gpu + 4UL * G7_GMU_RSCC_CONTROL_ACK, 2, 2, 10);
		wait_bits(gpu + RSCC_OFFSET + 4UL * G7_RSCC_SEQ_BUSY_DRV0, ~0u, 0, 10);
		Gw(G7_GMU_RSCC_CONTROL_REQ, 0);
	}
	say("3: rscc status0 %08x seq busy %08x\n", R(G7_GPU_RSCC_RSC_STATUS0_DRV0), R(G7_RSCC_SEQ_BUSY_DRV0));
	Gw(G7_GMU_CM3_FW_INIT_RESULT, 0);
	Gw(G7_GMU_CM3_BOOT_CONFIG, 2);
	Gw(G7_GMU_HFI_QTBL_ADDR, GMU_HFI_ADDRESS);
	Gw(G7_GMU_HFI_QTBL_INFO, 1);
	Gw(G7_GMU_AHB_FENCE_RANGE_0, 1u << 31 | 0x32u << 18 | 0x8a0);
	Gw(G7_GMU_CM3_CFG, 0x4052);
	Gw(G7_GMU_GENERAL_10, 0x7090100);       /* a6xx_catalog.c, gmu_chipid */
	Gw(G7_GMU_GENERAL_8, (GMU_LOG_ADDRESS & 0xfffff000u) | (GMU_LOG_SIZE / 4096 - 1));
	for (unsigned i = 0; i < 4; i++) {
		Gw(G7_GBIF_QSB_SIDE0 + i, 0x00071620);
	}
	Gw(G7_GMU_SYS_BUS_CONFIG, 1);
	Gw(G7_GMU_ICACHE_CONFIG, 1);
	Gw(G7_GMU_DCACHE_CONFIG, 1);

	version = G(G7_GMU_CORE_FW_VERSION);
	if (version <= 0x20010004) {
		mask = 0xffffffff;
		started = 0xbabeface;
	} else {
		mask = 0x1ff;
		started = 0x100;
	}
	say("3: the GMU's processor out of reset (firmware %08x)\n", version);
	hold();
	Gw(G7_GMU_CM3_SYSRESET, 1);
	Gw(G7_GMU_GENERAL_9, 0);
	gmu_runs = true;
	Gw(G7_GMU_CM3_SYSRESET, 0);
	for (int i = 0; i < 1000 && (result & mask) != started; i++) {
		sleep_us(100);
		result = G(G7_GMU_CM3_FW_INIT_RESULT);
	}
	if ((result & mask) != started) {
		say("3: the GMU's firmware does not come up (init result %08x)\n", result);
		gmu_log_tail();
		return false;
	}
	say("3: THE GMU'S FIRMWARE RUNS (init result %08x)\n", result);
	{
		uint32_t before = G(G7_GMU_ALWAYS_ON_COUNTER_L);

		sleep_ms(10);
		say("3: the GMU's crystal counter: %u ticks in about 10 ms (19.2 MHz: 192000)\n", G(G7_GMU_ALWAYS_ON_COUNTER_L) - before);
	}

	Gw(G7_GMU_HFI_CTRL_INIT, 1);
	if (!wait_bits(gpu + 4UL * G7_GMU_HFI_CTRL_STATUS, 1, 1, 1000)) {
		say("3: the GMU does not start its message queues\n");
		gmu_log_tail();
		return false;
	}
	say("3: THE GMU'S MESSAGE QUEUES ARE UP (hfi status %08x)\n", G(G7_GMU_HFI_CTRL_STATUS));
	return !space_faulted(&gmu_space);
}

/* ---- phase 4: the GMU's tables, and the 3D core's power ----------------------------------------------- */

#define HFI_MSG_BW_TABLE        3
#define HFI_MSG_PERF_TABLE      4
#define HFI_MSG_START           10
#define HFI_MSG_CORE_FW_START   14
#define HFI_MSG_GX_BW_PERF_VOTE 30
#define HFI_MSG_PREPARE_SLUMBER 33
#define HFI_F2H_ERROR           100

static uint32_t hfi_seqnum;

/* everything waiting in a queue of the GMU's; true if the answer to `seqnum` was among it */
static bool
hfi_receive(unsigned which, uint32_t seqnum, uint32_t *error)
{
	volatile struct hfi_queue_header *h = hfi_header(which);
	volatile uint32_t *data = hfi_data(which);
	bool answered = false;

	while (h->read_index != h->write_index) {
		uint32_t message[8] = { 0 }, at = h->read_index % HFI_QUEUE_WORDS, words = data[at] >> 8 & 0xff;

		for (uint32_t i = 0; i < words; i++) {
			if (i < 8) {
				message[i] = data[at];
			}
			at = (at + 1) % HFI_QUEUE_WORDS;
		}
		h->read_index = (at + 3) / 4 * 4 % HFI_QUEUE_WORDS;
		if ((message[0] >> 16 & 0xf) == 1 && (message[1] >> 20) == seqnum) {
			*error = message[2];
			answered = true;
		} else if ((message[0] & 0xff) == HFI_F2H_ERROR) {
			say("%u: THE GMU REPORTS AN ERROR: %08x %08x %08x %08x\n", phase, message[1], message[2], message[3],
			    message[4]);
		} else {
			say("%u: the GMU says (queue %u, %u words): %08x %08x %08x %08x\n", phase, which, words, message[0],
			    message[1], message[2], message[3]);
		}
		if (words == 0) {
			break;
		}
	}
	return answered;
}

static bool hfi_quiet;                  /* the governor's speed votes, many a second: not each said */

static bool
hfi_send(const char *what, uint32_t id, uint32_t *message, uint32_t words)
{
	volatile struct hfi_queue_header *h = hfi_header(0);
	volatile uint32_t *data = hfi_data(0);
	uint32_t at = h->write_index % HFI_QUEUE_WORDS, seqnum = ++hfi_seqnum % 0xfff, error = 0;
	bool answered = false;

	message[0] = seqnum << 20 | words << 8 | id;
	if (!hfi_quiet) {
		say("%u: to the GMU: %s (message %u, %u words)\n", phase, what, id, words);
	}
	for (uint32_t i = 0; i < (words + 3) / 4 * 4; i++) {
		data[at] = i < words ? message[i] : 0xfafafafa;
		at = (at + 1) % HFI_QUEUE_WORDS;
	}
	__asm__ volatile ("dsb sy");
	h->write_index = at;
	__asm__ volatile ("dsb sy");
	Gw(G7_GMU_HOST2GMU_INTR_SET, 1);
	for (int i = 0; i < 10000 && !answered; i++) {
		sleep_us(100);
		if (G(G7_GMU_GMU2HOST_INTR_INFO) & 1) {
			Gw(G7_GMU_GMU2HOST_INTR_CLR, 1);
			answered = hfi_receive(1, seqnum, &error);
		}
	}
	hfi_receive(2, ~0u, &error);
	if (!answered || error != 0) {
		say("%u: the GMU %s (%#x) to %s\n", phase, answered ? "says no" : "does not answer", error, what);
		gmu_log_tail();
		return false;
	}
	return true;
}

/* dt: aop_cmd_db_region: the boot loader's list of what RPMh can switch (drivers/soc/qcom/cmd-db.c) */
struct cmd_db_slave {
	uint16_t id, header_offset, data_offset, count, version, reserved[3];
};
struct cmd_db_header {
	uint32_t version;
	uint8_t magic[4];
	struct cmd_db_slave slave[8];
	uint32_t checksum, reserved;
	uint8_t data[];
};
struct cmd_db_entry {
	char id[8];
	uint32_t priority[2];
	uint32_t address;
	uint16_t length, offset;
};

static const struct cmd_db_header *cmd_db;

/*
 * cmd_db_read_addr and cmd_db_read_aux_data in one: the resource's address (0 if cmd-db lacks it), and where its
 * auxiliary data lies and how long it is (rsc_offset: the slave's data_offset plus the entry's offset). For a rail
 * (gfx.lvl and the like) that data is its list of levels; for a bus clock manager (SH0, MC0, ACV) it is
 * struct bcm_db {le32 unit, le16 width, u8 vcd, u8 reserved}, which a6xx_gmu_rpmh_bw_votes_init turns into votes.
 */
static uint32_t
rpmh_entry(const char *name, const uint8_t **aux, unsigned *aux_length)
{
	char id[8] = { 0 };

	*aux = NULL;
	*aux_length = 0;
	if (cmd_db == NULL) {
		cmd_db = (const struct cmd_db_header *)ml_io_map_wcomb(CMD_DB_PHYS, CMD_DB_SIZE);
	}
	if (cmd_db->magic[0] != 0xdb || cmd_db->magic[1] != 0x30 || cmd_db->magic[2] != 0x03 || cmd_db->magic[3] != 0x0c) {
		return 0;
	}
	strlcpy(id, name, sizeof(id));
	for (unsigned s = 0; s < 8; s++) {
		const struct cmd_db_slave *slave = &cmd_db->slave[s];
		const struct cmd_db_entry *entry = (const struct cmd_db_entry *)(cmd_db->data + slave->header_offset);

		if (slave->id == 0 || slave->count > 512) {
			continue;
		}
		for (unsigned i = 0; i < slave->count; i++) {
			if (memcmp(entry[i].id, id, sizeof(id)) != 0) {
				continue;
			}
			*aux = cmd_db->data + slave->data_offset + entry[i].offset;
			*aux_length = entry[i].length;
			return entry[i].address;
		}
	}
	return 0;
}

static uint32_t
rpmh_resource(const char *name, uint16_t *levels, unsigned *level_count)
{
	const uint8_t *data;
	unsigned length;
	uint32_t address = rpmh_entry(name, &data, &length);

	if (level_count != NULL) {
		*level_count = 0;
	}
	for (unsigned l = 0; address != 0 && levels != NULL && l < length / 2u && l < 16; l++) {
		levels[l] = (uint16_t)(data[2 * l] | data[2 * l + 1] << 8);
		if (l > 0 && levels[l] == 0) {
			break;
		}
		*level_count = l + 1;
	}
	return address;
}

/* a6xx_gmu_rpmh_arc_index: the first level at least `level` (or the highest) */
static unsigned
arc_index(const uint16_t *list, unsigned count, uint32_t level)
{
	for (unsigned i = 0; i < count; i++) {
		if (list[i] >= level) {
			return i;
		}
	}
	return count ? count - 1 : 0;
}

/* a6xx_gmu_rpmh_arc_votes_init: the rail's level, its index, and the index of the secondary rail's level */
static uint32_t
arc_vote(uint32_t level, const uint16_t *pri, unsigned pri_count, const uint16_t *sec, unsigned sec_count)
{
	unsigned p = arc_index(pri, pri_count, level), s = arc_index(sec, sec_count, pri[p]);

	return (uint32_t)pri[p] << 16 | s << 8 | p;
}

/*
 * The speeds of the 3D core: the live device tree's qcom,gpu-pwrlevels-0, twelve from 231 to 903 MHz, each with its RPMh level and
 * its qcom,bus-freq (an index in qcom,bus-table-ddr, below), after "off". The tree has other sets for other bins of the chip,
 * which reach further or ask for less; this one is taken whatever the bin (reading the fuse is not needed for it, and on
 * the Xiaomi it stopped the phone).
 */
struct gpu_speed {
	uint32_t hz, level, bus;
};
static const struct gpu_speed gpu_speeds[] = { { 0, 0, 0 }, { 231000000, 0x34, 1 }, { 310000000, 0x38, 1 }, { 366000000, 0x3c, 3 },
	{ 422000000, 0x40, 5 }, { 500000000, 0x50, 5 }, { 578000000, 0x80, 5 }, { 629000000, 0x90, 6 }, { 680000000, 0xc0, 7 },
	{ 720000000, 0xe0, 7 }, { 770000000, 0x100, 7 }, { 834000000, 0x140, 8 }, { 903000000, 0x180, 9 } };
#define GPU_SPEEDS              ((uint32_t)(sizeof(gpu_speeds) / sizeof(gpu_speeds[0])))
#define GPU_SPEEDS_MAX          16              /* a6xx_hfi_msg_perf_table's gx_votes[16] */
_Static_assert(sizeof(gpu_speeds) / sizeof(gpu_speeds[0]) <= GPU_SPEEDS_MAX, "the GMU's table has 16 speeds");
/* the highest speed used: boot-arg gpu7_speed=N, an index in gpu_speeds (default 8: 680 MHz; 1: 231 MHz) */
static TUNABLE(uint32_t, gpu_speed_index, "gpu7_speed", 8);
static const struct {
	uint32_t hz, level;
} gmu_speeds[] = { { 0, 0 }, { 260000000, 0x40 }, { 625000000, 0x80 } };       /* dt qcom,gmu-freq-table */
#define GMU_SPEEDS              ((uint32_t)(sizeof(gmu_speeds) / sizeof(gmu_speeds[0])))

/*
 * The GMU's bus table (struct a6xx_hfi_msg_bw_table, the same for gen8 in KGSL's hfi_bwtable_cmd): header,
 * bw_level_num, cnoc_cmds_num, ddr_cmds_num, cnoc_wait_bitmask, ddr_wait_bitmask, cnoc_cmds_addrs[6],
 * cnoc_cmds_data[2][6], ddr_cmds_addrs[8], ddr_cmds_data[16][8]: 160 words.
 */
#define BW_LEVELS_MAX           16
#define BW_CNOC_ADDRS           6
#define BW_CNOC_DATA            12              /* [level][cmd] at 12 + 6 level + cmd */
#define BW_DDR_ADDRS            24
#define BW_DDR_DATA             32              /* [level][cmd] at 32 + 8 level + cmd */
#define BW_WORDS                (BW_DDR_DATA + 8 * BW_LEVELS_MAX)
/* include/soc/qcom/tcs.h: commit (30), valid (29), vote x (27:14), vote y (13:0) */
#define BCM_TCS_CMD(commit, valid, x, y) \
	((uint32_t)(commit) << 30 | (uint32_t)(valid) << 29 | ((uint32_t)(x) & 0x3fff) << 14 | ((uint32_t)(y) & 0x3fff))

/* dt qcom,bus-table-ddr: the memory bandwidths a pwrlevel's qcom,bus-freq points at, in KB/s; 0 is "off" */
static const uint32_t ddr_kbps[] = { 0, 2136718, 3000000, 6074218, 6671875, 8171875, 10687500, 12449218, 14398437, 16500000 };
_Static_assert(sizeof(ddr_kbps) / sizeof(ddr_kbps[0]) <= BW_LEVELS_MAX, "the GMU's bus table has 16 levels");

/*
 * a6xx_catalog.c, chip 0x43051401: the bus clock managers the GMU votes on for the 3D core's memory traffic. SH0 (the
 * shared hub) and MC0 (the memory controller) by bandwidth over their bus width; ACV a fixed vote, with its perfmode
 * bit from 10687500 KB/s (bus level 6) up.
 */
static const struct {
	const char *name;
	uint32_t buswidth;
	bool fixed;
	uint32_t perfmode, perfmode_kbps;
} gpu_bcms[] = { { "SH0", 16, false, 0, 0 }, { "MC0", 4, false, 0, 0 }, { "ACV", 0, true, 1u << 2, 10687500 } };
#define GPU_BCMS                (sizeof(gpu_bcms) / sizeof(gpu_bcms[0]))

/* boot-arg gpu7_bw=0: the single "off" level of before, so the GMU never votes memory bandwidth (A/B) */
static TUNABLE(uint32_t, gpu_bw_on, "gpu7_bw", 1);
static uint32_t bus_levels = 1;                 /* the levels the GMU's bus table has; 1: every bw index is 0 */

/* the bw index a GX_BW_PERF_VOTE carries with gpu_speeds[speed]: its pwrlevel's qcom,bus-freq, if the table has it */
static uint32_t
gpu_bus_index(uint32_t speed)
{
	uint32_t index = speed < GPU_SPEEDS && gpu_speeds[speed].bus < bus_levels ? gpu_speeds[speed].bus : 0;
	uint64_t share;

	if (index == 0) {
		return 0;
	}
	/* from the A750 on, a quarter of it asked for on the average as well: 16 bits of the most there is, and a bit to say so */
	share = (uint64_t)ddr_kbps[index] * 25 / 100 * 0xfffe / ddr_kbps[bus_levels - 1];
	share = share < 1 ? 1 : share > 0xfffe ? 0xfffe : share;
	return index | (uint32_t)share << 16 | 1u << 8;
}

/*
 * a6xx_hfi_send_bw_table's message: a6xx_gmu_rpmh_bw_votes_init's votes for each of qcom,bus-table-ddr's levels, laid
 * out by a6xx_generate_bw_table. Each BCM's vote is the bandwidth times cmd-db's width for it over the catalog's bus
 * width, in bytes a second over cmd-db's unit; x and y alike on a7xx and a8xx; commit on the last BCM of each virtual
 * clock domain; "off" (bandwidth 0) valid nowhere. CN0, the configuration bus, as before: off, or on with 1.
 * Without the BCMs' data in cmd-db, or with gpu7_bw=0, the single "off" level of before (a740_build_bw_table).
 */
static bool
bus_table_fill(uint32_t *bw)
{
	const uint8_t *aux[GPU_BCMS];
	unsigned aux_length[GPU_BCMS], levels = gpu_bw_on ? sizeof(ddr_kbps) / sizeof(ddr_kbps[0]) : 1;
	uint32_t unit[GPU_BCMS] = { 0 }, width[GPU_BCMS] = { 0 }, vcd[GPU_BCMS] = { 0 };

	bzero(bw, BW_WORDS * 4);
	bw[2] = 1;                              /* cnoc commands */
	bw[3] = GPU_BCMS;                       /* ddr commands */
	bw[4] = 1;                              /* cnoc wait mask: CN0 commits */
	bw[BW_CNOC_ADDRS] = rpmh_resource("CN0", NULL, NULL);
	bw[BW_CNOC_DATA] = BCM_TCS_CMD(1, 0, 0, 0);
	bw[BW_CNOC_DATA + 6] = BCM_TCS_CMD(1, 1, 0, 1);
	for (unsigned j = 0; j < GPU_BCMS; j++) {
		bw[BW_DDR_ADDRS + j] = rpmh_entry(gpu_bcms[j].name, &aux[j], &aux_length[j]);
		if (bw[BW_DDR_ADDRS + j] != 0 && aux_length[j] >= 8) {
			unit[j] = aux[j][0] | aux[j][1] << 8 | aux[j][2] << 16 | (uint32_t)aux[j][3] << 24;
			width[j] = aux[j][4] | aux[j][5] << 8;
			vcd[j] = aux[j][6];
		}
		if (aux_length[j] < 8 || (!gpu_bcms[j].fixed && unit[j] == 0)) {
			levels = 1;
		}
	}
	say("4: bus: CN0 %#x SH0 %#x MC0 %#x ACV %#x; cmd-db unit/width/vcd: SH0 %u/%u/%u MC0 %u/%u/%u ACV %u/%u/%u\n",
	    bw[BW_CNOC_ADDRS], bw[BW_DDR_ADDRS], bw[BW_DDR_ADDRS + 1], bw[BW_DDR_ADDRS + 2], unit[0], width[0], vcd[0],
	    unit[1], width[1], vcd[1], unit[2], width[2], vcd[2]);
	if (!bw[BW_CNOC_ADDRS] || !bw[BW_DDR_ADDRS] || !bw[BW_DDR_ADDRS + 1] || !bw[BW_DDR_ADDRS + 2]) {
		return false;
	}

	if (levels == 1) {
		bw[1] = 1;
		bw[5] = 7;                      /* ddr wait mask */
		for (unsigned j = 0; j < GPU_BCMS; j++) {
			bw[BW_DDR_DATA + j] = BCM_TCS_CMD(1, 0, 0, 0);
		}
		bus_levels = 1;
		say("4: bus table: the one \"off\" level (%s)\n", gpu_bw_on ? "cmd-db lacks the BCMs' data" : "gpu7_bw=0");
		return true;
	}

	for (unsigned i = 0; i < levels; i++) {
		uint32_t *data = &bw[BW_DDR_DATA + 8 * i];

		for (unsigned j = 0; j < GPU_BCMS; j++) {
			bool commit = j == GPU_BCMS - 1 || vcd[j] != vcd[j + 1];
			uint64_t peak;
			uint32_t vote;

			if (ddr_kbps[i] == 0) {
				data[j] = BCM_TCS_CMD(commit, 0, 0, 0);
			} else if (gpu_bcms[j].fixed) {
				/* a7xx and a8xx vote perfmode only from perfmode_bw up (a6xx on every valid level) */
				data[j] = BCM_TCS_CMD(commit, 1, 0,
				    gpu_bcms[j].perfmode_kbps && ddr_kbps[i] >= gpu_bcms[j].perfmode_kbps ? gpu_bcms[j].perfmode : 0);
			} else {
				peak = (uint64_t)ddr_kbps[i] * width[j] / gpu_bcms[j].buswidth;
				peak = peak * 1000 / unit[j];   /* KB/s to bytes a second, then to the BCM's unit */
				vote = (uint32_t)(peak < 1 ? 1 : peak > 0x3fff ? 0x3fff : peak);
				data[j] = BCM_TCS_CMD(commit, 1, vote, vote);
			}
		}
		say("4: bus level %2u: %8u KB/s: SH0 %08x MC0 %08x ACV %08x\n", i, ddr_kbps[i], data[0], data[1], data[2]);
	}
	/* a6xx_generate_bw_table: wait for each BCM whose "off" command commits */
	bw[5] = 0;
	for (unsigned j = 0; j < GPU_BCMS; j++) {
		if (bw[BW_DDR_DATA + j] & BCM_TCS_CMD(1, 0, 0, 0)) {
			bw[5] |= 1u << j;
		}
	}
	bw[1] = levels;
	bus_levels = levels;
	say("4: bus table: %u levels, ddr wait mask %#x\n", levels, bw[5]);
	return true;
}

static bool
phase_core_power(void)
{
	static uint32_t perf[3 + 3 * GPU_SPEEDS_MAX + 2 * 4];   /* struct a6xx_hfi_msg_perf_table */
	static uint32_t bw[BW_WORDS];
	uint32_t empty[2] = { 0, 0 }, vote[4] = { 0 }, granted = 0;
	uint16_t gfx[16], mx[16], cx[16], gmxc[16];
	unsigned gfx_n, mx_n, cx_n, gmxc_n;

	if (!gmu_runs) {
		return false;
	}
	if (!rpmh_resource("gfx.lvl", gfx, &gfx_n) || !rpmh_resource("mx.lvl", mx, &mx_n) ||
	    !rpmh_resource("cx.lvl", cx, &cx_n)) {
		say("4: RPMh's list lacks a rail\n");
		return false;
	}
	if (!rpmh_resource("gmxc.lvl", gmxc, &gmxc_n)) {
		memcpy(gmxc, mx, sizeof(mx));
		gmxc_n = mx_n;
	}
	say("4: rails: gfx %u levels (top %u), mx %u, cx %u, gmxc %u\n", gfx_n, gfx_n ? gfx[gfx_n - 1] : 0, mx_n, cx_n, gmxc_n);

	/* a6xx_hfi_send_perf_table: 16 places for speeds {vote, adaptive clock (none), kHz}, then 4 for the GMU's {vote, kHz} */
	bzero(perf, sizeof(perf));
	perf[1] = GPU_SPEEDS;
	perf[2] = GMU_SPEEDS;
	for (unsigned i = 0; i < GPU_SPEEDS; i++) {
		perf[3 + 3 * i] = arc_vote(gpu_speeds[i].level, gfx, gfx_n, gmxc, gmxc_n);
		perf[3 + 3 * i + 1] = 0xffffffff;
		perf[3 + 3 * i + 2] = gpu_speeds[i].hz / 1000;
	}
	for (unsigned i = 0; i < GMU_SPEEDS; i++) {
		perf[3 + 3 * GPU_SPEEDS_MAX + 2 * i] = arc_vote(gmu_speeds[i].level, cx, cx_n, mx, mx_n);
		perf[3 + 3 * GPU_SPEEDS_MAX + 2 * i + 1] = gmu_speeds[i].hz / 1000;
	}
	say("4: votes: gpu %08x %08x .. %08x, gmu %08x %08x\n", perf[3], perf[6], perf[3 + 3 * (GPU_SPEEDS - 1)],
	    perf[3 + 3 * GPU_SPEEDS_MAX + 2], perf[3 + 3 * GPU_SPEEDS_MAX + 4]);
	/* (a level the rail does not reach is taken as its highest: a speed that wants more than that is not to be asked for) */
	if (gfx_n == 0 || gfx[gfx_n - 1] < gpu_speeds[gpu_speed_index >= 1 && gpu_speed_index < GPU_SPEEDS ? gpu_speed_index : 1].level) {
		say("4: the gfx rail does not reach the highest speed's level\n");
		return false;
	}

	/*
	 * The bus table: one level per entry of qcom,bus-table-ddr, SH0, MC0, ACV for memory, CN0 for the
	 * configuration bus (bus_table_fill).
	 */
	if (!bus_table_fill(bw)) {
		return false;
	}

	if (!hfi_send("the table of speeds", HFI_MSG_PERF_TABLE, perf, sizeof(perf) / 4) ||
	    !hfi_send("the table of bus votes", HFI_MSG_BW_TABLE, bw, BW_WORDS) ||
	    !hfi_send("core firmware start", HFI_MSG_CORE_FW_START, empty, 2) ||
	    !hfi_send("start", HFI_MSG_START, empty, 1)) {
		return false;
	}
	say("4: THE GMU HAS ITS TABLES\n");
	/* a6xx_gmu_set_initial_freq: {header, blocking, speed, bus level and share} (a6xx_hfi_gx_bw_perf_vote_cmd) */
	vote[1] = 1;                            /* blocking */
	vote[2] = gpu_speed_index >= 1 && gpu_speed_index < GPU_SPEEDS ? gpu_speed_index : 1;
	vote[3] = gpu_bus_index(vote[2]);
	say("4: the 3D core at %u MHz (speed %u), bus level %u (%u KB/s)\n", gpu_speeds[vote[2]].hz / 1000000, vote[2],
	    vote[3] & 0xff, ddr_kbps[vote[3] & 0xff]);
	if (!hfi_send("the speed wanted", HFI_MSG_GX_BW_PERF_VOTE, vote, 4)) {
		return false;
	}

	say("4: asking the GMU for the 3D core (OOB GPU set)\n");
	hold();
	core_powered = true;
	Gw(G7_GMU_HOST2GMU_INTR_SET, 1u << 30);
	for (int i = 0; i < 10000 && !(granted & 1u << 31); i++) {
		sleep_us(100);
		granted = G(G7_GMU_GMU2HOST_INTR_INFO);
	}
	Gw(G7_GMU_GMU2HOST_INTR_CLR, 1u << 31);
	say("4: g2h %08x, gx gdsc %08x, pwr clk %08x, rpmh state %08x\n", granted, rd(gpu + GX_GDSCR_OFFSET),
	    G(G7_GMU_SPTPRAC_PWR_CLK_STATUS), G(GMU_RPMH_POWER_STATE));
	if (!(granted & 1u << 31)) {
		say("4: the GMU does not grant the 3D core\n");
		gmu_log_tail();
		return false;
	}
	say("4: the 3D core: rbbm status %08x int %08x, cp rb base %08x\n", G(G7_RBBM_STATUS), G(G7_RBBM_INT_0_STATUS),
	    G(G7_CP_RB_BASE));
	say("4: THE 3D CORE HAS POWER AND ANSWERS\n");
	return !space_faulted(&gmu_space);
}

/* ---- phase 5: the 3D core's memory, microcode, registers; its command processor started ---------------- */

/*
 * a6xx_gpu.c hw_init for the A750, in its order, for one ring. The core's addresses below DADA_ADDRESSES_START are constants of
 * ours; GMEM is at 16 MB in every address space (UCHE_GMEM_RANGE_MIN), 3 MB of it, so nothing of ours goes there.
 */
#define CORE_STREAM             0
#define CORE_MATCH              0
#define CORE_LPAC_STREAM        1
#define CORE_LPAC_MATCH         2
#define CORE_RING_ADDRESS       0x02000000u
#define CORE_RING_SIZE          0x8000u
#define CORE_SQE_ADDRESS        0x02100000u
#define CORE_SCRATCH_ADDRESS    0x02300000u     /* +0 rptr shadow, +0x40 the BV pipe's, +0x100 fences, +0x1000 tests */
#define CORE_SCRATCH_SIZE       0x4000u
#define CORE_PWRUP_ADDRESS      0x02400000u
#define CORE_PWRUP_SIZE         0x4000u
#define GMEM_RANGE_MIN          0x1000000ull
#define GMEM_SIZE               0x300000ull
#define UCHE_TRAP_BASE          0x1fffffffff000ull
#define RING_WORDS              (CORE_RING_SIZE / 4)

#define PIPE_NONE               0
#define PIPE_BR                 1
#define PIPE_BV                 2

/* pm4 opcodes (adreno_pm4.xml) */
#define CP_NOP                  0x10
#define CP_THREAD_CONTROL       0x17
#define CP_WAIT_FOR_IDLE        0x26
#define CP_MEM_WRITE            0x3d
#define CP_ME_INIT              0x48
#define CP_SET_SECURE_MODE      0x66

static struct gpu_space core_space = { .name = "the 3D core", .context = 0, .control = 1u << 8 /* serve after fault */ };
static struct gpu_block core_ring, core_sqe, core_scratch, core_pwrup;
static bool core_space_on, core_runs, zap_loaded;
static uint32_t ring_at;
/*
 * What the command processor may not touch on a client's behalf (a6xx_catalog.c, a730_protect): from a register on so many more,
 * not at all, or read only. Two of the 48 places are left as they are; the last one's reach is everything after it.
 */
#define NO(reg, more)           (1u << 31 | (uint32_t)(more) << 18 | (reg))
#define READ(reg, more)         ((uint32_t)(more) << 18 | (reg))
#define PROTECT_PLACES          48
static const uint32_t protect[] = { READ(0x00000, 0x04ff), READ(0x0050b, 0x0058), NO(0x0050e, 0), NO(0x00510, 0), NO(0x00534, 0),
	READ(0x005fb, 0x009d), NO(0x00699, 0x01e9), NO(0x008a0, 0x0008), NO(0x008ab, 0x0024), NO(0x008de, 0x0001),
	READ(0x008e7, 0x014b), NO(0x00900, 0x004d), NO(0x0098d, 0x00b2), NO(0x00a41, 0x01be), NO(0x00df0, 0x0001), NO(0x00e01, 0),
	NO(0x00e07, 0x0008), NO(0x03c00, 0x00c3), READ(0x03cc4, 0x1fff), NO(0x08630, 0x01cf), NO(0x08e00, 0), NO(0x08e08, 0),
	NO(0x08e50, 0x001f), NO(0x08e80, 0x0280), NO(0x09624, 0x01db), NO(0x09e40, 0), NO(0x09e64, 0x000d), NO(0x09e78, 0x0187),
	NO(0x0a630, 0x01cf), NO(0x0ae02, 0), NO(0x0ae50, 0x000f), NO(0x0ae66, 0x0003), NO(0x0ae6f, 0x0003), NO(0x0b604, 0x0003),
	NO(0x0ec00, 0x0fff), READ(0x0fc00, 0x1fff), NO(0x18400, 0x0053), READ(0x18454, 0x0004), NO(0x18459, 0x1fff),
	NO(0x1a459, 0x1fff), NO(0x1c459, 0x1fff), NO(0x1f400, 0x0443), READ(0x1f844, 0x007b), NO(0x1f860, 0), NO(0x1f878, 0x002a),
	0, 0, NO(0x1f8c0, 0) };
_Static_assert(sizeof(protect) / sizeof(protect[0]) == PROTECT_PLACES, "one for each place");

static void
aperture(uint32_t pipe)
{
	Gw(G7_CP_APERTURE_CNTL_HOST, pipe << 12);
}

static void
Gw64(uint32_t reg, uint64_t value)
{
	Gw(reg, (uint32_t)value);
	Gw(reg + 1, (uint32_t)(value >> 32));
}

static uint32_t
odd_parity(uint32_t v)
{
	return 0x9669 >> (0xf & (v ^ v >> 4 ^ v >> 8 ^ v >> 12 ^ v >> 16 ^ v >> 20 ^ v >> 24 ^ v >> 28)) & 1;
}

static void
ring(uint32_t word)
{
	((volatile uint32_t *)core_ring.memory)[ring_at] = word;
	ring_at = (ring_at + 1) % RING_WORDS;
}

static void
ring_command(uint32_t opcode, uint32_t words)
{
	ring(7u << 28 | words | odd_parity(words) << 15 | opcode << 16 | odd_parity(opcode) << 23);
}

/* what is in the ring to the core, and wait until it has read all of it and rests (a8xx_flush, a8xx_idle) */
static bool
ring_run(const char *what)
{
	uint32_t rptr = ~0u, status = ~0u;

	to_memory(core_ring.memory, core_ring.size);
	say("%u: the 3D core is to %s (ring up to %u)\n", phase, what, ring_at);
	hold();
	Gw(G7_CP_RB_WPTR, ring_at);
	for (int i = 0; i < 20000; i++) {
		sleep_us(100);
		rptr = G(G7_CP_RB_RPTR);
		status = G(G7_RBBM_STATUS);
		if (rptr == ring_at && !(status & ~1u)) {
			break;
		}
	}
	if (rptr == ring_at && !(status & ~1u) && !space_faulted(&core_space)) {
		say("%u: done (rptr %u, status %08x)\n", phase, rptr, status);
		return true;
	}
	say("%u: the 3D core does not get through: rptr %u of %u, status %08x, int %08x; BR: hw fault %08x int %08x prot %08x; "
	    "BV: hw fault %08x prot %08x\n", phase, rptr, ring_at, status, G(G7_RBBM_INT_0_STATUS), G(G7_CP_HW_FAULT),
	    G(G7_CP_INTERRUPT_STATUS), G(G7_CP_PROTECT_STATUS), G(G7_CP_BV_HW_FAULT), G(G7_CP_BV_PROTECT_STATUS));
	space_faulted(&core_space);
	return false;
}

static bool core_hw_start(void);

static bool
phase_core_start(void)
{
	const uint8_t *sqe;
	uint64_t sqe_size = 0;

	if (!core_powered) {
		return false;
	}
	sqe = image_file("gen70900_sqe.fw", &sqe_size);
	if (sqe == NULL || sqe_size < 8) {
		return false;
	}
	say("5: the 3D core's memory: ring, SQE (%llu), scratch, power-up list\n", sqe_size);
	if (!block_new(&core_space, &core_ring, CORE_RING_ADDRESS, CORE_RING_SIZE, PTE_CORE) ||
	    !block_new(&core_space, &core_sqe, CORE_SQE_ADDRESS, (uint32_t)sqe_size - 4, PTE_CORE | PTE_READ_ONLY) ||
	    !block_new(&core_space, &core_scratch, CORE_SCRATCH_ADDRESS, CORE_SCRATCH_SIZE, PTE_CORE) ||
	    !block_new(&core_space, &core_pwrup, CORE_PWRUP_ADDRESS, CORE_PWRUP_SIZE, PTE_CORE)) {
		return false;
	}
	memcpy((void *)core_sqe.memory, sqe + 4, sqe_size - 4);         /* adreno_fw_create_bo: past the first word */
	to_memory(core_sqe.memory, core_sqe.size);

	say("5: SMMU context 0 for the core's streams 0 and 1\n");
	hold();
	core_space_on = true;
	if (!space_on(&core_space, CORE_MATCH, CORE_STREAM)) {
		return false;
	}
	wr(smmu + SMMU_S2CR(CORE_LPAC_MATCH), core_space.context);
	wr(smmu + SMMU_SMR(CORE_LPAC_MATCH), SMMU_SMR_VALID | CORE_LPAC_STREAM);

	return core_hw_start();
}

/* The 3D core's clock gating, as a6xx_set_hwcg does it for a chip whose list of it is in the chip (boot-arg gpu7_cg=0: left off) */
static TUNABLE(uint32_t, gpu_clock_gating, "gpu7_cg", 1);

static void
clock_gating_on(void)
{
	if (!gpu_clock_gating) {
		return;
	}
	Gw(G7_GPU_GMU_AO_GMU_CGC_MODE_CNTL, 0x00020202);
	Gw(G7_GPU_GMU_AO_GMU_CGC_DELAY_CNTL, 0x10111);
	Gw(G7_GPU_GMU_AO_GMU_CGC_HYST_CNTL, 0x5555);
	Gw(G7_RBBM_CLOCK_CNTL_GLOBAL, 1);
	Gw(G7_RBBM_CGC_GLOBAL_LOAD_CMD, 1);
	Gw(G7_RBBM_CGC_P2S_TRIG_CMD, 1);
	for (int i = 0; i < 100 && !(G(G7_RBBM_CGC_P2S_STATUS) & 1); i++) {
		sleep_us(10);
	}
	if (!(G(G7_RBBM_CGC_P2S_STATUS) & 1)) {
		say("clock gating: its list was not taken (status %08x): off again\n", G(G7_RBBM_CGC_P2S_STATUS));
		Gw(G7_RBBM_CGC_GLOBAL_LOAD_CMD, 0);
		return;
	}
	Gw(G7_RBBM_CLOCK_CNTL_GLOBAL, 0);
}

/*
 * (12377) phase 5's registers, the command processor started and CP_ME_INIT: at the phase, and again after a reset
 * (gen7_gpu_recover), with the memory and the SMMU context phase 5 made.
 */
static bool
core_hw_start(void)
{
	say("5: the core's registers (a6xx hw_init for the A750)\n");
	hold();
	aperture(PIPE_NONE);
	Gw(G7_GBIF_HALT, 0);
	(void)G(G7_GBIF_HALT);
	Gw(G7_RBBM_GBIF_HALT, 0);
	(void)G(G7_RBBM_GBIF_HALT);
	Gw(G7_RBBM_SECVID_TSB_CNTL, 0);
	Gw64(G7_RBBM_SECVID_TSB_TRUSTED_BASE, 0);
	Gw(G7_RBBM_SECVID_TSB_TRUSTED_SIZE, 0);
	clock_gating_on();
	Gw(G7_RBBM_GBIF_CLIENT_QOS_CNTL, 0x02120212);
	Gw(G7_UCHE_GBIF_GX_CONFIG, 0x010240e0);
	Gw(G7_RBBM_PERFCTR_GPU_BUSY_MASKED, 0xffffffff);
	Gw64(G7_UCHE_TRAP_BASE, UCHE_TRAP_BASE);
	Gw64(G7_UCHE_WRITE_THRU_BASE, UCHE_TRAP_BASE);
	Gw64(G7_UCHE_GMEM_RANGE_MIN, GMEM_RANGE_MIN);
	Gw64(G7_UCHE_GMEM_RANGE_MAX, GMEM_RANGE_MIN + GMEM_SIZE - 1);
	Gw(G7_UCHE_CACHE_WAYS, 1u << 23);
	Gw(G7_CP_AHB_CNTL, 1);
	Gw(G7_RBBM_PERFCTR_CNTL, 1);
	Gw(G7_CP_PERFCTR_CP_SEL(0), 0);         /* always counting */
	/* a6xx_set_ubwc_config with ubwc_config.c's sm8650: UBWC 4, highest bank bit 16 (16 - 13 = 3), swizzling levels 2 and 3, macrotiles */
	Gw(G7_RB_NC_MODE_CNTL, 1u << 11 | 1u << 4 | 3u << 1);
	Gw(G7_TPL1_NC_MODE_CNTL, 3u << 1);
	Gw(G7_SP_NC_MODE_CNTL, 2u << 4 | 3u << 1);
	aperture(PIPE_BR);
	Gw(G7_GRAS_NC_MODE_CNTL, 3u << 5);
	aperture(PIPE_BV);
	Gw(G7_GRAS_NC_MODE_CNTL, 3u << 5);
	aperture(PIPE_NONE);
	Gw(G7_UCHE_MODE_CNTL, 3u << 21);
	Gw(G7_RBBM_NC_MODE_CNTL, 1);
	Gw(G7_RBBM_INTERFACE_HANG_INT_CNTL, 1u << 30 | 0xcfffff);
	Gw(G7_UCHE_CLIENT_PF, 1u << 7 | 1);
	Gw(G7_GPU_GMU_AO_GPU_CX_BUSY_MASK, 0xff000000);
	Gw(G7_GMU_CX_GMU_POWER_COUNTER_SELECT_0, (G(G7_GMU_CX_GMU_POWER_COUNTER_SELECT_0) & ~0xffu) | 1u << 5);
	Gw(G7_GMU_CX_GMU_POWER_COUNTER_ENABLE, 1);
	Gw(G7_CP_PROTECT_CNTL, 1u << 0 | 1u << 1 | 1u << 3);    /* on, a violation is a fault, the last one without an end */
	for (unsigned i = 0; i < PROTECT_PLACES; i++) {
		if (protect[i] != 0) {
			Gw(G7_CP_PROTECT(i), protect[i]);
		}
	}
	Gw(G7_UCHE_CMDQ_CONFIG, 6u << 16 | 6u << 12 | 9u << 8 | 1u << 3 | 1u << 2 | 2u);
	/* icache, rb fetch, rb privileged, rptr writeback; BR also the crash dumper's reads and writes */
	Gw(G7_CP_APRIV_CNTL, 0x6f);
	Gw(G7_CP_BV_APRIV_CNTL, 0x0f);
	Gw(G7_CP_LPAC_APRIV_CNTL, 0x0f);
	Gw(G7_RB_CMP_DBG_ECO_CNTL, G(G7_RB_CMP_DBG_ECO_CNTL) | 1u << 19);       /* no merged UBWC requests */
	Gw(G7_TPL1_DBG_ECO_CNTL1, 0x000c0700);
	Gw(G7_RBBM_INT_0_MASK, 0);              /* (nothing here listens: threads look) */
	Gw64(G7_CP_SQE_INSTR_BASE, CORE_SQE_ADDRESS);
	Gw64(G7_CP_RB_BASE, CORE_RING_ADDRESS);
	Gw(G7_CP_RB_CNTL, 12u | 2u << 8);       /* MSM_GPU_RB_CNTL_DEFAULT: 2^12 quad words, blocks of 32 bytes */
	Gw64(G7_CP_RB_RPTR_ADDR, CORE_SCRATCH_ADDRESS);
	Gw64(G7_CP_BV_RB_RPTR_ADDR, CORE_SCRATCH_ADDRESS + 0x40);
	say("5: sqe base %08x rb base %08x cntl %08x status %08x; protect 0 %08x\n", G(G7_CP_SQE_INSTR_BASE), G(G7_CP_RB_BASE),
	    G(G7_CP_RB_CNTL), G(G7_RBBM_STATUS), G(G7_CP_PROTECT(0)));

	say("5: the command processor started\n");
	hold();
	core_runs = true;
	Gw(G7_CP_SQE_CNTL, 1);
	sleep_ms(20);
	say("5: alive after it: status %08x int %08x rptr %u\n", G(G7_RBBM_STATUS), G(G7_RBBM_INT_0_STATUS), G(G7_CP_RB_RPTR));
	if (space_faulted(&core_space)) {
		return false;
	}

	/* a7xx_cp_init */
	ring_at = 0;
	ring_command(CP_THREAD_CONTROL, 1);
	ring(1u << 27);                         /* no concurrent binning */
	ring_command(CP_ME_INIT, 7);
	ring(1u << 0 | 1u << 1 | 1u << 3 | 1u << 6 | 1u << 8);
	ring(0x00000003);
	ring(0x20000000);
	ring(0x00000002);
	ring(CORE_PWRUP_ADDRESS);
	ring(0);
	ring(1u << 31);
	if (!ring_run("initialize (CP_ME_INIT)")) {
		return false;
	}
	say("5: THE 3D CORE TAKES COMMANDS\n");
	return true;
}

/* ---- phase 6: the zap shader; out of secure mode; a word written on command ----------------------------- */

/*
 * adreno_zap_shader_load -> qcom_mdt_load for the one-file image gen70900_zap.mbn (an ELF of three
 * program headers: the headers themselves, one relocatable segment of 0x3b4 bytes, the hash
 * segment): TrustZone gets the ELF header and the hashes (PAS 13, "init image"), the place (dt:
 * gpu_microcode_region 0x9b09a000, 8K) and the segment there, and is asked to authenticate it.
 * Whatever a kernel before this one left there is given up first, as in redwood_adreno.c.
 */
#define ZAP_MEMORY              0x9b09a000ull   /* the live tree's gpu_microcode_region */
#define ZAP_MEMORY_SIZE         0x2000u
#define PAS_GPU                 13
#define SCM_ONE_VALUE           1
#define SCM_VALUE_AND_BUFFER    (2 | 2 << 6)
#define SCM_THREE_VALUES        3

static bool
zap_load(void)
{
	const uint8_t *image;
	uint64_t size = 0, answer = ~0ull, metadata_phys;
	uint32_t phoff, phnum, header_size = 0, hash_offset = 0, hash_size = 0, seg_offset = 0, seg_size = 0;
	vm_offset_t page = 0;
	volatile uint8_t *memory;
	int32_t r;

	image = image_file("gen70900_zap.mbn", &size);
	if (image == NULL || size < 52 || memcmp(image, "\177ELF\1", 5) != 0) {
		return false;
	}
	memcpy(&phoff, image + 28, 4);
	phnum = image[44] | image[45] << 8;
	for (uint32_t i = 0; i < phnum && phoff + 32 * (i + 1) <= size; i++) {
		uint32_t ph[8];

		memcpy(ph, image + phoff + 32 * i, sizeof(ph));      /* type offset vaddr paddr filesz memsz flags align */
		if (i == 0) {
			header_size = ph[4];
		} else if ((ph[6] & (7u << 24)) == (2u << 24)) {
			hash_offset = ph[1];
			hash_size = ph[4];
		} else if (ph[0] == 1 && ph[5] != 0) {
			seg_offset = ph[1];
			seg_size = ph[4];
		}
	}
	say("6: zap: header %#x, hashes %#x at %#x, segment %#x at %#x\n", header_size, hash_size, hash_offset, seg_size,
	    seg_offset);
	if (header_size == 0 || hash_size == 0 || seg_size == 0 || header_size + hash_size > PAGE_SIZE ||
	    seg_size > ZAP_MEMORY_SIZE || hash_offset + hash_size > size || seg_offset + seg_size > size) {
		return false;
	}
	if (kmem_alloc(kernel_map, &page, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return false;
	}
	memcpy((void *)page, image, header_size);
	memcpy((void *)(page + header_size), image + hash_offset, hash_size);
	to_memory(page, PAGE_SIZE);
	metadata_phys = kvtophys(page);

	say("6: TrustZone: give up an earlier zap shader\n");
	hold();
	r = scm(SCM_64 | SCM_SIP | SCM_CALL(2, 6), SCM_ONE_VALUE, PAS_GPU, 0, 0, &answer);
	say("6: shutdown: %d (%#llx)\n", r, answer);
	say("6: TrustZone: the zap shader's signature\n");
	hold();
	r = scm(SCM_64 | SCM_SIP | SCM_CALL(2, 1), SCM_VALUE_AND_BUFFER, PAS_GPU, metadata_phys, 0, &answer);
	say("6: init image: %d (%#llx)\n", r, answer);
	if (r != 0 || answer != 0) {
		return false;
	}
	r = scm(SCM_64 | SCM_SIP | SCM_CALL(2, 2), SCM_THREE_VALUES, PAS_GPU, ZAP_MEMORY, 0x1000, &answer);
	say("6: mem setup: %d (%#llx)\n", r, answer);
	if (r != 0 || answer != 0) {
		return false;
	}
	memory = (volatile uint8_t *)ml_io_map_wcomb(ZAP_MEMORY, ZAP_MEMORY_SIZE);
	for (uint32_t i = 0; i < 0x1000; i++) {
		memory[i] = i < seg_size ? image[seg_offset + i] : 0;
	}
	__asm__ volatile ("dsb sy");
	say("6: TrustZone: authenticate and run it\n");
	hold();
	r = scm(SCM_64 | SCM_SIP | SCM_CALL(2, 5), SCM_ONE_VALUE, PAS_GPU, 0, 0, &answer);
	say("6: auth and reset: %d (%#llx)\n", r, answer);
	if (r != 0 || answer != 0) {
		return false;
	}
	zap_loaded = true;
	say("6: TRUSTZONE RUNS THE ZAP SHADER\n");
	return true;
}

static bool
phase_core_commands(void)
{
	volatile uint32_t *test = (volatile uint32_t *)(core_scratch.memory + 0x1000);

	if (!core_runs || !zap_load()) {
		return false;
	}
	ring_command(CP_SET_SECURE_MODE, 1);
	ring(0);
	if (!ring_run("leave secure mode")) {
		return false;
	}

	*test = 0;
	to_memory(core_scratch.memory + 0x1000, 64);
	ring_command(CP_MEM_WRITE, 3);
	ring(CORE_SCRATCH_ADDRESS + 0x1000);
	ring(0);
	ring(0x600dc0de);
	ring_command(CP_WAIT_FOR_IDLE, 0);
	if (!ring_run("write a word to memory")) {
		return false;
	}
	to_memory(core_scratch.memory + 0x1000, 64);
	say("6: the word reads %08x: %s\n", *test, *test == 0x600dc0de ? "THE 3D CORE WRITES OUR MEMORY ON COMMAND" :
	    "not what it was told");
	return *test == 0x600dc0de;
}

/* ---- the GPU kept on, for the system to draw with ------------------------------------------------------ */

/*
 * boot-arg gpu7_keep=1 (with gpu7=6): the phases' work is not undone. The 3D core stays
 * powered (the OOB request of phase 4 is never taken back) and the service HakiosGPU
 * (iokit/Kernel/RedwoodGPU.cpp) hands it to programs through the interface of Linux's msm driver,
 * as it does the redwood's Adreno: redwood_adreno.c's redwood_gpu_* functions come here when
 * hakios_gen7_ready() says so. One address space for every client (context 0), addresses
 * handed out from DADA_ADDRESSES_START by a first-fit list, as redwood_adreno.c explains at length.
 */
#define DADA_ADDRESSES_START    0x20000000ull
#define DADA_ADDRESSES_SIZE     0x3e0000000ull   /* 15.5 GB: 3.5 GB ran out with every poster up (g2k14, "no addresses left", the wallpaper black); the render server's growth that froze g2k2 and g2k3 with 16 GB is gone (g2k9 on: stable) */
#define DADA_GRANULE            0x10000ull
#define FENCE_AT                0x100           /* in the scratch block: the ring's fence */
#define BV_FENCE_AT             0x108           /* ... and the BV pipe's */
#define TIMES_AT                0x400           /* ... when each of the last TIMES submissions began and ended */
#define TIMES                   64
#define CP_REG_TO_MEM           0x3e
#define CP_INDIRECT_BUFFER      0x3f
#define CP_EVENT_WRITE7         0x46
#define CP_SET_MARKER           0x65
#define CP_WAIT_TIMESTAMP       0x14
#define CCU_INVALIDATE_DEPTH    0x18
#define CCU_INVALIDATE_COLOR    0x19
#define CACHE_CLEAN             0x31
#define CACHE_INVALIDATE        0x33            /* (adreno_pm4.xml: CACHE_INVALIDATE7) */
#define THREAD_BR               1
#define THREAD_BV               2
#define THREAD_BOTH             3
#define SYNC_THREADS            (1u << 31)

extern void HakiosGPUStart(void);       /* (adreno_gen8.c has the empty default) */
extern uint32_t gpu_log;

static bool kept;
static uint32_t fence;                  /* the number of the last submission */

static uint32_t timed, timed_count, timed_by[7];
static uint64_t timed_ticks;
static uint64_t busy_ticks;             /* all the core has worked, never reset (the governor's) */
static uint64_t longest_ticks;          /* the longest submission since the governor last looked (12-07) */
static struct {
	uint64_t start, size;
} va_free[1024];
static unsigned va_free_count, va_holes_most;
static uint64_t va_used, va_lost;
static uint32_t va_live, va_refused;

bool
hakios_gen7_ready(void)
{
	return kept;
}

/* (the governor, at the end of this file) work was given to the core: it is woken if it had put the core to its resting speed */
extern int proc_selfpid(void);
static volatile uint32_t gov_submissions;
static volatile bool gov_resting;
static int gov_event;

/* (the report of a core that stopped) the last speed asked for, and the last address ranges given back */
static uint64_t speed_voted;
static uint32_t speed_from, speed_to;
#define UNMAPPED                256
static struct {
	uint64_t address, size, when;
	int32_t pid;
} unmapped[UNMAPPED];
static uint32_t unmapped_count;

static void
gov_submitted(void)
{
	gov_submissions++;
	__asm__ volatile ("dmb ish");
	if (gov_resting) {
		thread_wakeup((event_t)&gov_event);
	}
}

static void
ring_register(uint32_t reg, uint32_t value)
{
	ring(4u << 28 | 1 | odd_parity(1) << 7 | reg << 8 | odd_parity(reg) << 27);
	ring(value);
}

static void
ring_thread(uint32_t what)
{
	ring_command(CP_THREAD_CONTROL, 1);
	ring(what);
}

bool
gen7_gpu_parameter(uint32_t which, uint64_t *value)
{
	switch (which) {
	case 0x01:                              /* GPU_ID: none, the chip id says it */
	case 0x06:                              /* GMEM_BASE */
	case 0x08:                              /* PP_PGTABLE */
	case 0x09:                              /* FAULTS */
	case 0x0a:                              /* SUSPENDS */
	case 0x11:                              /* RAYTRACING: not offered yet */
	case 0x15:                              /* HAS_PRR */
	case 0x17:                              /* AQE: not used */
		*value = 0;
		return true;
	case 0x02:                              /* GMEM_SIZE */
		*value = GMEM_SIZE;
		return true;
	case 0x03:                              /* CHIP_ID: Mesa's freedreno_devices.py, "FD750" */
		*value = 0x43051401;
		return true;
	case 0x04:                              /* MAX_FREQ */
		*value = gpu_speeds[GPU_SPEEDS - 1].hz;
		return true;
	case 0x05:                              /* TIMESTAMP */
		*value = mach_absolute_time();
		return true;
	case 0x07:                              /* PRIORITIES */
		*value = 1;
		return true;
	case 0x10:                              /* HIGHEST_BANK_BIT (ubwc_config.c: sm8650, UBWC 4) */
		*value = 16;
		return true;
	case 0x12:                              /* UBWC_SWIZZLE: levels 2 and 3 */
		*value = 6;
		return true;
	case 0x13:                              /* MACROTILE_MODE */
		*value = 1;
		return true;
	case 0x14:                              /* UCHE_TRAP_BASE */
		*value = UCHE_TRAP_BASE;
		return true;
	default:
		return false;
	}
}

static uint64_t
va_span(uint64_t size)
{
	return (size + (DADA_GRANULE - 1)) & ~(DADA_GRANULE - 1);
}

uint64_t
gen7_gpu_address(uint64_t size)
{
	size = va_span(size);
	for (unsigned i = 0; i < va_free_count; i++) {
		if (va_free[i].size >= size) {
			uint64_t address = va_free[i].start;

			va_free[i].start += size;
			va_free[i].size -= size;
			if (va_free[i].size == 0) {
				memmove(&va_free[i], &va_free[i + 1], (--va_free_count - i) * sizeof(va_free[0]));
			}
			va_used += size;
			va_live++;
			return address;
		}
	}
	va_refused++;
	return 0;
}

void
gen7_gpu_address_free(uint64_t address, uint64_t size)
{
	unsigned at;

	if (address >= DADA_ADDRESSES_START + DADA_ADDRESSES_SIZE) {
		return;                 /* (in a program's own window: that program's to give out again) */
	}
	size = va_span(size);
	va_used -= size;
	va_live--;
	for (at = 0; at < va_free_count && va_free[at].start < address; at++) {
	}
	if (at > 0 && va_free[at - 1].start + va_free[at - 1].size == address) {
		va_free[at - 1].size += size;
		if (at < va_free_count && address + size == va_free[at].start) {
			va_free[at - 1].size += va_free[at].size;
			memmove(&va_free[at], &va_free[at + 1], (--va_free_count - at) * sizeof(va_free[0]));
		}
	} else if (at < va_free_count && address + size == va_free[at].start) {
		va_free[at].start = address;
		va_free[at].size += size;
	} else if (va_free_count < sizeof(va_free) / sizeof(va_free[0])) {
		memmove(&va_free[at + 1], &va_free[at], (va_free_count++ - at) * sizeof(va_free[0]));
		va_free[at].start = address;
		va_free[at].size = size;
	} else {
		va_lost += size;
	}
	if (va_free_count > va_holes_most) {
		va_holes_most = va_free_count;
	}
}

void
gen7_gpu_space(uint64_t *used, uint32_t *live, uint64_t *largest, unsigned *holes, unsigned *most, uint64_t *lost,
    uint32_t *refused)
{
	*largest = 0;
	for (unsigned i = 0; i < va_free_count; i++) {
		if (va_free[i].size > *largest) {
			*largest = va_free[i].size;
		}
	}
	*used = va_used;
	*live = va_live;
	*holes = va_free_count;
	*most = va_holes_most;
	*lost = va_lost;
	*refused = va_refused;
}

bool
gen7_gpu_map(uint64_t address, uint64_t phys, bool read_only)
{
	return space_map(&core_space, address, phys, PTE_CORE | (read_only ? PTE_READ_ONLY : 0));
}

void
gen7_gpu_mapped(void)
{
	space_commit(&core_space);
}

void
gen7_gpu_unmap(uint64_t address, uint64_t size)
{
	uint32_t context = smmu_context(&core_space), slot = unmapped_count++ % UNMAPPED;

	unmapped[slot].address = address;
	unmapped[slot].size = size;
	unmapped[slot].when = mach_absolute_time();
	unmapped[slot].pid = proc_selfpid();
	/* the entries emptied (0: no page), without making tables where there are none */
	for (uint64_t offset = 0; offset < size; offset += 4096) {
		uint32_t at;
		uint64_t *level3 = space_leaf(&core_space, address + offset, false, &at);

		if (level3 != NULL) {
			level3[(address + offset) >> 12 & 0x1ff] = 0;
			space_dirty(&core_space, at);
		}
	}
	space_commit(&core_space);
	wr(smmu + context + SMMU_CB_TLBIASID, core_space.context);
	wr(smmu + context + SMMU_CB_TLBSYNC, 1);
	for (int i = 0; i < 1000 && (rd(smmu + context + SMMU_CB_TLBSTATUS) & 1); i++) {
	}
}

/*
 * What is mapped at FROM mapped at TO instead (gemInfo(), MSM_INFO_SET_IOVA): the same pages with the same rights. Not where anything is
 * mapped already, and not past the 39 bits: false, and nothing is changed.
 */
bool gen7_gpu_move(uint64_t from, uint64_t to, uint64_t size);
bool
gen7_gpu_move(uint64_t from, uint64_t to, uint64_t size)
{
	uint32_t at;

	if (((from | to | size) & 0xfff) || size == 0 || to + size < to || (to + size) >> 39 || (from + size) >> 39) {
		return false;
	}
	for (uint64_t offset = 0; offset < size; offset += 4096) {
		uint64_t *leaf = space_leaf(&core_space, from + offset, false, &at);

		if (leaf == NULL || leaf[(from + offset) >> 12 & 0x1ff] == 0) {
			return false;
		}
		leaf = space_leaf(&core_space, to + offset, true, &at);         /* (every table made before the first entry is written) */
		if (leaf == NULL || leaf[(to + offset) >> 12 & 0x1ff] != 0) {
			return false;
		}
	}
	for (uint64_t offset = 0; offset < size; offset += 4096) {
		uint64_t entry = space_leaf(&core_space, from + offset, false, &at)[(from + offset) >> 12 & 0x1ff];
		uint64_t *leaf = space_leaf(&core_space, to + offset, false, &at);

		leaf[(to + offset) >> 12 & 0x1ff] = entry;
		space_dirty(&core_space, at);
	}
	space_commit(&core_space);
	gen7_gpu_unmap(from, size);
	return true;
}

void
gen7_gpu_to_memory(void *start, uint64_t size)
{
	to_memory((vm_offset_t)start, size);
}

bool
gen7_gpu_done(uint32_t which)
{
	volatile uint32_t *word = (volatile uint32_t *)(core_scratch.memory + FENCE_AT);

	to_memory((vm_offset_t)word, 4);
	return (int32_t)(*word - which) >= 0;
}

uint32_t
gen7_gpu_last(void)
{
	return fence;
}

/* the core writes down the always-on counter (19.2 MHz) at one end of a submission */
static void
ring_time(uint32_t which, uint32_t end)
{
	ring_command(CP_REG_TO_MEM, 3);
	ring(G7_CP_ALWAYS_ON_COUNTER | 2u << 18 | 1u << 30);   /* two words, a 64-bit register */
	ring(CORE_SCRATCH_ADDRESS + TIMES_AT + 16 * (which % TIMES) + 8 * end);
	ring(0);
}

/*
 * Whose submissions the core worked on: the submitting process of each fence's slot, and each process's ticks since the last report
 * (gen7_gpu_worked_by: the render server's own GPU time a frame, which the totals mix with the posters' and widgets', g2k30).
 */
extern int proc_selfpid(void);
static int32_t times_pid[TIMES];
static struct {
	int32_t pid;
	uint32_t count;
	uint64_t ticks;
} pid_times[8];

static void
pid_add(int32_t pid, uint64_t ticks)
{
	unsigned i, least = 0;

	for (i = 0; i < 8 && pid_times[i].pid != pid; i++) {
		if (pid_times[i].ticks < pid_times[least].ticks) {
			least = i;
		}
	}
	if (i == 8) {
		i = least;              /* the least busy gives way */
		pid_times[i].pid = pid;
		pid_times[i].ticks = 0;
		pid_times[i].count = 0;
	}
	pid_times[i].ticks += ticks;
	pid_times[i].count++;
}

static void
times_add(void)
{
	volatile uint64_t *times = (volatile uint64_t *)(core_scratch.memory + TIMES_AT);
	uint32_t done;

	to_memory(core_scratch.memory, 4096);
	done = *(volatile uint32_t *)(core_scratch.memory + FENCE_AT);
	if (done - timed > TIMES) {
		timed = done - TIMES;
	}
	while (timed != done) {
		uint32_t slot = ++timed % TIMES;

		if (timed != 0 && times[2 * slot + 1] > times[2 * slot]) {
			static const uint32_t under[6] = { 1920, 4800, 9600, 19200, 38400, 76800 };
			uint64_t ticks = times[2 * slot + 1] - times[2 * slot];
			unsigned by = 0;

			if (gpu_log) {
				hakios_tl("tl: q %u took %llu\n", timed, ticks * 10 / 192);
			}
			while (by < 6 && ticks >= under[by]) {
				by++;
			}
			timed_by[by]++;
			timed_ticks += ticks;
			busy_ticks += ticks;
			longest_ticks = MAX(longest_ticks, ticks);
			timed_count++;
			pid_add(times_pid[slot], ticks);
		}
	}
}

void
gen7_gpu_worked(uint64_t *microseconds, uint32_t *submissions, uint32_t by[7])
{
	times_add();
	*microseconds = timed_ticks * 10 / 192;
	*submissions = timed_count;
	memcpy(by, timed_by, sizeof(timed_by));
	bzero(timed_by, sizeof(timed_by));
	timed_ticks = 0;
	timed_count = 0;
}

/* ---- submissions --------------------------------------------------------------------------------------- */

static uint32_t
scratch_word(uint32_t at)
{
	to_memory(core_scratch.memory + at, 4);
	return *(volatile uint32_t *)(core_scratch.memory + at);
}

static bool all_done(void);

/* how long, in milliseconds, the core has had work without any submission of it being done (adreno_gen8.c tells why) */
uint64_t gen7_gpu_stuck_ms(void);
uint64_t
gen7_gpu_stuck_ms(void)
{
	static uint64_t since;
	static uint32_t seen;
	uint32_t done;
	uint64_t now = mach_absolute_time(), ns;

	if (!kept) {
		return 0;
	}
	done = scratch_word(FENCE_AT);
	if (done != seen || since == 0 || all_done()) {
		seen = done;
		since = now;
		return 0;
	}
	absolutetime_to_nanoseconds(now - since, &ns);
	return ns / NSEC_PER_MSEC;
}

/*
 * boot-arg gpu_coh=MASK, what keeps the GPU from reading what a piece of memory held before: 1 the IOSurfaces a program shares with the GPU
 * pushed out of the processor's cache when their maker has written them (BoardGPU.cpp), 2 the GPU's own cache (UCHE) emptied at the start of
 * every submission (Turnip does it at the start of every command buffer already), 4 the SMMU's translations dropped there too. Default 1.
 */
uint32_t hakios_gpu_coh(void);
uint32_t
hakios_gpu_coh(void)
{
	static uint32_t mask = ~0u;

	if (mask == ~0u) {
		uint32_t value = 1;

		(void)PE_parse_boot_argn("gpu_coh", &value, sizeof(value));
		mask = value & 7;
		say("gpu_coh %u: surfaces %s, the core's cache %s, translations %s\n", mask, mask & 1 ? "pushed when written" : "left",
		    mask & 2 ? "emptied each submission" : "left", mask & 4 ? "dropped each submission" : "left");
	}
	return mask;
}

/* Linux's a7xx_submit (which a8xx uses), for one ring and the one address space */
uint32_t
gen7_gpu_submit(const uint64_t *addresses, const uint32_t *words, uint32_t count)
{
	uint32_t wanted = 64 + 4 * count, room = 0;

	(void)gen7_gpu_stuck_ms();
	for (int i = 0; i < 20000; i++) {
		room = (G(G7_CP_RB_RPTR) + RING_WORDS - ring_at - 1) % RING_WORDS;
		if (room >= wanted) {
			break;
		}
		sleep_us(100);
	}
	if (room < wanted) {
		return 0;
	}
	times_add();
	if (++fence == 0) {
		fence = 1;
	}
	ring_thread(SYNC_THREADS | THREAD_BR);
	times_pid[fence % TIMES] = proc_selfpid();
	ring_time(fence, 0);
	ring_thread(THREAD_BOTH);
	ring_command(CP_SET_MARKER, 1);
	ring(0x101);                            /* IFPC off */
	if (hakios_gpu_coh() & 4) {
		uint32_t context = smmu_context(&core_space);

		wr(smmu + context + SMMU_CB_TLBIASID, core_space.context);
		wr(smmu + context + SMMU_CB_TLBSYNC, 1);
		for (int i = 0; i < 1000 && (rd(smmu + context + SMMU_CB_TLBSTATUS) & 1); i++) {
		}
	}
	if (hakios_gpu_coh() & 2) {
		ring_command(CP_EVENT_WRITE7, 1);
		ring(CACHE_INVALIDATE);
	}
	for (uint32_t i = 0; i < count; i++) {
		ring_command(CP_INDIRECT_BUFFER, 3);
		ring((uint32_t)addresses[i]);
		ring((uint32_t)(addresses[i] >> 32));
		ring(words[i]);
	}
	ring_register(G7_CP_SCRATCH(2), fence);
	ring_thread(THREAD_BR);
	ring_command(CP_EVENT_WRITE7, 1);
	ring(CCU_INVALIDATE_DEPTH);
	ring_command(CP_EVENT_WRITE7, 1);
	ring(CCU_INVALIDATE_COLOR);
	ring_thread(THREAD_BV);
	ring_command(CP_EVENT_WRITE7, 4);
	ring(CACHE_CLEAN | 1u << 27);
	ring(CORE_SCRATCH_ADDRESS + BV_FENCE_AT);
	ring(0);
	ring(fence);
	ring_thread(THREAD_BR);
	ring_command(CP_WAIT_TIMESTAMP, 4);
	ring(0);
	ring(CORE_SCRATCH_ADDRESS + BV_FENCE_AT);
	ring(0);
	ring(fence);
	ring_time(fence, 1);
	ring_command(CP_EVENT_WRITE7, 4);
	ring(CACHE_CLEAN | 1u << 27);
	ring(CORE_SCRATCH_ADDRESS + FENCE_AT);
	ring(0);
	ring(fence);
	ring_thread(THREAD_BOTH);
	ring_command(CP_SET_MARKER, 1);
	ring(0x100);                            /* IFPC on (the GMU has it off anyway) */
	to_memory(core_ring.memory, core_ring.size);
	Gw(G7_CP_RB_WPTR, ring_at);
	gov_submitted();
	return fence;
}

/*
 * (giuliac, 2026-12-29) One rectangle of a linear 32-bit picture onto another, stretched and filtered by the core's 2D engine: the
 * window server's frame onto the panel's next buffer (boot-arg gpu_scale=1, BoardGPU.cpp HakiosGPUScale). The commands lie in the
 * scratch block, a slot for each of the last SCALE_SLOTS; a slot is written again only when the core is done with it. 0: not taken.
 * Registers and their fields: Mesa's a6xx.xml (A7XX). Both pictures have the same order of colours, so none is turned.
 */
#define SCALE_AT                0x3000u
#define SCALE_SLOTS             8
#define SCALE_SLOT_BYTES        0x200u
#define CP_BLIT                 0x2c
#define BLIT_OP_SCALE           3
#define CCU_CLEAN_COLOR         0x21
#define FORMAT_8888             0x30u
#define FORMAT_2101010          0x36u                   /* FMT6_10_10_10_2_UNORM, read */
#define FORMAT_2101010_DEST     0x37u                   /* ..._DEST, written */
#define IFMT_FLOAT16            (3u << 24)              /* what the engine reckons in, for more than eight bits (0: eight) */
#define SWAP_BGRA               1u
_Static_assert(SCALE_AT + SCALE_SLOTS * SCALE_SLOT_BYTES <= CORE_SCRATCH_SIZE, "in the scratch block");

struct scale_ib {
	volatile uint32_t *words;
	uint32_t count;
};

static void
ib_register(struct scale_ib *ib, uint32_t reg, uint32_t value)
{
	ib->words[ib->count++] = 4u << 28 | 1 | odd_parity(1) << 7 | reg << 8 | odd_parity(reg) << 27;
	ib->words[ib->count++] = value;
}

static void
ib_command(struct scale_ib *ib, uint32_t opcode, uint32_t value, bool with_value)
{
	uint32_t words = with_value ? 1 : 0;

	ib->words[ib->count++] = 7u << 28 | words | odd_parity(words) << 15 | opcode << 16 | odd_parity(opcode) << 23;
	if (with_value) {
		ib->words[ib->count++] = value;
	}
}

uint32_t
gen7_gpu_scale(const struct hakios_gpu_picture *from, const struct hakios_gpu_picture *to)
{
	static uint32_t slot_fence[SCALE_SLOTS], next;
	uint32_t slot = next % SCALE_SLOTS, given;
	const uint32_t read = from->ten ? FORMAT_2101010 : FORMAT_8888, write = to->ten ? FORMAT_2101010_DEST : FORMAT_8888;
	const uint32_t blit = write << 8 | 0xfu << 20 | (to->ten ? IFMT_FLOAT16 : 0);   /* all channels, not turned */
	uint64_t address = CORE_SCRATCH_ADDRESS + SCALE_AT + slot * SCALE_SLOT_BYTES;
	uint32_t words;
	struct scale_ib ib = { (volatile uint32_t *)(core_scratch.memory + SCALE_AT + slot * SCALE_SLOT_BYTES), 0 };

	if (!kept || (from->address & 15) || (to->address & 63) || (from->pitch & 63) || (to->pitch & 63) || from->pitch == 0 ||
	    to->pitch == 0 || from->w == 0 || from->h == 0 || to->w == 0 || to->h == 0 || from->x + from->w > from->width ||
	    from->y + from->h > from->height || to->x + to->w > to->width || to->y + to->h > to->height || from->width > 16384 ||
	    from->height > 16384 || to->width > 16384 || to->height > 16384 || from->width * 4 > from->pitch || to->width * 4 > to->pitch) {
		return 0;
	}
	if (slot_fence[slot] != 0 && !gen7_gpu_done(slot_fence[slot])) {
		return 0;
	}
	ib_command(&ib, CP_THREAD_CONTROL, THREAD_BR, true);
	ib_command(&ib, CP_WAIT_FOR_IDLE, 0, false);
	ib_command(&ib, CP_EVENT_WRITE7, CACHE_INVALIDATE, true);       /* (what the core drew is in memory: read from there) */
	ib_command(&ib, CP_WAIT_FOR_IDLE, 0, false);
	ib_register(&ib, G7_RB_A2D_PIXEL_CNTL, 0);                      /* nothing blended */
	ib_register(&ib, G7_RB_A2D_BLT_CNTL, blit);
	ib_register(&ib, G7_GRAS_A2D_BLT_CNTL, blit);
	ib_register(&ib, G7_TPL1_A2D_BLT_CNTL, 1u << 29);               /* a 2D texture */
	ib_register(&ib, G7_SP_A2D_OUTPUT_INFO, write << 3 | 0xfu << 12);
	ib_register(&ib, G7_TPL1_A2D_WINDOW_OFFSET, 0);
	ib_register(&ib, G7_TPL1_A2D_SRC_TEXTURE_INFO, read | SWAP_BGRA << 10 | 1u << 16 /* filtered */ | 1u << 20 | 1u << 22);
	ib_register(&ib, G7_TPL1_A2D_SRC_TEXTURE_SIZE, from->width | from->height << 15);
	ib_register(&ib, G7_TPL1_A2D_SRC_TEXTURE_BASE, (uint32_t)from->address);
	ib_register(&ib, G7_TPL1_A2D_SRC_TEXTURE_BASE + 1, (uint32_t)(from->address >> 32));
	ib_register(&ib, G7_TPL1_A2D_SRC_TEXTURE_PITCH, from->pitch << 3);
	ib_register(&ib, G7_RB_A2D_DEST_BUFFER_INFO, write | SWAP_BGRA << 10);
	ib_register(&ib, G7_RB_A2D_DEST_BUFFER_BASE, (uint32_t)to->address);
	ib_register(&ib, G7_RB_A2D_DEST_BUFFER_BASE + 1, (uint32_t)(to->address >> 32));
	ib_register(&ib, G7_RB_A2D_DEST_BUFFER_PITCH, to->pitch >> 6);
	ib_register(&ib, G7_GRAS_A2D_SRC_XMIN, from->x << 8);
	ib_register(&ib, G7_GRAS_A2D_SRC_XMAX, (from->x + from->w - 1) << 8);
	ib_register(&ib, G7_GRAS_A2D_SRC_YMIN, from->y << 8);
	ib_register(&ib, G7_GRAS_A2D_SRC_YMAX, (from->y + from->h - 1) << 8);
	ib_register(&ib, G7_GRAS_A2D_DEST_TL, to->x | to->y << 16);
	ib_register(&ib, G7_GRAS_A2D_DEST_BR, (to->x + to->w - 1) | (to->y + to->h - 1) << 16);
	ib_command(&ib, CP_BLIT, BLIT_OP_SCALE, true);
	ib_command(&ib, CP_EVENT_WRITE7, CCU_CLEAN_COLOR, true);
	ib_command(&ib, CP_WAIT_FOR_IDLE, 0, false);
	ib_command(&ib, CP_THREAD_CONTROL, THREAD_BOTH, true);
	words = ib.count;
	if (words * 4 > SCALE_SLOT_BYTES) {
		panic("gen7_gpu_scale: %u words", words);
	}
	to_memory((vm_offset_t)ib.words, SCALE_SLOT_BYTES);
	given = gen7_gpu_submit(&address, &words, 1);
	if (given != 0) {
		slot_fence[slot] = given;
		next++;
	}
	return given;
}

extern void proc_name(int pid, char *buf, int size);

/* whether the core can reach an address now, and if not, who gave it back and when */
static void
report_address(const char *what, uint64_t address)
{
	uint32_t at, n;
	uint64_t *leaf = space_leaf(&core_space, address, false, &at), entry = leaf != NULL ? leaf[address >> 12 & 0x1ff] : 0, ns = 0;

	for (n = 0; n < UNMAPPED && n < unmapped_count; n++) {
		uint32_t slot = (unmapped_count - 1 - n) % UNMAPPED;

		if (address - unmapped[slot].address < unmapped[slot].size) {
			absolutetime_to_nanoseconds(mach_absolute_time() - unmapped[slot].when, &ns);
			say("gpu:   %s %#llx: %s (entry %#llx); in %#llx + %#llx, given back %llu ms ago by pid %d\n", what, address,
			    entry ? "mapped (again)" : "NOT MAPPED", entry, unmapped[slot].address, unmapped[slot].size,
			    ns / NSEC_PER_MSEC, unmapped[slot].pid);
			return;
		}
	}
	say("gpu:   %s %#llx: %s (entry %#llx); in none of the last %u ranges given back\n", what, address,
	    entry ? "mapped" : "NOT MAPPED", entry, n);
}

extern unsigned int ml_phys_read_word(vm_offset_t paddr);

/* a word of the commands the core was given, by its address there (0 where nothing is mapped) */
static uint32_t
command_word(uint64_t address)
{
	uint32_t at;
	uint64_t *leaf = space_leaf(&core_space, address, false, &at), entry = leaf != NULL ? leaf[address >> 12 & 0x1ff] : 0;

	return entry & 1 ? ml_phys_read_word((vm_offset_t)((entry & PTE_ADDRESS) + (address & 0xfff))) : 0;
}

/* words [from, to) of a command buffer, eight a line; lines of nothing but zeros left out */
static void
report_words(const char *what, uint64_t address, uint32_t from, uint32_t to)
{
	for (from &= ~7u; from < to; from += 8) {
		uint32_t w[8], any = 0;

		for (uint32_t i = 0; i < 8; i++) {
			w[i] = command_word(address + 4ull * (from + i));
			any |= w[i];
		}
		if (any != 0) {
			say("gpu:   %s +%u: %08x %08x %08x %08x %08x %08x %08x %08x\n", what, from, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
		}
	}
}

/* what the core was given last before the place it stands at, and where that is; the addresses in its hands */
static void
report_pipe(const char *pipe, uint64_t ib1, uint32_t rem1, uint64_t ib2, uint32_t rem2)
{
	const volatile uint32_t *words = (const volatile uint32_t *)core_ring.memory;
	uint32_t size1 = 0;

	for (uint32_t n = 4; n < RING_WORDS && size1 == 0; n++) {
		uint32_t i = (ring_at + RING_WORDS - n) % RING_WORDS;

		if ((words[i] >> 16 & 0x7f) == CP_INDIRECT_BUFFER && words[i] >> 28 == 7 && words[(i + 1) % RING_WORDS] == (uint32_t)ib1 &&
		    words[(i + 2) % RING_WORDS] == (uint32_t)(ib1 >> 32)) {
			size1 = words[(i + 3) % RING_WORDS] & 0xfffff;
		}
	}
	say("gpu:   %s: ib1 %#llx of %u words, %u to take; ib2 %#llx, %u to take\n", pipe, ib1, size1, rem1, ib2, rem2);
	if (size1 != 0 && rem1 <= size1) {
		uint32_t at = size1 - rem1;

		report_words("ib1", ib1, at > 32 ? at - 32 : 0, at + 8 < size1 ? at + 8 : size1);
	}
	if (ib2 != 0) {
		report_words("ib2", ib2, 0, 48);
	}
	if (ib1 != 0) {
		report_address("ib1", ib1);
	}
	if (ib2 != 0) {
		report_address("ib2", ib2);
	}
}

/* which part of the core asked (a6xx_gpu.c, a6xx_fault_block for the A7XX): FSYNR1's low byte, and UCHE's own word for its clients */
static const char *
fault_block(uint32_t id, uint32_t client)
{
	static const char *const clients[] = { "BR vertex fetch", "BR shaders", "BR VSC", "BR VPC", "BR HLSQ", "BR PC", "BR LRZ",
		"BR textures", "BV vertex fetch", "BV shaders", "BV VSC", "BV VPC", "BV HLSQ", "BV PC", "BV LRZ", "BV textures" };

	client &= 0x7f;
	switch (id) {
	case 0: return "the command processor";
	case 2: case 8: return "LPAC";
	case 3: return client < sizeof(clients) / sizeof(clients[0]) ? clients[client] : "UCHE";
	case 4: return "CCU (colour and depth)";
	case 5: return "the UBWC flag cache";
	case 6: return "the command processor's prefetch";
	case 7: return "the GMU";
	default: return "UCHE";
	}
}

/* (the governor's look) an access the SMMU refused since the last look: said (the first 20), and cleared for the next to be seen */
static void
report_fault(void)
{
	static uint32_t count;
	uint32_t context = smmu_context(&core_space), status = rd(smmu + context + SMMU_CB_FSR);
	uint64_t address;

	if ((status & SMMU_FSR_ALL) == 0 || !core_space_on) {
		return;
	}
	address = (uint64_t)rd(smmu + context + SMMU_CB_FAR + 4) << 32 | rd(smmu + context + SMMU_CB_FAR);
	if (count++ < 20) {
		uint32_t synr0 = rd(smmu + context + SMMU_CB_FSYNR0), synr1 = rd(smmu + context + SMMU_CB_FSYNR1);
		uint32_t client = G(G7_UCHE_CLIENT_PF);

		say("gpu: THE SMMU REFUSED a %s by %s: fsr %08x fsynr %08x %08x client %08x, done %u of %u (%u so far)\n",
		    (synr0 & 1u << 4) ? "WRITE" : "read", fault_block(synr1 & 0xff, client), status, synr0, synr1, client,
		    scratch_word(FENCE_AT), fence, count);
		report_address("refused", address);
	}
	wr(smmu + context + SMMU_CB_FSR, SMMU_FSR_ALL);
}

void
gen7_gpu_report(const char *why)
{
	uint32_t context = smmu_context(&core_space);
	uint64_t ns;

	say("gpu: %s: submission %u is the last, done %u (bv %u); rptr %u wptr %u; status %08x int %08x\n", why, fence,
	    scratch_word(FENCE_AT), scratch_word(BV_FENCE_AT), G(G7_CP_RB_RPTR), ring_at, G(G7_RBBM_STATUS), G(G7_RBBM_INT_0_STATUS));
	say("gpu:   busy: %08x %08x %08x; BR: fault %08x int %08x prot %08x; BV: fault %08x prot %08x\n", G(G7_RBBM_STATUS1),
	    G(G7_RBBM_STATUS2), G(G7_RBBM_STATUS3), G(G7_CP_HW_FAULT), G(G7_CP_INTERRUPT_STATUS), G(G7_CP_PROTECT_STATUS),
	    G(G7_CP_BV_HW_FAULT), G(G7_CP_BV_PROTECT_STATUS));
	report_pipe("BR", (uint64_t)G(G7_CP_IB1_BASE + 1) << 32 | G(G7_CP_IB1_BASE), G(G7_CP_IB1_REM_SIZE),
	    (uint64_t)G(G7_CP_IB2_BASE + 1) << 32 | G(G7_CP_IB2_BASE), G(G7_CP_IB2_REM_SIZE));
	if (rd(smmu + context + SMMU_CB_FSR) & SMMU_FSR_ALL) {
		report_address("the SMMU's faulting address", (uint64_t)rd(smmu + context + SMMU_CB_FAR + 4) << 32 |
		    rd(smmu + context + SMMU_CB_FAR));
	}
	if (speed_voted != 0) {
		absolutetime_to_nanoseconds(mach_absolute_time() - speed_voted, &ns);
		say("gpu:   the last speed vote: from speed %u to %u, %llu ms ago\n", speed_from, speed_to, ns / NSEC_PER_MSEC);
	}
	if (space_faulted(&core_space)) {
		wr(smmu + context + SMMU_CB_FSR, SMMU_FSR_ALL);
	}
}

/*
 * (2026-12-16) So many, each within a minute of the one before, and the GPU is given up for the run. It was five with less than ten
 * minutes between them: a core that hung now and then, recovered well each time, would have left the phone without a picture.
 */
#define GEN7_RECOVERIES         8
#define GEN7_RECOVERIES_S       60
static uint32_t gen7_recoveries;
static void gpu_block_stop(void);

static bool
ack_within(uint32_t reg, uint32_t mask, unsigned ms)
{
	for (unsigned i = 0; i < ms * 10; i++) {
		if ((G(reg) & mask) == mask) {
			return true;
		}
		sleep_us(100);
	}
	return false;
}

/*
 * A core that stopped answering (the ring full, or a wait of a second that came to nothing: iokit BoardGPU.cpp), reset and
 * started again. True: it takes commands again, and every submission it had been given is done (given up). Called with
 * the service's lock held; preemption's poll is kept out by its own lock.
 */
bool
gen7_gpu_recover(void)
{
	static uint64_t recovered;
	uint64_t now, ns;
	bool halted, ok;

	if (!kept) {
		return false;
	}
	/* (so many in a row: a minute without one, and the count starts again) */
	now = mach_absolute_time();
	absolutetime_to_nanoseconds(now - recovered, &ns);
	if (ns >= GEN7_RECOVERIES_S * NSEC_PER_SEC) {
		gen7_recoveries = 0;
	}
	recovered = now;
	if (gen7_recoveries >= GEN7_RECOVERIES) {
		say("gpu: the 3D core has been recovered %u times in this run: given up\n", gen7_recoveries);
		return false;
	}
	gen7_recoveries++;
	say("gpu: RECOVERY %u: the core is halted, reset and started again\n", gen7_recoveries);
	aperture(PIPE_NONE);
	Gw(G7_CP_SQE_CNTL, 0);
	core_runs = false;
	/* a6xx_bus_clear_pending_transactions (a7xx and later): the RBBM's port, then the GBIF's client and arbiter halted */
	Gw(G7_RBBM_GBIF_HALT, 1);
	halted = ack_within(G7_RBBM_GBIF_HALT_ACK, 1, 100);
	Gw(G7_GBIF_HALT, 1);
	halted = ack_within(G7_GBIF_HALT_ACK, 1, 100) && halted;
	Gw(G7_GBIF_HALT, 2);
	halted = ack_within(G7_GBIF_HALT_ACK, 2, 100) && halted;
	Gw(G7_GBIF_HALT, 0);
	/* a6xx_recover's soft reset */
	Gw(G7_RBBM_SW_RESET_CMD, 1);
	(void)G(G7_RBBM_SW_RESET_CMD);
	sleep_us(100);
	Gw(G7_RBBM_SW_RESET_CMD, 0);
	(void)G(G7_RBBM_SW_RESET_CMD);
	sleep_us(10);
	if (space_faulted(&core_space)) {
		wr(smmu + smmu_context(&core_space) + SMMU_CB_FSR, SMMU_FSR_ALL);
	}
	say("gpu: reset: the bus %s; status %08x int %08x\n", halted ? "halted" : "NOT acknowledged halted (reset anyway)",
	    G(G7_RBBM_STATUS), G(G7_RBBM_INT_0_STATUS));
	ok = core_hw_start();
	if (ok) {
		ring_command(CP_SET_SECURE_MODE, 1);
		ring(0);
		ok = ring_run("leave secure mode again (recovery)");
	}
	/* every submission given up as done (msm recover_worker): the waits end; the rings' read positions back at 0 */
	*(volatile uint32_t *)(core_scratch.memory + FENCE_AT) = fence;
	*(volatile uint32_t *)(core_scratch.memory + BV_FENCE_AT) = fence;
	to_memory(core_scratch.memory, 4096);
	say("gpu: RECOVERY %u: %s (status %08x; submissions up to %u given up as done)\n", gen7_recoveries,
	    ok ? "THE 3D CORE TAKES COMMANDS AGAIN" : "FAILED: the GPU is given up for this run", G(G7_RBBM_STATUS), fence);
	return ok;
}

static void gov_end(void);

static bool
all_done(void)
{
	return gen7_gpu_done(fence);
}

void
gen7_gpu_stop(void)
{
	if (kept) {
		uint32_t waited = 0;

		kept = false;
		while (!all_done() && waited < 5000) {
			sleep_us(100);
			waited++;
		}
		gov_end();
		say("the run is about to end: the GPU is given back (%s)\n", all_done() ? "idle" : "STILL AT WORK");
		gpu_block_stop();
	}
}

/* ---- the way back --------------------------------------------------------------------------------- */

/* nothing of the GPU block may outlive the kernel that started it: its SMMU context points into our memory */
static void
gpu_block_stop(void)
{
	if (core_runs) {
		bool halted;

		/* a6xx_bus_clear_pending_transactions: its bus emptied, then let go again: the GMU does not slumber over a halted one */
		Gw(G7_CP_SQE_CNTL, 0);
		Gw(G7_GBIF_HALT, 1);
		halted = wait_bits(gpu + 4UL * G7_GBIF_HALT_ACK, 1, 1, 100);
		Gw(G7_GBIF_HALT, 2);
		halted = wait_bits(gpu + 4UL * G7_GBIF_HALT_ACK, 2, 2, 100) && halted;
		Gw(G7_GBIF_HALT, 0);
		say("stop: the 3D core's bus %s\n", halted ? "is empty" : "DOES NOT EMPTY");
		core_runs = false;
	}
	if (core_powered && gmu_runs) {
		uint32_t empty[2] = { 0, 0 };

		Gw(G7_GMU_HOST2GMU_INTR_SET, 1u << 31);         /* OOB GPU clear */
		sleep_ms(5);
		hfi_send("prepare slumber", HFI_MSG_PREPARE_SLUMBER, empty, 2);
		core_powered = false;
	}
	if (gmu_runs) {
		Gw(G7_GMU_CM3_SYSRESET, 1);
		gmu_runs = false;
		if (!(R(G7_GPU_RSCC_RSC_STATUS0_DRV0) & (1u << 16))) {
			Gw(G7_GMU_RSCC_CONTROL_REQ, 1);
			wait_bits(gpu + RSCC_OFFSET + 4UL * G7_GPU_RSCC_RSC_STATUS0_DRV0, 1u << 16, 1u << 16, 10);
			Gw(G7_GMU_RSCC_CONTROL_REQ, 0);
		}
	}
	if (gmu_space_on) {
		space_off(&gmu_space, GMU_MATCH);
		gmu_space_on = false;
	}
	if (core_space_on) {
		wr(smmu + SMMU_SMR(CORE_LPAC_MATCH), 0);
		wr(smmu + SMMU_S2CR(CORE_LPAC_MATCH), SMMU_S2CR_FAULT);
		space_off(&core_space, CORE_MATCH);
		core_space_on = false;
	}
	if (zap_loaded) {
		uint64_t answer = 0;

		say("stop: the zap shader given up: %d\n", scm(SCM_64 | SCM_SIP | SCM_CALL(2, 6), SCM_ONE_VALUE, PAS_GPU, 0, 0,
		    &answer));
		zap_loaded = false;
	}
	if (rd(gpu + GX_GDSCR_OFFSET) & GDSC_POWER_ON) {
		say("stop: the 3D core keeps its power (gx %08x)\n", rd(gpu + GX_GDSCR_OFFSET));
	}
	if (cx_on() && !cx_off_done) {
		wr(gpucc + CX_GDSCR, rd(gpucc + CX_GDSCR) | GDSC_SW_COLLAPSE);
		cx_off_done = true;
	}
	say("stop: the GPU block given back (cx %08x)\n", rd(gpucc + CX_GDSCR));
}

/* on the way back to the loader, with no time for asking: the GMU out of our memory */
void
hakios_gen7_quiesce(void)
{
	if (gpu == 0) {
		return;
	}
	if (gmu_runs) {
		wr(gpu + 4UL * G7_GMU_CM3_SYSRESET, 1);
		gmu_runs = false;
	}
	if (gmu_space_on) {
		wr(smmu + smmu_context(&gmu_space) + SMMU_CB_SCTLR, 0);
		gmu_space_on = false;
	}
	if (core_runs) {
		wr(gpu + 4UL * G7_CP_SQE_CNTL, 0);
		core_runs = false;
	}
	if (core_space_on) {
		wr(smmu + smmu_context(&core_space) + SMMU_CB_SCTLR, 0);
		core_space_on = false;
	}
}

static void gov_start(void);

void
hakios_gen7_init(void)
{
	static bool (*const phases[])(void) = { phase_power, phase_gmu_firmware, phase_gmu_start, phase_core_power,
		phase_core_start, phase_core_commands };
	static const char *const names[] = { "power", "GMU firmware", "GMU start", "3D core power", "3D core start",
		"3D core commands" };
	uint32_t last = 0;

	{
		/* (12377) gpu=1, as upstream's boards: every phase, and the GPU kept for the window server */
		uint32_t on = 0;

		if (!PE_parse_boot_argn("gpu7", &last, sizeof(last)) || last == 0) {
			if (!(PE_parse_boot_argn("gpu", &on, sizeof(on)) && on)) {
				return;
			}
			last = 6;
			gen7_by_gpu = true;
		}
	}
	gcc = ml_io_map(GCC_PHYS, GCC_SIZE);
	gpucc = ml_io_map(GPUCC_PHYS, GPUCC_SIZE);
	gpu = ml_io_map(GPU_PHYS, GPU_SIZE);
	smmu = ml_io_map(SMMU_PHYS, SMMU_SIZE);
	say("Adreno 750 (giuliac): phases 1..%u\n", last);
	for (phase = 1; phase <= last && phase <= sizeof(phases) / sizeof(phases[0]); phase++) {
		if (!phases[phase - 1]()) {
			say("phase %u (%s) FAILED\n", phase, names[phase - 1]);
			break;
		}
		say("phase %u (%s) done\n", phase, names[phase - 1]);
	}
	if (gen7_by_gpu && phase > sizeof(phases) / sizeof(phases[0]) && core_runs) {
		va_free[0].start = DADA_ADDRESSES_START;
		va_free[0].size = DADA_ADDRESSES_SIZE;
		va_free_count = 1;
		bzero((void *)core_scratch.memory, 4096);
		to_memory(core_scratch.memory, 4096);
		kept = true;
		{
			/* the submission path once, with a command buffer of ours: a word written, the fence back */
			volatile uint32_t *ib = (volatile uint32_t *)(core_scratch.memory + 0x2000);
			volatile uint32_t *word = (volatile uint32_t *)(core_scratch.memory + 0x1004);
			uint64_t address = CORE_SCRATCH_ADDRESS + 0x2000;
			uint32_t words = 4, f;

			*word = 0;
			ib[0] = 7u << 28 | 3 | odd_parity(3) << 15 | CP_MEM_WRITE << 16 | odd_parity(CP_MEM_WRITE) << 23;
			ib[1] = CORE_SCRATCH_ADDRESS + 0x1004;
			ib[2] = 0;
			ib[3] = 0x1b0c0de1;
			to_memory(core_scratch.memory, CORE_SCRATCH_SIZE);
			f = gen7_gpu_submit(&address, &words, 1);
			for (int i = 0; i < 10000 && !gen7_gpu_done(f); i++) {
				sleep_us(100);
			}
			to_memory(core_scratch.memory + 0x1000, 64);
			say("submission %u: %s, the word %08x (%s)\n", f, gen7_gpu_done(f) ? "done" : "NOT DONE", *word,
			    *word == 0x1b0c0de1 ? "AN INDIRECT BUFFER RAN" : "not written");
			if (!gen7_gpu_done(f) || *word != 0x1b0c0de1) {
				gen7_gpu_report("the first submission");
				kept = false;
				gpu_block_stop();
				say("done: the GPU is not offered to the system\n");
				return;
			}
		}
		say("THE GPU STAYS ON for the system to draw with: the service HakiosGPU\n");
		HakiosGPUStart();
		gov_start();
		say("done\n");
		return;
	}
	gpu_block_stop();
	say("done\n");
}

/*
 * For the governor: how long the 3D core has worked in all, in microseconds (each submission's
 * own start and end stamps, as the 5 s lines count them; brought up to date at every submission), the speeds there are,
 * and a new speed for it: a6xx_hfi_set_freq's message to the GMU (GX_BW_PERF_VOTE), which Linux sends whenever
 * devfreq picks another level. The GMU moves the clock and its supply itself.
 */
static uint64_t
hakios_gen7_busy_us(void)
{
	return busy_ticks * 10 / 192;
}

static LCK_GRP_DECLARE(speed_lock_group, "gpu7-speed");
static LCK_MTX_DECLARE(speed_lock, &speed_lock_group);
static bool speed_closed;               /* the GPU is being given back */

static bool
hakios_gen7_set_speed(uint32_t index)
{
	uint32_t vote[4] = { 0, 1, index, 0 };  /* {header, ack_type blocking, freq index, bw index} (see the first vote) */
	bool ok;

	if (index < 1 || index >= GPU_SPEEDS) {
		return false;
	}
	vote[3] = gpu_bus_index(index);         /* a6xx_gmu_set_freq: the OPP's bandwidth's index, with every speed */
	lck_mtx_lock(&speed_lock);
	ok = !speed_closed && core_powered && gmu_runs;
	if (ok) {
		hfi_quiet = true;
		ok = hfi_send("a speed", HFI_MSG_GX_BW_PERF_VOTE, vote, 4);
		hfi_quiet = false;
		speed_from = speed_to;
		speed_to = index;
		speed_voted = mach_absolute_time();
	}
	lck_mtx_unlock(&speed_lock);
	return ok;
}

/*
 * The governor, adreno_gen8.c's (which tells what each part is for): the 3D core's speed by its load and by how long its longest
 * submission took, never above gpu7_speed less the thermal guard's steps; gpu7_gov=0: gpu7_speed all along.
 */
extern uint32_t hakios_thermal_guard(void);
static TUNABLE(uint32_t, gpu_gov_on, "gpu7_gov", 1);
/*
 * (2026-12-14, owner: "liquid glass always lags a bit") A glass animation starts after a pause: the core rested at 222 MHz,
 * woke at 646 and was looked at again only 50 ms -- six frames at 120 Hz -- later, so the first frames of every animation
 * were drawn slow (the logs: 1.4-3.8 ms a frame waiting for the GPU, most of the time at 222-422 MHz). Now it wakes at
 * gpu7_wake_mhz (902) and is looked at every gpu7_look_ms (16): it follows the work within two frames, up and down. The
 * waits below are times now, whatever the look: resting after 300 ms of nothing, down after 200 ms, stuck after 5 s.
 * gpu7_look_ms=50 gpu7_wake_mhz=646: as before.
 */
static TUNABLE(uint32_t, gov_look_ms, "gpu7_look_ms", 16);
static TUNABLE(uint32_t, gov_wake_mhz, "gpu7_wake_mhz", 680);
#define GOV_LOOK_MS             (gov_look_ms >= 4 && gov_look_ms <= 200 ? gov_look_ms : 16)
#define GOV_IDLE_LOOKS          ((300 + GOV_LOOK_MS - 1) / GOV_LOOK_MS)
#define GOV_REST                2               /* 310 MHz */
/* the least while something is drawn: gpu7_least=N, an index in gpu_speeds (6: 578 MHz; 4, 422, waited 2.7 ms for a frame) */
static TUNABLE(uint32_t, gov_least, "gpu7_least", 6);
#define GOV_LEAST               (gov_least >= 1 && gov_least < GPU_SPEEDS ? gov_least : 4)
#define GOV_LOAD                50
#define GOV_JUMP                85
#define GOV_DOWN_LOOKS          ((200 + GOV_LOOK_MS - 1) / GOV_LOOK_MS)
#define GOV_STUCK_LOOKS         (5000 / GOV_LOOK_MS)            /* 5 s (the service resets a core after 3: BoardGPU.cpp GPU_STUCK_MS) */

/* the first speed at least gpu7_wake_mhz (646 MHz, as before, if none is) */
static uint32_t
gov_wake_index(void)
{
	for (uint32_t i = 1; i < GPU_SPEEDS && i < GPU_SPEEDS_MAX; i++) {
		if (gpu_speeds[i].hz / 1000000 >= gov_wake_mhz) {
			return i;
		}
	}
	return 7;
}
#define GOV_SAY_MS              30000
/*
 * (12-07) The frame's own time. By load alone the core stood at 422 MHz nearly always (a frame every 17-100 ms is 8-
 * 50 % of the time) while each frame took ~8 ms of the core there: 8 ms between a touch and the screen, half a 60 Hz
 * frame. Now also: the speed at which the longest submission since the last look would have taken gpu7_frame_us
 * (default 4 ms; 0 = by load alone, as before) -- up at once, down as before (after GOV_DOWN_LOOKS).
 */
static TUNABLE(uint32_t, gpu_frame_us, "gpu7_frame_us", 4000);
/*
 * (giuliac, 2026-12-29, the owner: "tone the heat down without performance penalties") A still home screen draws 10 small frames a
 * second. That was never the 300 ms of nothing the rest waits for: the core stood at 578 to 680 MHz, with their voltage and
 * the memory's bandwidth, for 2 s of work in 30, and it is never switched off between frames. Now, with no finger on the
 * screen for gpu7_calm_ms (1000) and a load under gpu7_calm_load per cent of the resting speed over the last half second, the least is
 * the resting speed, and a submission may take gpu7_calm_us (12000, within a 60 Hz refresh). A finger, four looks in a row with work
 * (64 ms of an animation) or a longer submission has the old rule at the next look; what begins after a rest wakes at
 * gpu7_wake_mhz as before -- unless no finger was there and it follows a rest that ended less than 3 s ago with little drawn since:
 * a redraw or two a second (a lock screen) woke it to 680 MHz for 200 ms each time, 14 s of 32. gpu7_calm=0: as before.
 */
static TUNABLE(uint32_t, gov_calm_on, "gpu7_calm", 1);
static TUNABLE(uint32_t, gov_calm_ms, "gpu7_calm_ms", 1000);
static TUNABLE(uint32_t, gov_calm_us, "gpu7_calm_us", 12000);
/*
 * (Looks with any work were counted at first, 10 of 32 at most: never calm on the home screen, though its 10 frames a second are 4 % of the
 * core at 578 MHz; and the way down was only counted in looks with work. Now the load itself: 60 small frames a second are 30 %.)
 */
static TUNABLE(uint32_t, gov_calm_load, "gpu7_calm_load", 22);
#define GOV_CALM_WORK_US        500             /* a look with less is no part of an animation */
static uint32_t looks_all, looks_work, looks_row, looks_long, load_most;        /* (the 30 s line) */
extern bool hakios_cpu_touched(uint32_t within_ms);      /* cpufreq.c */
static uint32_t calm_looks;             /* looks at the calm least (the 30 s line) */
static uint32_t frame_raised;           /* looks that went higher for a frame's time than load would have (the 30 s line) */

static bool
gov_to(uint32_t *now_at, uint32_t index, uint32_t *votes)
{
	if (index == *now_at) {
		return true;
	}
	if (!hakios_gen7_set_speed(index)) {
		return false;
	}
	*now_at = index;
	(*votes)++;
	return true;
}

static void
gov_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint32_t top = gpu_speed_index >= 1 && gpu_speed_index < GPU_SPEEDS ? gpu_speed_index : 1, at = top, votes = 0, quiet = 0;
	uint32_t down = 0, down_most = 0, submitted = gov_submissions, ms_at[GPU_SPEEDS_MAX] = { 0 }, done = 0, stuck = 0;
	uint64_t busy = hakios_gen7_busy_us(), then = mach_absolute_time(), said = then, worked = 0, ns;
	uint32_t worked_looks = 0xffffffffu;    /* a bit a look, the last one lowest: whether it had work */
	uint64_t woke_ms = 0;                   /* when it last came out of a rest */
	uint32_t load_avg = 100 * 64, rest_load = 100;               /* per cent of the resting speed, over about half a second */

	for (;;) {
		uint64_t now, busy_now, took, us, longest_us;
		uint32_t guard, cap, submitted_now, load, want, need, done_now, least, frame_us;
		bool rested = false, calm;

		if (quiet >= GOV_IDLE_LOOKS) {
			if (!gov_to(&at, GOV_REST, &votes)) {
				break;
			}
			gov_resting = true;
			__asm__ volatile ("dmb ish");
			assert_wait_timeout((event_t)&gov_event, THREAD_UNINT, GOV_SAY_MS, NSEC_PER_MSEC);
			if (gov_submissions != submitted) {
				clear_wait(current_thread(), THREAD_AWAKENED);
			}
			thread_block(THREAD_CONTINUE_NULL);
			gov_resting = false;
			rested = true;
		} else {
			assert_wait_timeout((event_t)&gov_event, THREAD_UNINT, GOV_LOOK_MS, NSEC_PER_MSEC);
			thread_block(THREAD_CONTINUE_NULL);
		}
		if (!kept || speed_closed) {
			return;
		}
		report_fault();
		now = mach_absolute_time();
		absolutetime_to_nanoseconds(now - then, &ns);
		then = now;
		us = ns / 1000;
		ms_at[at] += (uint32_t)(us / 1000);
		busy_now = hakios_gen7_busy_us();
		took = busy_now - busy;
		busy = busy_now;
		worked += took;
		longest_us = longest_ticks * 10 / 192;  /* (racing a submission's times_add() loses at most one look's longest) */
		longest_ticks = 0;
		submitted_now = gov_submissions;
		guard = hakios_thermal_guard();
		cap = top > guard ? top - guard : 1;
		cap = MAX(cap, MIN(top, GOV_LEAST));
		worked_looks = worked_looks << 1 | (took >= GOV_CALM_WORK_US);
		if (us != 0) {
			uint32_t here = (uint32_t)MIN(100 * 64, took * 100 * 64 / us * (gpu_speeds[at].hz / 1000000) / (gpu_speeds[GOV_REST].hz / 1000000));
			uint32_t weight = (uint32_t)MIN(us / 1000, 500);

			load_avg = (load_avg * (500 - weight) + here * weight) / 500;
			rest_load = load_avg / 64;
			load_most = MAX(load_most, rest_load);
		}
		calm = gov_calm_on && longest_us <= gov_calm_us && (worked_looks & 0xf) != 0xf &&
		    rest_load <= gov_calm_load && !hakios_cpu_touched(gov_calm_ms);
		least = calm ? MIN(GOV_REST, GOV_LEAST) : GOV_LEAST;
		frame_us = calm && gpu_frame_us != 0 ? MAX(gov_calm_us, gpu_frame_us) : gpu_frame_us;
		calm_looks += calm;
		looks_all++;
		looks_work += worked_looks & 1;
		looks_row += (worked_looks & 0xf) == 0xf;
		looks_long += longest_us > gov_calm_us;
		done_now = scratch_word(FENCE_AT);
		if (done_now != done || took != 0 || all_done()) {
			done = done_now;
			stuck = 0;
		} else if (++stuck == GOV_STUCK_LOOKS) {
			say("gov: the core has had work for %u s and has done none of it: the resting speed until it does\n",
			    (unsigned)(GOV_STUCK_LOOKS * GOV_LOOK_MS / 1000));
		}

		if (stuck >= GOV_STUCK_LOOKS) {
			quiet = down = down_most = 0;
			if (!gov_to(&at, MIN(cap, GOV_REST), &votes)) {
				break;
			}
		} else if (submitted_now == submitted && took == 0) {
			/* nothing new; what was given may still be at work: a long submission is counted only once it is over */
			if (all_done()) {
				quiet++;
				if (calm && at > GOV_REST && ++down >= GOV_DOWN_LOOKS) {
					/* (between two frames of a calm screen: down here too, to the most a look with work wanted) */
					uint32_t to = MAX(down_most, MIN(cap, least));

					down = down_most = 0;
					if (to < at && !gov_to(&at, to, &votes)) {
						break;
					}
				}
			} else {
				quiet = 0;
				if (!gov_to(&at, cap, &votes)) {
					break;
				}
			}
		} else if (rested || quiet >= GOV_IDLE_LOOKS) {
			uint64_t now_ms;
			bool ticking;

			absolutetime_to_nanoseconds(now, &now_ms);
			now_ms /= NSEC_PER_MSEC;
			ticking = calm && woke_ms != 0 && now_ms - woke_ms < 3000;
			woke_ms = now_ms;
			quiet = down = down_most = 0;
			if (!gov_to(&at, MIN(cap, ticking ? GOV_REST : gov_wake_index()), &votes)) {
				break;
			}
		} else {
			quiet = 0;
			load = us != 0 ? (uint32_t)MIN(100, took * 100 / us) : 0;
			/* (calm: one small frame fills half a look by itself; its time and the half second's load are what count) */
			need = calm ? 0 : (uint32_t)((uint64_t)(gpu_speeds[at].hz / 1000000) * load / GOV_LOAD);
			if (frame_us != 0 && longest_us > frame_us) {
				uint32_t frame_need = (uint32_t)MIN((uint64_t)(gpu_speeds[at].hz / 1000000) * longest_us / frame_us, 100000);

				if (frame_need > need) {
					need = frame_need;
					frame_raised++;
				}
			}
			for (want = MIN(cap, least); want < cap && gpu_speeds[want].hz / 1000000 < need; want++) {
			}
			if (load >= GOV_JUMP) {
				want = cap;
			}
			if (want >= at || at > cap) {
				down = down_most = 0;
			} else {
				down_most = MAX(down_most, want);
				if (++down < GOV_DOWN_LOOKS) {
					want = at;
				} else {
					want = down_most;
					down = down_most = 0;
				}
			}
			if (!gov_to(&at, want, &votes)) {
				break;
			}
		}
		submitted = submitted_now;
		absolutetime_to_nanoseconds(now - said, &ns);
		if (ns >= GOV_SAY_MS * 1000000ull) {
			char line[150] = "";
			size_t n = 0;

			for (uint32_t i = 1; i < GPU_SPEEDS && i < GPU_SPEEDS_MAX && n < sizeof(line) - 1; i++) {
				if (ms_at[i] != 0) {
					n += (size_t)snprintf(line + n, sizeof(line) - n, " %u:%u", gpu_speeds[i].hz / 1000000, ms_at[i]);
				}
			}
			say("gov: %llu s, worked %llu ms, %u votes, %u looks raised for a frame's time (%u us), %u calm, guard %u; MHz:ms%s\n",
			    ns / NSEC_PER_SEC, worked / 1000, votes, frame_raised, gpu_frame_us, calm_looks, guard, line);
			say("gov: %u looks, %u with work, %u after four in a row, %u with a submission over %u us; load at rest speed %u%%, most %u%%\n",
			    looks_all, looks_work, looks_row, looks_long, gov_calm_us, rest_load, load_most);
			looks_all = looks_work = looks_row = looks_long = load_most = 0;
			frame_raised = calm_looks = 0;
			bzero(ms_at, sizeof(ms_at));
			worked = 0;
			votes = 0;
			said = now;
		}
	}
	/* a message refused or not answered: the speed is whatever it is, and stays (no more is asked of the GMU) */
	say("gov: the GMU did not take a speed: the governor ends (last known %u MHz)\n", gpu_speeds[at].hz / 1000000);
}

static void
gov_start(void)
{
	thread_t thread;

	if (!gpu_gov_on) {
		say("gov: off (gpu7_gov=0): %u MHz all along\n", gpu_speeds[gpu_speed_index < GPU_SPEEDS ? gpu_speed_index : 1].hz / 1000000);
		return;
	}
	if (kernel_thread_start(gov_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_set_thread_name(thread, "gpu7 governor");
		thread_deallocate(thread);
		say("gov: the 3D core's speed by its load: rest %u MHz, at least %u, to %u\n", gpu_speeds[GOV_REST].hz / 1000000,
		    gpu_speeds[GOV_LEAST].hz / 1000000, gpu_speeds[gpu_speed_index < GPU_SPEEDS ? gpu_speed_index : 1].hz / 1000000);
	}
}

/* the GPU is given back: no speed is asked for any more, and the message under way is over */
static void
gov_end(void)
{
	lck_mtx_lock(&speed_lock);
	speed_closed = true;
	lck_mtx_unlock(&speed_lock);
	thread_wakeup((event_t)&gov_event);
}

/* (12377) adreno.c's hakios_gpu_ready() on a gen8 board */
bool gen7_gpu_ready(void);
bool
gen7_gpu_ready(void)
{
	return hakios_gen7_ready();
}
