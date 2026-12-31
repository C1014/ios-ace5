/*
 * The SM8650's video codec ("Iris33"; the OnePlus Ace 5): so far its power, its firmware and the first words with it. Without boot-arg vidc=
 * nothing here runs.
 *
 *   vidc=1    a look, reading only: the clock controller's and GCC's state, the rails' and the bus's places in the command database
 *   vidc=2    switched on, the firmware loaded and started, asked for its version, and all of it switched off again
 *   vidc=4    for iOS: /dev/hakios-vidc (sys/board/vidc.h), and the chip switched on only while somebody decodes
 *   vidc=3    2, and the test clips decoded (fw/vidc_test0.bin to 2: H.264, HEVC, VP9), every picture's CRC against FFmpeg's
 *
 * The order and the numbers are those of Qualcomm's own driver for this chip (video-driver: msm_vidc_iris33.c, pineapple.c, firmware.c,
 * venus_hfi_queue.c, hfi_packet.c), of its clock driver (videocc-pineapple.c, gcc-pineapple.c) and of the phone's device tree (qcom,vidc@aa00000):
 *
 *   the bus and the rails voted; mvs0c's GDSC (the controller); AXI and mvs0c held in reset for a millisecond; their clocks; mvs0's GDSC (the
 *   codec) and clock, from PLL0 at 588 MHz, which the lowest voltage step carries; a dozen settings; then TrustZone (PAS 9) takes vpu33_4v.mbn
 *   into the tree's video_region, checks its signature and lets the firmware go. It is told where three queues in memory are (commands, answers,
 *   debug) and sets a bit when it is ready. A message is a header and packets; a register rings its bell.
 *
 * Its memory goes through the SoC's SMMU as streams 0x1940 (its own tables, the bitstream) and 0x1947 (pictures), in the bank the touch screen,
 * the Wi-Fi chip and the cameras share (synaptics.c). They live in that bank's first gigabyte; the second and the third are the video chip's alone
 * (under 0x25800000 its firmware takes addresses for protected ones, and Android ends at 0xe0000000).
 *
 * A session, as Android's driver has it with the decoder (msm_vdec.c): opened with a codec; the memory the chip works in given ("internal
 * buffers": sizes below); the settings of the stream it may be told of later; the input started and the first data given. The firmware reads the
 * headers, says what the picture is (HFI_CMD_SETTINGS_CHANGE) and stops; then the output's format, the reference pictures' memory, and both go on.
 * Pictures come out plain (NV12, or P010 for ten bits) and in the order they are shown in; the references stay in the chip's own compressed form.
 * The firmware is the phone's own file, out of its vendor partition: fw/vpu33_4v.mbn in the small image, never published.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/crc.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <miscfs/devfs/devfs.h>
#include <sys/board/input.h>            /* hakios_rpmh_lock() */
#include <sys/board/vidc.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>

#include "kernel.h"
#include "board.h"
#include "mmio.h"
#include "cmd_db.h"
#include "rpmh.h"
#include "scm.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_wcomb(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t va);
extern void flush_dcache64(addr64_t addr, unsigned count, int phys);
extern bool hakios_touch_smmu_gigabyte(uint32_t n, uint64_t l2, uint32_t *bank);
extern void hakios_touch_smmu_forget(void);
extern void hakios_scm_serialize(bool enter);           /* mpss.c: one TrustZone call at a time, whoever makes it */
extern uint32_t hakios_touch_smmu_fault(uint64_t *address, uint32_t *how);
extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);
extern void hakios_tl(const char *format, ...) __printflike(1, 2);
#define say(...)                hakios_tl("vidc: " __VA_ARGS__)

#define VPU_PHYS                0x0aa00000UL
#define VPU_SIZE                0x000f0000UL
#define VIDEOCC_PHYS            0x0aaf0000UL
#define VIDEOCC_SIZE            0x10000UL
#define GCC_VIDEO_AHB           0x32004         /* the clock controller's own bus clock: without it a read of its registers never comes back */
#define GCC_VIDEO_XO            0x32030         /* (both off at our start: Linux's gcc driver switches them on for good at its own) */
#define GCC_VIDEO_AXI0          0x32018         /* bit 0 on, bit 2 its reset */
#define CC_MVS0C_GDSCR          0x804c
#define CC_MVS0_GDSCR           0x80a4
#define CC_MVS0C                0x8064          /* bit 0 on, bit 2 its reset */
#define CC_MVS0                 0x80b8
#define CC_XO                   0x8124
#define CC_AHB                  0x80f4
#define CC_SLEEP                0x8150
#define CC_MVS0_RCG             0x8000
#define RUNS_NOT                (1u << 31)
#define CORNER_NOMINAL          256

#define CPU_CS                  0xa0000
#define UC_SIZE_REG             (CPU_CS + 0x68)
#define UC_ADDR                 (CPU_CS + 0x64)
#define CTRL_INIT               (CPU_CS + 0x48)
#define CTRL_STATUS             (CPU_CS + 0x4c)
#define QTBL_INFO               (CPU_CS + 0x50)
#define QTBL_ADDR               (CPU_CS + 0x54)
#define SFR_ADDR                (CPU_CS + 0x5c)
#define MMAP_ADDR               (CPU_CS + 0x60)
#define SOFTINT_CLEAR           (CPU_CS + 0x1c)
#define H2X_SOFTINT_ENABLE      (CPU_CS + 0x148)
#define BELL                    (CPU_CS + 0x150)
#define X2RPMH                  (CPU_CS + 0x168)
#define WRAPPER                 0xb0000
#define INTR_STATUS             (WRAPPER + 0x0c)
#define INTR_MASK               (WRAPPER + 0x10)
#define TZ_CPU_STATUS           0xc0010         /* bit 0: its processor waits */
#define CORE_POWER              (WRAPPER + 0x80)
#define NOC                     0x10000
#define READY                   0x1u
#define IDLE                    0x40000000u
#define TROUBLE                 0xeu            /* fatal; no region for the queues; a fence queue */

#define PAS_VIDEO               9
#define FW_PHYS                 0x9bb00000UL    /* the tree's video_region */
#define FW_SIZE                 0x00800000UL
#define SCM_VIDEO_VAR           SCM_CALL(0xc, 8)

#define SMMU_PHYS               0x15000000UL
#define IOVA                    0x40000000u     /* gigabytes 1 and 2 of the bank */
#define GIGABYTES               2
#define SHARED                  0x300000u       /* the region the firmware is told of, at IOVA */
#define QUEUE_BYTES             (1024 * 50 * 16)
#define SFR_AT                  (SHARED - 0x3000)
#define MMAP_AT                 (SHARED - 0x1000)

struct queue_table {
	uint32_t version, size, first, header_size, count, active;
	uint64_t unused;
	char name[256];
};
struct queue_header {
	uint32_t status, start, type, words, packet, dropped, rx_mark, tx_mark, rx_ask, tx_ask, rx_irq, tx_irq, read, write;
};
struct message {
	uint32_t size, session, id, reserved[4], packets;
};
struct packet {
	uint32_t size, type, flags, payload, port, id, reserved[2];
};
enum { COMMANDS, ANSWERS, DEBUG, QUEUES };
#define QUEUES_AT               ((uint32_t)((sizeof(struct queue_table) + QUEUES * sizeof(struct queue_header) + 63) & ~63u))

#define HFI_CMD_INIT            0x01000001u
#define HFI_IMAGE_VERSION       0x03000001u
#define HFI_POWER_COLLAPSE      0x03000002u     /* the codec off between pictures */
#define HFI_UBWC_FIRST          0x03000003u     /* channels, mal length, highest bank bit, swizzle 1, 2, 3, spreading: seven in a row */
#define HFI_WANT_INTERRUPT      1u
#define HFI_WANT_ANSWER         2u
#define HFI_KEEP                4u
#define HFI_GET                 8u
#define HFI_NONE                0u
#define HFI_U32                 1u

static uint32_t level;
static uint32_t codec_off_between = 1;   /* the firmware switches the codec off between pictures (vidc_pc=0: it does not) */
static vm_offset_t vpu, cc, gcc, db, rsc, smmu, shared;
static uint32_t bank, message_id, packet_id;
static const uint32_t streams[2] = { 0x1940, 0x1947 };
static uint32_t groups[2] = { ~0u, ~0u };

static void
ms(uint32_t n)
{
	delay_for_interval(n, NSEC_PER_MSEC);
}

static void
bits(vm_offset_t at, uint32_t clear, uint32_t set)
{
	wr(at, (rd(at) & ~clear) | set);
}

static bool
until(vm_offset_t address, uint32_t mask, uint32_t want, uint32_t us)
{
	for (uint32_t t = 0; t < us; t += 20) {
		if ((rd(address) & mask) == want) {
			return true;
		}
		delay_for_interval(20, NSEC_PER_USEC);
	}
	return (rd(address) & mask) == want;
}

/* ---- votes ---- */

static bool
send(uint32_t address, uint32_t value, const char *what)
{
	const char *problem;

	hakios_rpmh_lock();
	problem = hakios_rpmh_send_rsc(rsc, hakios_board()->rpmh.tcs_offset, &address, &value, 1);
	hakios_rpmh_unlock();
	if (problem != NULL) {
		say("%s: RPMh: %s\n", what, problem);
	}
	return problem == NULL;
}

/* (to nominal and left there, as the cameras' driver does: this processor has one vote a rail, and the display's hangs on it) */
static bool
rail(const char *name, bool ask)
{
	uint16_t levels[16];
	unsigned count = 0, at = 0;
	uint32_t address = hakios_cmd_db_levels((const struct cmd_db_header *)db, hakios_board()->rpmh.cmd_db_size, name, levels, 16, &count);

	while (at < count && levels[at] < CORNER_NOMINAL) {
		at++;
	}
	if (address == 0 || at == count) {
		say("%s: no nominal level (%u levels)\n", name, count);
		return false;
	}
	say("%s at %#x: step %u of %u (level %u)%s\n", name, address, at, count, levels[at], ask ? " asked for" : "");
	return !ask || send(address, at, name);
}

/*
 * MM1, the multimedia blocks' way to memory: a switch, not a bandwidth (Linux's interconnect/qcom/pineapple.c, enable_mask): 1 is on. (The others
 * on the way, SH0, MC0 and ACV, are ddr.c's.)
 */
static bool
bus(bool ask)
{
	static const char *const names[] = { "MM1" };

	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		const struct cmd_db_entry *entry = hakios_cmd_db_find((const struct cmd_db_header *)db, hakios_board()->rpmh.cmd_db_size, names[i], CMD_DB_ANY, NULL);

		if (entry == NULL) {
			say("%s: not in the command database\n", names[i]);
			return false;
		}
		if (ask && !send(entry->address, 1u << 30 | 1u << 29 | 1, names[i])) {
			return false;
		}
	}
	say("MM1: %s\n", ask ? "on" : "known");
	return true;
}

/* ---- power and clocks ---- */

static bool
gdsc(uint32_t at, bool on, const char *name)
{
	const uint32_t before = rd(cc + at);

	if (on) {
		wr(cc + at, before | 1u << 11);                         /* (its registers kept: "qcom,retain-regs") */
		wr(cc + at, (before | 1u << 11) & ~(1u | 1u << 1));     /* neither collapsed by us nor by the hardware */
	} else {
		wr(cc + at, before | 1u);
	}
	/* (bit 16: all the way up; bit 15: all the way down. "Not up any more" is not down: its clocks taken then, it never went on again) */
	if (!until(cc + at + 4, 1u << 16 | 1u << 15, on ? 1u << 16 : 1u << 15, 20000)) {
		say("%s: %#x -> %#x, %#x: DOES NOT GO %s\n", name, before, rd(cc + at), rd(cc + at + 4), on ? "ON" : "OFF");
		return false;
	}
	return true;
}

static bool
clock_on(vm_offset_t at, const char *name)
{
	wr(at, rd(at) | 1);
	if (!until(at, RUNS_NOT, 0, 2000)) {
		say("clock %s: %#x: DOES NOT RUN\n", name, rd(at));
		return false;
	}
	return true;
}

/* (GCC's of this block stop by themselves between uses, bit 1: whether they run says nothing, and Linux does not ask: BRANCH_HALT_SKIP) */
static void
gcc_clock_on(uint32_t at)
{
	wr(gcc + at, rd(gcc + at) | 1);
	delay_for_interval(200, NSEC_PER_USEC);
}

/* PLL0 (Lucid OLE; video_cc_pll0_config) and the codec's clock from it */
static bool
codec_clock(void)
{
	/*
	 * 1440 MHz: what Android runs at the rails' nominal level, which is asked for in any case (rail()). The chip sleeps between two pictures, and is
	 * the sooner asleep. vidc_mhz=588, 900, 1140, 1305: Android's other steps.
	 */
	static uint32_t mhz = 0;
	uint32_t l, alpha;

	if (mhz == 0) {
		mhz = 1440;
		PE_parse_boot_argn("vidc_mhz", &mhz, sizeof(mhz));
		mhz = mhz == 588 || mhz == 900 || mhz == 1140 || mhz == 1305 ? mhz : 1440;
	}
	l = mhz * 10 / 192;
	alpha = (uint32_t)(((uint64_t)(mhz * 10 % 192) << 16) / 192);
	const struct { uint32_t off, value; } set[] = {
		{ 0x10, l | 0x44u << 16 | 0x44u << 24 }, { 0x14, alpha }, { 0x20, 0x20485699 }, { 0x24, 0x00182261 }, { 0x28, 0x82aa299c },
		{ 0x2c, 0 }, { 0x30, 3 }, { 0x34, 0x9000 }, { 0x38, 0x34 }, { 0x18, 0 }, { 0x1c, 5 },
	};

	if (!(rd(cc) & (1u << 31)) || !(rd(cc + 4) & 1)) {
		for (unsigned i = 0; i < sizeof(set) / sizeof(set[0]); i++) {
			wr(cc + set[i].off, set[i].value);
		}
		wr(cc, rd(cc) & ~1u);
		wr(cc + 4, 0);
		wr(cc, rd(cc) | 4);
		wr(cc + 4, 1);
		if (!until(cc, 1u << 31, 1u << 31, 2000)) {
			say("PLL0: mode %#x: DOES NOT LOCK\n", rd(cc));
			return false;
		}
		wr(cc + 0x18, rd(cc + 0x18) | 7);
		wr(cc, rd(cc) | 1);
	}
	wr(cc + CC_MVS0_RCG + 4, 1u << 20 | 1u << 8);                   /* source 1: PLL0, undivided; stopped by the hardware between uses */
	wr(cc + CC_MVS0_RCG, rd(cc + CC_MVS0_RCG) | 1);
	if (!until(cc + CC_MVS0_RCG, 1, 0, 2000)) {
		say("the codec's clock source: %#x %#x: NOT SET\n", rd(cc + CC_MVS0_RCG), rd(cc + CC_MVS0_RCG + 4));
		return false;
	}
	say("PLL0 locked at %u MHz\n", mhz);
	return true;
}

/* (AXI's and the controller's, held for two milliseconds) */
static void
resets(void)
{
	wr(gcc + GCC_VIDEO_AXI0, rd(gcc + GCC_VIDEO_AXI0) | 1u << 2);
	wr(cc + CC_MVS0C, rd(cc + CC_MVS0C) | 1u << 2);
	ms(2);
	wr(gcc + GCC_VIDEO_AXI0, rd(gcc + GCC_VIDEO_AXI0) & ~(1u << 2));
	wr(cc + CC_MVS0C, rd(cc + CC_MVS0C) & ~(1u << 2));
}

static bool
power_on(void)
{
	static const struct { uint32_t off, value; } set[] = {          /* pineapple_reg_preset_table */
		{ 0x13030, 0x33332222 }, { 0x13034, 0x44444444 }, { 0x13038, 0x1022 }, { 0x13040, 0 }, { 0x13048, 0xffff },
		{ 0x13430, 0x33332222 }, { 0x13434, 0x44444444 }, { 0x13438, 0x1022 }, { 0x13440, 0 }, { 0x13448, 0xffff }, { 0xa013c, 0x99 },
	};

	if (!bus(true) || !rail("mmcx.lvl", true) || !rail("mxc.lvl", true) || !gdsc(CC_MVS0C_GDSCR, true, "mvs0c's GDSC")) {
		return false;
	}
	/*
	 * Three clocks Linux keeps on for good (video_cc_pineapple_fixup()): without them the chip decodes as long as there is something to do, and
	 * the first pauses between packets take the phone down (2026-12-31)
	 */
	say("the controller's own clocks: bus %#x, crystal %#x, sleep %#x\n", rd(cc + CC_AHB), rd(cc + CC_XO), rd(cc + CC_SLEEP));
	bits(cc + CC_AHB, 0, 1);
	bits(cc + CC_XO, 0, 1);
	bits(cc + CC_SLEEP, 0, 1);
	resets();
	gcc_clock_on(GCC_VIDEO_AXI0);
	if (!codec_clock() || !clock_on(cc + CC_MVS0C, "video_cc_mvs0c") ||
	    !gdsc(CC_MVS0_GDSCR, true, "mvs0's GDSC") || !clock_on(cc + CC_MVS0, "video_cc_mvs0")) {
		return false;
	}
	vpu = vpu != 0 ? vpu : ml_io_map(VPU_PHYS, VPU_SIZE);
	say("on: core power %#x, status %#x\n", rd(vpu + CORE_POWER), rd(vpu + CTRL_STATUS));
	wr(vpu + WRAPPER + 0x88, rd(vpu + WRAPPER + 0x88) & ~0x11u);
	for (unsigned i = 0; i < sizeof(set) / sizeof(set[0]); i++) {
		wr(vpu + set[i].off, set[i].value);
	}
	wr(vpu + NOC + 0xa018, 1);              /* the network's error log: cleared, and told to stop at an error */
	wr(vpu + NOC + 0xa008, 3);
	wr(vpu + NOC + 0x7040, 1);
	/* (its interrupt stays masked: it is asked) */
	return true;
}

/*
 * Rest, when nobody decodes: every clock of the chip's stopped, the PLL off. Its power stays on (the controller's: the codec's is off by the firmware's
 * hand whenever there is nothing to decode). Switched off for good as Android does it (__power_off_iris33()) the controller's GDSC never went on again,
 * whatever was tried (2026-12-31), and what was done to a chip without power then took the phone down. False: it is not idle, and goes on.
 */
static bool
clocks_off(void)
{
	uint32_t t;

	for (t = 0; t < 100 && (!(rd(vpu + CTRL_STATUS) & IDLE) || !(rd(vpu + TZ_CPU_STATUS) & 1) || (rd(vpu + CORE_POWER) & 2)); t++) {
		ms(1);
	}
	if (t == 100) {
		say("no rest: status %#x, processor %#x, power %#x\n", rd(vpu + CTRL_STATUS), rd(vpu + TZ_CPU_STATUS), rd(vpu + CORE_POWER));
		return false;
	}
	bits(cc + CC_MVS0, 1, 0);
	bits(cc + CC_MVS0C, 1, 0);
	bits(gcc + GCC_VIDEO_AXI0, 1, 0);
	(void)until(cc + CC_MVS0C, RUNS_NOT, RUNS_NOT, 2000);
	wr(cc + 4, 0);                          /* PLL0 */
	bits(cc, 5, 0);
	return true;
}

static bool
clocks_on(void)
{
	gcc_clock_on(GCC_VIDEO_AXI0);
	if (!codec_clock() || !clock_on(cc + CC_MVS0C, "video_cc_mvs0c")) {
		return false;
	}
	/* (the codec's own has no power to run on until the firmware wants it: not waited for) */
	bits(cc + CC_MVS0, 0, 1);
	return true;
}

/*
 * The codec's switch (mvs0's GDSC) given to the hardware, once the firmware is loaded: the firmware switches the codec off between two pictures.
 */
static void
codec_handed_over(void)
{
	bits(cc + CC_MVS0_GDSCR, 0, 2);
	delay_for_interval(2, NSEC_PER_USEC);
}

/* ---- memory ---- */

static uint64_t *level2[GIGABYTES], *level3[GIGABYTES * 512];
static uint8_t taken[GIGABYTES * 1024];         /* by the megabyte */

struct block {
	vm_offset_t va;
	uint32_t iova, size;
};

static void whose(uint64_t address);

/* an access of the chip's that led nowhere: said, with what had just been done */
static bool
fault(const char *when)
{
	uint64_t address = 0;
	uint32_t how = 0, status = hakios_touch_smmu_fault(&address, &how);

	if (status != 0) {
		say("%s: SMMU FAULT %#x at %#llx (%s, %#x)\n", when, status, address, (how & 0x10) ? "a write" : "a read", how);
		whose(address);
	}
	return status != 0;
}

static uint64_t *
table(void)
{
	static vm_offset_t page;
	static uint32_t left;

	if (left == 0) {
		if (kmem_alloc(kernel_map, &page, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			return NULL;
		}
		flush_dcache64((addr64_t)page, PAGE_SIZE, FALSE);
		left = PAGE_SIZE / 0x1000;
	}
	return (uint64_t *)(page + --left * 0x1000);
}

/* where the chip sees the whole pages [va, va + size) of ours; 0: no room */
static uint32_t
map(vm_offset_t va, uint32_t size)
{
	const uint32_t need = (size + 0xfffff) >> 20;
	static uint32_t from;                   /* on from the last one: an address is not soon another block's */
	uint32_t at = 0, run = 0;

	if (from + need > sizeof(taken)) {
		from = 0;
	}
	for (at = from; at < sizeof(taken) && run < need; at++) {
		run = taken[at] ? 0 : run + 1;
	}
	if (run < need) {
		if (from == 0) {
			return 0;
		}
		from = 0;
		return map(va, size);
	}
	from = at;
	at -= need;
	for (uint32_t off = 0; off < size; off += 0x1000) {
		const uint32_t page = (at << 8) + (off >> 12);
		uint64_t *l3 = level3[page >> 9];

		if (l3 == NULL) {
			if ((l3 = level3[page >> 9] = table()) == NULL) {
				return 0;
			}
			level2[page >> 18][(page >> 9) & 0x1ff] = kvtophys((vm_offset_t)l3) | 3;
			flush_dcache64((addr64_t)&level2[page >> 18][(page >> 9) & 0x1ff], 8, FALSE);
		}
		l3[page & 0x1ff] = kvtophys(va + off) | 3 | 1u << 6 | 3u << 8 | 1u << 10;
		if ((page & 7) == 7 || off + 0x1000 >= size) {
			flush_dcache64((addr64_t)&l3[page & 0x1f8], 64, FALSE);
		}
	}
	memset(taken + at, 1, need);
	__asm__ volatile ("dsb sy" ::: "memory");
	return IOVA + (at << 20);
}

static void
unmap(uint32_t iova, uint32_t size)
{
	for (uint32_t off = 0; off < size; off += 0x1000) {
		const uint32_t page = (iova - IOVA + off) >> 12;

		level3[page >> 9][page & 0x1ff] = 0;
		if ((page & 7) == 7 || off + 0x1000 >= size) {
			flush_dcache64((addr64_t)&level3[page >> 9][page & 0x1f8], 64, FALSE);
		}
	}
	hakios_touch_smmu_forget();
	memset(taken + ((iova - IOVA) >> 20), 0, (size + 0xfffff) >> 20);
}

/*
 * What a session gives back stays mapped, and ours, until the chip is off: nothing it still does can then reach what is not its own. The next
 * session takes from there first.
 */
#define KEPT                    192
static struct block kept[KEPT];
static uint32_t keep = 1;               /* (vidc_keep=0, for tests: nothing kept, each session's memory new) */
static uint64_t bytes_taken;
#define BYTES_MOST              (1200ull << 20)

static bool
block_new(struct block *b, uint32_t size)
{
	struct block *best = NULL;

	size = (uint32_t)((size + PAGE_MASK) & ~PAGE_MASK);
	for (uint32_t i = 0; i < KEPT; i++) {
		if (kept[i].va != 0 && kept[i].size >= size && kept[i].size <= size + size / 4 + 0x100000 && (best == NULL || kept[i].size < best->size)) {
			best = &kept[i];
		}
	}
	if (best != NULL) {
		*b = *best;
		*best = (struct block){ 0 };
		/*
		 * Empty, like new: a block that was a picture may be a reference now, and the chip takes what is left in it for that one's tables
		 * (2026-12-31: the whole phone went down, at the same session of the same test each time). Nor is one program's picture another's.
		 */
		memset((void *)b->va, 0, b->size);
		flush_dcache64((addr64_t)b->va, b->size, FALSE);
		return true;
	}
	if (bytes_taken + size > BYTES_MOST ||
	    kmem_alloc(kernel_map, &b->va, size, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		b->va = 0;
		return false;
	}
	flush_dcache64((addr64_t)b->va, size, FALSE);
	b->size = size;
	if ((b->iova = map(b->va, size)) == 0) {
		kmem_free(kernel_map, b->va, size);
		b->va = 0;
		return false;
	}
	bytes_taken += size;
	return true;
}

static void
block_free(struct block *b)
{
	if (b->va != 0 && keep == 0) {
		unmap(b->iova, b->size);
		kmem_free(kernel_map, b->va, b->size);
		bytes_taken -= b->size;
		b->va = 0;
	}
	for (uint32_t i = 0; b->va != 0 && i < KEPT; i++) {
		if (kept[i].va == 0) {
			kept[i] = *b;
			*b = (struct block){ 0 };
		}
	}
	/* (no room to remember it: it stays mapped for good) */
	*b = (struct block){ 0 };
}

/* the chip is off */
static void
blocks_away(void)
{
	for (uint32_t i = 0; i < KEPT; i++) {
		if (kept[i].va != 0) {
			unmap(kept[i].iova, kept[i].size);
			kmem_free(kernel_map, kept[i].va, kept[i].size);
			bytes_taken -= kept[i].size;
			kept[i] = (struct block){ 0 };
		}
	}
}

static bool
memory_on(void)
{
	static struct block region;
	bool given = true;


	for (uint32_t g = 0; g < GIGABYTES; g++) {
		if (level2[g] == NULL && (level2[g] = table()) == NULL) {
			return false;
		}
	}
	for (uint32_t g = 0; given && g < GIGABYTES; g++) {
		given = false;
		for (unsigned tries = 0; tries < 50 && !given; tries++) {
			given = hakios_touch_smmu_gigabyte(IOVA / 0x40000000u + g, kvtophys((vm_offset_t)level2[g]), &bank);
			ms(given ? 0 : 100);
		}
	}
	/*
	 * The first block there is: at IOVA itself. Uncached to us, as in Android: the chip writes a queue's "read" beside our "write", in one
	 * line of the cache, and a line written back took its word away (2026-12-31: it did old commands again, then gave up).
	 */
	if (!given || (region.va == 0 && (kmem_alloc_contig(kernel_map, &region.va, SHARED, PAGE_MASK, 0, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS || (region.iova = map(region.va, SHARED)) == 0))) {
		say("memory: %s\n", given ? "none" : "the touch screen's SMMU bank is not to be shared");
		return false;
	}
	if (shared == 0) {
		flush_dcache64((addr64_t)region.va, SHARED, FALSE);
		shared = ml_io_map_wcomb(kvtophys(region.va), SHARED);
	}
	smmu = smmu != 0 ? smmu : ml_io_map(SMMU_PHYS, 0x2000);
	for (uint32_t i = 0; i < 2; i++) {
		for (uint32_t n = rd(smmu + 0x20) & 0xff; groups[i] == ~0u && n-- > 6;) {
			if (rd(smmu + 0x800 + 4 * n) == 0 && (rd(smmu + 0xc00 + 4 * n) >> 16 & 3) == 2) {
				wr(smmu + 0xc00 + 4 * n, bank);
				wr(smmu + 0x800 + 4 * n, 1u << 31 | streams[i]);
				groups[i] = n;
			}
		}
		if (groups[i] == ~0u) {
			say("memory: no free match group\n");
			return false;
		}
	}
	say("memory: streams %#x and %#x in groups %u and %u, bank %u; the firmware's at %#x\n", streams[0], streams[1], groups[0], groups[1], bank,
	    region.iova);
	return region.iova == IOVA;
}

/* ---- the firmware ---- */

/* (four plain values: hakios_scm_call() has three) */
static int
scm_video_ranges(uint32_t start, uint32_t size, uint32_t nonpixel, uint32_t nonpixel_size, uint64_t *answer)
{
#if defined(__arm64__) || defined(__aarch64__)
	uint64_t session = 0;

	for (uint32_t i = 0; i < SCM_RESUMES_MOST; i++) {
		register uint64_t x0 __asm__("x0") = i == 0 ? (SCM_64 | SCM_SIP | SCM_VIDEO_VAR) : SCM_INTERRUPTED;
		register uint64_t x1 __asm__("x1") = 4;
		register uint64_t x2 __asm__("x2") = start;
		register uint64_t x3 __asm__("x3") = size;
		register uint64_t x4 __asm__("x4") = nonpixel;
		register uint64_t x5 __asm__("x5") = nonpixel_size;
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
#endif
	return SCM_GAVE_UP;
}

static bool
pas(const char *what, uint64_t call, uint64_t arguments, uint64_t second, uint64_t third)
{
	uint64_t answer = ~0ull;
	int status;

	hakios_scm_serialize(true);
	status = hakios_scm_call(SCM_64 | SCM_SIP | call, arguments, PAS_VIDEO, second, third, &answer);
	hakios_scm_serialize(false);

	if (status != 0 || answer != 0) {
		say("TrustZone, %s: %d (%#llx)\n", what, status, answer);
	}
	return status == 0 && answer == 0;
}

static void
pas_shutdown(void)
{
	uint64_t answer = 0;

	hakios_scm_serialize(true);
	(void)hakios_scm_call(SCM_64 | SCM_SIP | SCM_PAS_SHUTDOWN, SCM_ONE_VALUE, PAS_VIDEO, 0, 0, &answer);
	hakios_scm_serialize(false);
}

/* vpu33_4v.mbn: an ELF of 32 bits whose first program header is the headers themselves and one other the hashes; the rest goes to memory */
static bool
firmware(void)
{
	uint64_t size = 0, answer = ~0ull;
	const uint8_t *image = hakios_image_file("fw", "vpu33_4v.mbn", &size, NULL);
	uint32_t phoff, phnum, lowest = ~0u, highest = 0, headers = 0, hashes_at = 0, hashes = 0, bytes;
	vm_offset_t page = 0, memory;
	int status;

	if (image == NULL || size < 52 || memcmp(image, "\177ELF\1", 5) != 0) {
		say("no fw/vpu33_4v.mbn in the small image, or not the file it should be\n");
		return false;
	}
	memcpy(&phoff, image + 28, 4);
	phnum = image[44] | image[45] << 8;
	if (phnum == 0 || phnum > 32 || phoff > size || phnum * 32 > size - phoff) {
		return false;
	}
	for (uint32_t i = 0; i < phnum; i++) {
		uint32_t ph[8];         /* type offset vaddr paddr filesz memsz flags align */

		memcpy(ph, image + phoff + 32 * i, sizeof(ph));
		if (ph[1] > size || ph[4] > size - ph[1]) {
			say("the firmware's part %u reaches past the file\n", i);
			return false;
		}
		if (i == 0) {
			headers = ph[4];
		} else if ((ph[6] & (7u << 24)) == (2u << 24)) {
			hashes_at = ph[1];
			hashes = ph[4];
		} else if (ph[0] == 1 && ph[5] != 0) {
			lowest = MIN(lowest, ph[3]);
			highest = MAX(highest, ph[3] + ph[5]);
		}
	}
	highest = (highest + 0xfff) & ~0xfffu;          /* (as Linux's qcom_mdt_load) */
	bytes = (uint32_t)((headers + hashes + PAGE_MASK) & ~PAGE_MASK);
	say("firmware: %llu bytes, %u parts, %#x of memory, headers %#x, hashes %#x\n", size, phnum, highest - lowest, headers, hashes);
	if (headers == 0 || hashes == 0 || lowest >= highest || highest - lowest > FW_SIZE || bytes > 0x40000 ||
	    kmem_alloc_contig(kernel_map, &page, bytes, PAGE_MASK, 0, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) !=
	    KERN_SUCCESS) {
		return false;
	}
	memcpy((void *)page, image, headers);
	memcpy((void *)(page + headers), image + hashes_at, hashes);
	flush_dcache64((addr64_t)page, bytes, FALSE);
	pas_shutdown();                                 /* (an earlier one's) */
	if (!pas("the signature", SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUFFER, kvtophys(page), 0) ||
	    !pas("where it will be", SCM_PAS_MEM_SETUP, SCM_THREE_VALUES, FW_PHYS, highest - lowest)) {
		return false;
	}
	memory = ml_io_map_wcomb(FW_PHYS, FW_SIZE);
	for (uint32_t i = 1; i < phnum; i++) {
		uint32_t ph[8];

		memcpy(ph, image + phoff + 32 * i, sizeof(ph));
		if (ph[0] != 1 || ph[5] == 0 || (ph[6] & (7u << 24)) == (2u << 24) || ph[4] > ph[5]) {
			continue;
		}
		for (uint32_t b = 0; b < ph[5]; b += 4) {
			uint32_t word = 0;

			if (b < ph[4]) {
				memcpy(&word, image + ph[1] + b, MIN(4u, ph[4] - b));
			}
			*(volatile uint32_t *)(memory + ph[3] - lowest + b) = word;
		}
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	if (!pas("to check it and let it go", SCM_PAS_AUTH_AND_RESET, SCM_ONE_VALUE, 0, 0)) {
		return false;
	}
	hakios_scm_serialize(true);
	status = scm_video_ranges(0, 0x25800000, 0x01000000, 0x24800000, &answer);
	hakios_scm_serialize(false);
	say("TRUSTZONE HAS TAKEN THE FIRMWARE; the protected ranges: %d (%#llx)\n", status, answer);
	return status == 0;
}

/* ---- words ---- */

static struct queue_header *
queue(unsigned q)
{
	return (struct queue_header *)(shared + sizeof(struct queue_table)) + q;
}

static void
queues(void)
{
	struct queue_table *t = (struct queue_table *)shared;

	memset((void *)shared, 0, SHARED);
	t->size = sizeof(*t) + QUEUES * sizeof(struct queue_header);
	t->first = sizeof(*t);
	t->header_size = sizeof(struct queue_header);
	t->count = t->active = QUEUES;
	strlcpy(t->name, "hakios", sizeof(t->name));
	for (unsigned q = 0; q < QUEUES; q++) {
		*queue(q) = (struct queue_header){ .status = 1, .start = IOVA + QUEUES_AT + q * QUEUE_BYTES, .type = 0x01010000 | q, .words = QUEUE_BYTES / 4,
			                           .rx_mark = 1, .tx_mark = 1, .rx_ask = q != DEBUG };
	}
	*(uint32_t *)(shared + SFR_AT) = 0x1000;        /* where it leaves its last words: how much room there is */
	*(uint32_t *)(shared + MMAP_AT) = 1;            /* a table of register windows, version 1: none given */
	__asm__ volatile ("dsb sy" ::: "memory");
}

static bool
start(void)
{
	uint32_t status = 0;

	wr(vpu + UC_ADDR, IOVA);
	wr(vpu + UC_SIZE_REG, SHARED);
	wr(vpu + QTBL_ADDR, IOVA);
	wr(vpu + QTBL_INFO, 1);
	wr(vpu + MMAP_ADDR, IOVA + MMAP_AT);
	wr(vpu + SFR_ADDR, IOVA + SFR_AT + 1);          /* (+ 1: "Linux") */
	wr(vpu + CTRL_INIT, 1);
	for (uint32_t t = 0; t < 1000 && !(status & (READY | TROUBLE)); t++) {
		delay_for_interval(100, NSEC_PER_USEC);
		status = rd(vpu + CTRL_STATUS);
	}
	say("the firmware says %#x: %s\n", status, (status & TROUBLE) ? "TROUBLE" : (status & READY) ? "IT IS READY" : "nothing yet, after 100 ms");
	if ((status & TROUBLE) || !(status & READY)) {
		char last[201];

		for (uint32_t i = 0; i < 200; i++) {
			const uint8_t c = ((const uint8_t *)(shared + SFR_AT))[4 + i];

			last[i] = c >= ' ' && c < 127 ? (char)c : ' ';
		}
		last[200] = '\0';
		say("its last words: %s\n", last);
		return false;
	}
	wr(vpu + H2X_SOFTINT_ENABLE, 1);
	wr(vpu + X2RPMH, 0);
	return true;
}

/* one more packet in the message */
static void
add_data(uint32_t *words, uint32_t type, uint32_t flags, uint32_t port, uint32_t kind, const void *data, uint32_t bytes)
{
	struct message *m = (struct message *)words;
	struct packet *p = (struct packet *)(words + m->size / 4);

	*p = (struct packet){ .size = sizeof(*p) + bytes, .type = type, .flags = flags, .payload = kind, .port = port, .id = packet_id++ };
	if (bytes != 0) {
		memcpy(p + 1, data, bytes);
	}
	m->packets++;
	m->size += p->size;
}

static void
message(uint32_t *words, uint32_t session)
{
	memset(words, 0, sizeof(struct message));
	*(struct message *)words = (struct message){ .size = sizeof(struct message), .session = session, .id = message_id++ };
}

static void
tell(const uint32_t *words)
{
	volatile struct queue_header *q = queue(COMMANDS);
	volatile uint32_t *ring = (uint32_t *)(shared + QUEUES_AT), n = words[0] / 4, at = q->write;

	for (uint32_t i = 0; i < n; i++) {
		ring[(at + i) % q->words] = words[i];
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	q->write = (at + n) % q->words;
	__asm__ volatile ("dsb sy" ::: "memory");
	wr(vpu + BELL, 1);
}

static void heard(uint32_t session, uint32_t type, uint32_t flags, uint32_t port, const uint32_t *data, uint32_t words);

/* what has come into queue Q, given to whom it is for; how many messages */
static unsigned
hear(unsigned which)
{
	static uint32_t w[1024];
	volatile struct queue_header *q = queue(which);
	const volatile uint32_t *ring = (const volatile uint32_t *)(shared + QUEUES_AT + which * QUEUE_BYTES);
	unsigned count = 0;

	if (q->read == q->write || q->write >= q->words) {
		return 0;
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	while (q->read != q->write && count < 40) {
		uint32_t n = ring[q->read] / 4;

		if (n < 8 || n > sizeof(w) / 4) {
			say("queue %u: a message of %u words at %u: not understood\n", which, n, q->read);
			q->read = q->write;
			break;
		}
		memset(w, 0, 256);
		for (uint32_t i = 0; i < n; i++) {
			w[i] = ring[(q->read + i) % q->words];
		}
		if (which == DEBUG) {
			char text[161];

			for (uint32_t i = 0; i < 160; i++) {
				const uint8_t c = ((const uint8_t *)w)[i + 32 < sizeof(w) ? i + 32 : sizeof(w) - 1];

				text[i] = c >= ' ' && c < 127 ? (char)c : ' ';
			}
			text[160] = '\0';
			say("debug: %s\n", text);
		} else {
			uint32_t at = sizeof(struct message) / 4;

			for (uint32_t i = 0; i < w[7] && at + 8 <= n && w[at] >= 32 && at + w[at] / 4 <= n; i++) {
				heard(w[1], w[at + 1], w[at + 2], w[at + 4], &w[at + 8], w[at] / 4 - 8);
				at += w[at] / 4;
			}
		}
		q->read = (q->read + n) % q->words;
		count++;
	}
	if (count != 0 && which == ANSWERS) {
		wr(vpu + SOFTINT_CLEAR, 1);     /* heard */
	}
	return count;
}

/* ---- sessions ---- */

#define HFI_OPEN                0x01000003u
#define HFI_CLOSE               0x01000004u
#define HFI_START               0x01000005u
#define HFI_STOP                0x01000006u
#define HFI_DRAIN               0x01000007u
#define HFI_RESUME              0x01000008u
#define HFI_BUFFER              0x01000009u
#define HFI_DELIVERY_MODE       0x0100000au
#define HFI_SUBSCRIBE           0x0100000bu
#define HFI_SETTINGS_CHANGE     0x0100000cu
#define HFI_CODEC               0x03000100u
#define HFI_COLOR_FORMAT        0x03000101u
#define HFI_SECURE              0x03000102u
#define HFI_RESOLUTION          0x03000103u     /* width << 16 | height, as coded */
#define HFI_LINEAR_STRIDE       0x03000104u
#define HFI_CROP                0x03000105u     /* left << 16 | top, right << 16 | bottom: what is cut off */
#define HFI_PROFILE             0x03000107u
#define HFI_LEVEL               0x03000108u
#define HFI_TIER                0x03000109u
#define HFI_STAGE               0x0300010au
#define HFI_PIPE                0x0300010bu
#define HFI_BIT_DEPTH           0x0300010fu
#define HFI_CODED_FRAMES        0x03000120u
#define HFI_MIN_OUTPUT          0x03000124u     /* how many pictures it needs */
#define HFI_MAX_REORDER         0x03000127u
#define HFI_POC_TYPE            0x03000128u
#define HFI_COLOR_INFO          0x03000155u
#define HFI_PICTURE_TYPE        0x03000162u
#define HFI_NO_OUTPUT           0x0300016au
#define HFI_IS_ERROR(type)      (((type) >> 24) == 4 || ((type) >> 24) == 5)
#define HFI_S32_ENUM            9u
#define HFI_PACKED_32           0xau
#define HFI_ARRAY               0xbu
#define HFI_PACKED_64           0xdu
#define HFI_U64                 3u
#define HFI_STRUCTURE           5u
#define PORT_NONE               0u
#define PORT_BITSTREAM          1u
#define PORT_RAW                2u
#define BUFFER_NON_SECURE       0x200u
#define BUFFER_PIXEL            0x2000u
#define BUFFER_LAST             0x10000000u
#define BUFFER_SETTINGS_LAST    0x20000000u

enum { TYPE_BITSTREAM = 1, TYPE_RAW = 2, TYPE_DPB = 6, TYPE_BIN = 7, TYPE_LINE = 8, TYPE_COMV = 0xa, TYPE_NON_COMV = 0xb, TYPE_PERSIST = 0xc };
enum { CODEC_H264, CODEC_HEVC, CODEC_VP9, CODECS };

struct buffer {
	uint32_t type, index;
	uint64_t address;
	uint32_t offset, size, data_offset, data_size;
	uint64_t timestamp;
	uint32_t flags, reserved[5];
};

/*
 * The memory the chip works in, for the largest picture of each step either way up: Qualcomm's formulas (hfi_buffer_iris33.h, msm_media_info.h;
 * four pipes, a delay of 2) worked out on the PC. comv: for each picture it may refer to.
 */
static const struct step {
	uint32_t longest, shortest;
	struct { uint32_t bin, line, non_comv, persist, comv, dpb8, dpb10; } of[CODECS];
} steps[] = {
	{ 1280, 736, {
		{ 0x564000, 0x291500, 0x129400, 0x79a00, 0x76e00, 0x16e000, 0x1e8000 },
		{ 0x564000, 0x1da200, 0xde900, 0x61100, 0xe6000, 0x16d000, 0x1e8000 },
		{ 0x564000, 0x54400, 0, 0x8d6f00, 0, 0x16d000, 0x1e8000 } } },
	{ 1920, 1088, {
		{ 0xbf4000, 0x3ddd00, 0x129400, 0x79a00, 0x107200, 0x330000, 0x444000 },
		{ 0xbf4000, 0x2c9000, 0xe2d00, 0x61100, 0x1fe000, 0x330000, 0x444000 },
		{ 0xbf4000, 0x82300, 0, 0x8d6f00, 0, 0x330000, 0x444000 } } },
	{ 2560, 1440, {
		{ 0x1518000, 0x52ea00, 0x129400, 0x79a00, 0x1d0800, 0x5a8000, 0x78f000 },
		{ 0x1518000, 0x3bcc00, 0xe9300, 0x61100, 0x384000, 0x5a8000, 0x78f000 },
		{ 0x1518000, 0xb5200, 0, 0x8d6f00, 0, 0x5a8000, 0x78f000 } } },
	{ 4096, 2304, {
		{ 0x3600000, 0x864400, 0x129400, 0x79a00, 0x4a4200, 0xd98000, 0x12ab000 },
		{ 0x3600000, 0x612c00, 0xfed00, 0x61100, 0x900000, 0xd98000, 0x12ab000 },
		{ 0x3600000, 0x13b000, 0, 0x8d6f00, 0, 0xd98000, 0x12ab000 } } },
};

/* what the firmware says about a stream, and what it is told to expect; `kind': of the value */
static const struct setting {
	uint32_t type, kind, codecs;
} settings[] = {
	{ HFI_RESOLUTION, HFI_U32, 7 }, { HFI_CROP, HFI_PACKED_64, 7 }, { HFI_BIT_DEPTH, HFI_U32, 6 }, { HFI_CODED_FRAMES, HFI_U32, 1 },
	{ HFI_MIN_OUTPUT, HFI_U32, 7 }, { HFI_POC_TYPE, HFI_U32, 1 }, { HFI_PROFILE, HFI_S32_ENUM, 7 }, { HFI_LEVEL, HFI_S32_ENUM, 7 },
	{ HFI_TIER, HFI_S32_ENUM, 2 }, { HFI_COLOR_INFO, HFI_PACKED_32, 3 }, { HFI_MAX_REORDER, HFI_U32, 3 },
};
#define SETTINGS                (sizeof(settings) / sizeof(settings[0]))

#define INPUTS                  4
#define PICTURES_MOST           24
#define SESSIONS                8
#define HFI_DECODE_ORDER        0x0300015bu
#define INTERNAL                5

static bool broken;                      /* the firmware has given up: nothing more is asked of it */

static struct session {
	bool there, busy, by_one;                       /* a device's; in a call; pictures in the order of decoding, one for each packet */
	uint32_t references;                            /* the memory given is for so many */
	uint64_t serial, tags[64], decode_ns, copy_ns;
	uint32_t held;                                  /* bits: pictures the caller has */
	uint32_t id, codec, width, height;              /* as told at the opening */
	uint32_t value[SETTINGS][2];
	uint32_t stride, lines;
	bool ten;
	struct block internal[INTERNAL], input[INPUTS], picture[PICTURES_MOST], dpb[PICTURES_MOST];
	uint32_t pictures, input_with;                  /* bits: the inputs the chip has */
	/* what has been heard */
	uint32_t opened, closed, changed, started, stopped, error;
	bool last;
	uint32_t taken_out, out_n, out_index[64], out_bytes[64], out_flags[64];
	uint64_t out_time[64];
	uint32_t said;
} sessions[SESSIONS], *opening;
static lck_grp_t vidc_group;
static lck_mtx_t vidc_lock;                      /* held by whoever touches the chip or a session, but for the waits */

/* which of the sessions' blocks ends nearest before an address: the one that was written or read past its end */
static void
whose(uint64_t address)
{
	static const char *const internal[INTERNAL] = { "bin", "comv", "non-comv", "line", "persist" };
	uint64_t best = ~0ull;
	const char *what = "none";
	uint32_t number = 0, size = 0, id = 0;

	for (uint32_t i = 0; i < SESSIONS; i++) {
		const struct session *s = &sessions[i];
		const struct { const struct block *b; uint32_t n; const char *name; } sets[] = {
			{ s->internal, INTERNAL, NULL }, { s->input, INPUTS, "input" }, { s->picture, PICTURES_MOST, "picture" }, { s->dpb, PICTURES_MOST, "reference" } };

		for (uint32_t k = 0; k < 4; k++) {
			for (uint32_t n = 0; n < sets[k].n; n++) {
				const struct block *b = &sets[k].b[n];

				if (b->va != 0 && address >= b->iova && address - b->iova < best) {
					best = address - b->iova;
					what = k == 0 ? internal[n] : sets[k].name;
					number = n;
					size = b->size;
					id = s->id;
				}
			}
		}
	}
	say("... %#llx into %s %u of session %#x, which has %#x\n", best, what, number, id, size);
}

static uint32_t *
setting(struct session *s, uint32_t type)
{
	for (uint32_t i = 0; i < SETTINGS; i++) {
		if (settings[i].type == type) {
			return s->value[i];
		}
	}
	return NULL;
}

static void
heard(uint32_t id, uint32_t type, uint32_t flags, uint32_t port, const uint32_t *data, uint32_t words)
{
	struct session *s = NULL;
	uint32_t *value;

	if (type == HFI_IMAGE_VERSION && words > 1) {
		char text[129] = "";

		memcpy(text, data, MIN(sizeof(text) - 1, words * 4));
		for (char *c = text; *c != '\0'; c++) {
			*c = *c >= ' ' && *c < 127 ? *c : ' ';
		}
		say("the firmware: %s\n", text);
		return;
	}
	if (HFI_IS_ERROR(type) || (flags & 0xc)) {
		say("session %#x: AN ERROR: packet %#x, flags %#x, port %u: %#x\n", id, type, flags, port, words != 0 ? data[0] : 0);
		(void)fault("then");
		if ((type >> 24) == 5 || (flags & 8)) {
			broken = true;
		}
		for (uint32_t i = 0; i < SESSIONS; i++) {
			if (sessions[i].id == id || broken) {
				sessions[i].error = type;
			}
		}
		return;
	}
	for (uint32_t i = 0; i < SESSIONS; i++) {
		if (sessions[i].id == id && id != 0) {
			s = &sessions[i];
		}
	}
	if (s == NULL && type == HFI_OPEN) {
		s = opening;
	}
	if (s == NULL) {
		return;
	}
	switch (type) {
	case HFI_OPEN:
		s->opened++;
		break;
	case HFI_CLOSE:
		s->closed++;
		break;
	case HFI_START:
		s->started |= 1u << port;
		break;
	case HFI_STOP:
		s->stopped |= 1u << port;
		break;
	case HFI_SETTINGS_CHANGE:
		s->changed |= 1u << port;
		break;
	case HFI_BUFFER:
		if (words >= sizeof(struct buffer) / 4) {
			const struct buffer *b = (const struct buffer *)data;

			if (b->type == TYPE_BITSTREAM && b->index < INPUTS) {
				s->input_with &= ~(1u << b->index);
			} else if (b->type == TYPE_RAW) {
				const uint32_t n = s->out_n++ % 64;

				s->out_index[n] = b->index;
				s->out_bytes[n] = b->data_size;
				s->out_flags[n] = b->flags;
				s->out_time[n] = b->timestamp;
				s->last = s->last || (b->flags & BUFFER_LAST);
			}
		}
		break;
	default:
		if (port == PORT_BITSTREAM && words != 0 && !(flags & 2) && (value = setting(s, type)) != NULL) {
			value[0] = data[0];
			value[1] = words > 1 ? data[1] : 0;
			if (s->said++ < 40) {
				say("session %#x: %#x is %#x %#x\n", id, type, value[0], value[1]);
			}
		}
		break;
	}
}

/* (the lock is let go meanwhile) */
#define WAIT(s, condition, for_ms) ({ \
	uint64_t end_; \
	clock_interval_to_deadline((for_ms), NSEC_PER_MSEC, &end_); \
	for (;;) { \
		(void)hear(ANSWERS); \
		(void)hear(DEBUG); \
		if ((condition) || (s)->error != 0 || mach_absolute_time() > end_) { \
			break; \
		} \
		lck_mtx_unlock(&vidc_lock); \
		delay_for_interval(200, NSEC_PER_USEC); \
		lck_mtx_lock(&vidc_lock); \
	} \
	(condition) && (s)->error == 0; })

static void
tell_one(struct session *s, uint32_t type, uint32_t flags, uint32_t port, uint32_t kind, const void *data, uint32_t bytes)
{
	static uint32_t words[256];

	message(words, s->id);
	add_data(words, type, flags, port, kind, data, bytes);
	tell(words);
}

static void
property(struct session *s, uint32_t type, uint32_t port, uint32_t kind, uint32_t value)
{
	tell_one(s, type, 0, port, kind, &value, 4);
}

static void
command(struct session *s, uint32_t type, uint32_t port)
{
	const bool keep = type == HFI_STOP || type == HFI_CLOSE || type == HFI_DRAIN;

	tell_one(s, type, HFI_WANT_ANSWER | HFI_WANT_INTERRUPT | (keep ? HFI_KEEP : 0), port, HFI_NONE, NULL, 0);
}

static void
give(struct session *s, const struct block *b, uint32_t type, uint32_t index, uint32_t bytes, uint64_t time)
{
	const struct buffer d = { .type = type, .index = index, .address = b->iova, .size = b->size, .data_size = bytes, .timestamp = time,
		                  .flags = type == TYPE_RAW || type == TYPE_DPB ? BUFFER_PIXEL : BUFFER_NON_SECURE };

	tell_one(s, HFI_BUFFER, HFI_WANT_INTERRUPT, type == TYPE_PERSIST ? PORT_NONE : type == TYPE_RAW || type == TYPE_DPB ? PORT_RAW :
	    PORT_BITSTREAM, HFI_STRUCTURE, &d, sizeof(d));
}

/* it is to say when one of these changes, and what it may take for granted */
static void
expect(struct session *s, uint32_t port)
{
	uint32_t list[1 + SETTINGS] = { 1 }, n = 1;

	for (uint32_t i = 0; i < SETTINGS; i++) {
		if (settings[i].codecs & 1u << s->codec) {
			list[n++] = settings[i].type;
		}
	}
	tell_one(s, HFI_SUBSCRIBE, HFI_WANT_ANSWER | HFI_WANT_INTERRUPT, port, HFI_ARRAY, list, n * 4);
	for (uint32_t i = 0; i < SETTINGS; i++) {
		if (settings[i].codecs & 1u << s->codec) {
			tell_one(s, settings[i].type, 0, port, settings[i].kind, s->value[i], settings[i].kind == HFI_PACKED_64 ? 8 : 4);
		}
	}
}

static const struct step *
step_of(uint32_t width, uint32_t height)
{
	for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
		if (MAX(width, height) <= steps[i].longest && MIN(width, height) <= steps[i].shortest) {
			return &steps[i];
		}
	}
	return NULL;
}

static void
session_close(struct session *s)
{
	if (s->opened && !broken) {
		command(s, HFI_STOP, PORT_RAW);
		command(s, HFI_STOP, PORT_BITSTREAM);
		s->error = 0;
		(void)WAIT(s, s->stopped == (1u << PORT_RAW | 1u << PORT_BITSTREAM), 500);
		(void)fault("stopped");
		command(s, HFI_CLOSE, PORT_NONE);
		s->error = 0;
		if (!WAIT(s, s->closed, 500)) {
			say("session %#x: does not close\n", s->id);
			broken = true;
		}
	}
	(void)fault("closed");
	for (uint32_t i = 0; i < INTERNAL; i++) {
		block_free(&s->internal[i]);
	}
	for (uint32_t i = 0; i < INPUTS; i++) {
		block_free(&s->input[i]);
	}
	for (uint32_t i = 0; i < PICTURES_MOST; i++) {
		block_free(&s->picture[i]);
		block_free(&s->dpb[i]);
	}
	s->opened = 0;
	s->id = 0;
}

static bool
session_open(struct session *s, uint32_t codec, uint32_t width, uint32_t height, uint32_t input_bytes, bool by_one)
{
	static const uint32_t names[CODECS] = { 1, 3, 5 }, first_count[CODECS] = { 4, 4, 9 };
	static const uint32_t types[INTERNAL] = { TYPE_BIN, TYPE_COMV, TYPE_NON_COMV, TYPE_LINE, TYPE_PERSIST };
	static uint32_t ids;
	const struct step *step = step_of((width + 15) & ~15u, (height + 15) & ~15u);
	const uint32_t none[2] = { 2, HFI_NO_OUTPUT };
	uint32_t sizes[INTERNAL];

	if (codec >= CODECS || step == NULL) {
		return false;
	}
	{
		const bool there = s->there, busy = s->busy;

		memset(s, 0, sizeof(*s));
		s->there = there;
		s->busy = busy;
	}
	s->by_one = by_one;
	s->references = step == &steps[3] ? 8 : step == &steps[2] ? 12 : 18;
	s->id = 0x1000 + ++ids;
	s->codec = codec;
	s->width = width;
	s->height = height;
	opening = s;
	tell(({ static uint32_t w[32]; message(w, 0); add_data(w, HFI_OPEN, HFI_WANT_ANSWER | HFI_WANT_INTERRUPT, PORT_NONE, HFI_U32, &s->id, 4); w; }));
	if (!WAIT(s, s->opened, 500)) {
		say("session %#x: is not opened\n", s->id);
		return false;
	}
	property(s, HFI_CODEC, PORT_NONE, HFI_S32_ENUM, names[codec]);
	property(s, HFI_SECURE, PORT_NONE, HFI_U32, 0);
	property(s, HFI_STAGE, PORT_NONE, HFI_U32, MAX(width, height) < 1280 && MIN(width, height) < 720 ? 1 : 2);
	property(s, HFI_PIPE, PORT_NONE, HFI_U32, 4);
	property(s, HFI_DECODE_ORDER, PORT_BITSTREAM, HFI_U32, by_one);

	sizes[0] = step->of[codec].bin;
	sizes[1] = step->of[codec].comv * s->references;        /* (as many as such pictures have by the standards: not asked for twice) */
	sizes[2] = step->of[codec].non_comv;
	sizes[3] = step->of[codec].line;
	sizes[4] = step->of[codec].persist;
	for (uint32_t i = 0; i < INTERNAL; i++) {
		if (sizes[i] == 0) {
			continue;
		}
		if (!block_new(&s->internal[i], sizes[i] + 0x200)) {
			say("session %#x: no memory (%u bytes)\n", s->id, sizes[i]);
			return false;
		}
		give(s, &s->internal[i], types[i], 0, 0, 0);
	}
	for (uint32_t i = 0; i < INPUTS; i++) {
		if (!block_new(&s->input[i], input_bytes)) {
			return false;
		}
	}
	setting(s, HFI_RESOLUTION)[0] = ((width + 15) & ~15u) << 16 | ((height + 15) & ~15u);
	setting(s, HFI_CROP)[1] = (((width + 15) & ~15u) - width) << 16 | (((height + 15) & ~15u) - height);
	setting(s, HFI_BIT_DEPTH)[0] = 8 << 16 | 8;
	setting(s, HFI_CODED_FRAMES)[0] = 1;
	setting(s, HFI_MIN_OUTPUT)[0] = first_count[codec];
	setting(s, HFI_COLOR_INFO)[0] = 5u << 26 | 2u << 16 | 2u << 8 | 2u;
	expect(s, PORT_BITSTREAM);
	tell_one(s, HFI_SUBSCRIBE, HFI_WANT_ANSWER | HFI_WANT_INTERRUPT, PORT_BITSTREAM, HFI_ARRAY, none, sizeof(none));
	command(s, HFI_START, PORT_BITSTREAM);
	return WAIT(s, s->started & 1u << PORT_BITSTREAM, 500);
}

/* the firmware has read what the pictures are: the output made for them, and on with it */
static bool
session_output(struct session *s)
{
	const uint32_t coded = setting(s, HFI_RESOLUTION)[0], width = coded >> 16, height = coded & 0xffff, need = setting(s, HFI_MIN_OUTPUT)[0];
	const struct step *step = step_of(width, height);
	const uint32_t picture_type[2] = { 2, HFI_PICTURE_TYPE }, nothing = 2, again = HFI_SETTINGS_CHANGE;
	uint32_t plane[2], bytes, dpb;

	s->ten = (setting(s, HFI_BIT_DEPTH)[0] & 0xffff) == 10;
	if (step == NULL || step != step_of((s->width + 15) & ~15u, (s->height + 15) & ~15u) || need == 0 || need + 4 > PICTURES_MOST ||
	    (s->codec == CODEC_H264 && !(setting(s, HFI_CODED_FRAMES)[0] & 1)) ||       /* (interlaced: not in a plain picture) */
	    (s->codec != CODEC_VP9 && need > s->references)) {
		say("session %#x: %u x %u, %u pictures: not what it was opened for\n", s->id, width, height, need);
		return false;
	}
	s->stride = ((width + 127) & ~127u) * (s->ten ? 2 : 1);
	s->lines = (height + 31) & ~31u;
	bytes = s->stride * s->lines + s->stride * ((s->lines / 2 + 15) & ~15u);
	dpb = s->ten ? step->of[s->codec].dpb10 : step->of[s->codec].dpb8;
	property(s, HFI_COLOR_FORMAT, PORT_RAW, HFI_U32, s->ten ? 3 : 1);
	/* (in pixels, not in bytes: ten bits said in bytes went past the picture's end) */
	plane[0] = ((width + 127) & ~127u) << 16 | s->lines;
	plane[1] = ((width + 127) & ~127u) << 16 | s->lines / 2;
	tell_one(s, HFI_LINEAR_STRIDE, 0, PORT_RAW, HFI_U64, plane, 8);
	expect(s, PORT_RAW);
	tell_one(s, HFI_SUBSCRIBE, HFI_WANT_ANSWER | HFI_WANT_INTERRUPT, PORT_RAW, HFI_ARRAY, picture_type, sizeof(picture_type));
	tell_one(s, HFI_DELIVERY_MODE, HFI_WANT_ANSWER | HFI_WANT_INTERRUPT, PORT_RAW, HFI_ARRAY, &nothing, 4);
	property(s, HFI_STAGE, PORT_NONE, HFI_U32, MAX(width, height) < 1280 && MIN(width, height) < 720 ? 1 : 2);
	property(s, HFI_PIPE, PORT_NONE, HFI_U32, 4);
	tell_one(s, HFI_RESUME, HFI_WANT_ANSWER | HFI_WANT_INTERRUPT, PORT_BITSTREAM, HFI_U32, &again, 4);
	command(s, HFI_START, PORT_RAW);
	if (!WAIT(s, s->started & 1u << PORT_RAW, 500)) {
		say("session %#x: the output does not start\n", s->id);
		return false;
	}
	for (uint32_t i = 0; i < need; i++) {
		if (!block_new(&s->dpb[i], dpb)) {
			return false;
		}
		give(s, &s->dpb[i], TYPE_DPB, i, 0, 0);
	}
	s->pictures = need + (s->by_one ? 1 : 2);       /* (Android: never fewer than the firmware asks for) */
	s->changed = 0;
	for (uint32_t i = 0; i < s->pictures; i++) {
		if (!block_new(&s->picture[i], bytes)) {
			return false;
		}
		give(s, &s->picture[i], TYPE_RAW, i, 0, 0);
	}
	say("session %#x: %u x %u, %s bits, %u references: %u pictures of %u bytes, %u a line, %u lines\n", s->id, width, height, s->ten ? "ten" : "eight",
	    need, s->pictures, bytes, s->stride, s->lines);
	return true;
}

/* ---- the test clips (tools: a header, FFmpeg's CRC of every picture as NV12, the packets' sizes, the packets) ---- */

struct clip {
	uint32_t magic, codec, width, height, packets, pictures, depth, unused;
};

static uint32_t gap;                     /* the trials' (vidc=5): milliseconds between two packets */

static void
clip_test(uint32_t which, bool by_one)
{
	struct session *s = &sessions[0];
	char name[] = "vidc_test0.bin";
	const struct clip *c;
	const uint32_t *crcs, *sizes;
	const uint8_t *data;
	uint64_t size = 0, began, ended, ns, next_at = 0;
	uint32_t next = 0, seen = 0, good = 0, largest = 0, taken_out = 0, idle = 0, looked = 0;
	bool output = false, drained = false;

	name[9] = (char)('0' + which);
	c = (const struct clip *)hakios_image_file("fw", name, &size, NULL);
	if (c == NULL || size < sizeof(*c) || c->magic != 0x43444956) {
		say("no fw/%s\n", name);
		return;
	}
	crcs = (const uint32_t *)(c + 1);
	sizes = crcs + c->pictures;
	data = (const uint8_t *)(sizes + c->packets);
	for (uint32_t i = 0; i < c->packets; i++) {
		largest = MAX(largest, sizes[i]);
	}
	began = mach_absolute_time();
	if (!session_open(s, c->codec, c->width, c->height, MAX(largest + 0x1000, 0x100000), by_one)) {
		session_close(s);
		return;
	}
	while (!s->last && s->error == 0 && idle < 1000) {
		bool did = false;

		for (uint32_t i = 0; i < INPUTS && next < c->packets && (level == 5 && gap != 999 ? gap == 0 || next == 0 || mach_absolute_time() > next_at : !by_one || next == 0 || (output && next == seen)); i++) {
			if (!(s->input_with & 1u << i)) {
				memcpy((void *)s->input[i].va, data, sizes[next]);
				flush_dcache64((addr64_t)s->input[i].va, sizes[next], FALSE);
				s->input_with |= 1u << i;
				clock_interval_to_deadline(gap, NSEC_PER_MSEC, &next_at);
				if (level == 5 && gap == 999) {
					uint64_t us;

					absolutetime_to_nanoseconds(mach_absolute_time() - began, &us);
					say("p%u %llu us\n", next, us / 1000);
				}
				give(s, &s->input[i], TYPE_BITSTREAM, i, sizes[next], next * 1000ull);
				data += sizes[next++];
				did = true;
			}
		}
		if (next == c->packets && output && !drained) {
			command(s, HFI_DRAIN, PORT_BITSTREAM);
			drained = true;
		}
		(void)hear(ANSWERS);
		(void)hear(DEBUG);
		if (!output && (s->changed & 1u << PORT_BITSTREAM)) {
			if (!(output = session_output(s))) {
				break;
			}
			did = true;
		}
		for (; taken_out < s->out_n; taken_out++) {
			const uint32_t n = taken_out % 64, i = s->out_index[n];

			did = true;
			if (s->out_bytes[n] != 0 && i < s->pictures) {
				uint32_t crc = 0;

				/* (a line's worth less than the stride: the picture's own bytes) */
				flush_dcache64((addr64_t)s->picture[i].va, s->picture[i].size, FALSE);
				for (uint32_t y = 0; y < c->height + c->height / 2; y++) {
					const uint32_t line = y < c->height ? y : s->lines + y - c->height;

					crc = crc32(crc, (const void *)(s->picture[i].va + line * s->stride), c->width);
				}
				if (by_one) {
					/* (another order: anywhere among them) */
					for (uint32_t k = 0; k < c->pictures; k++) {
						if (crc == crcs[k]) {
							good++;
							break;
						}
					}
					looked += s->out_time[n] / 1000 == seen;        /* the picture of the packet given last */
				} else {
					good += seen < c->pictures && crc == crcs[seen];
				}
				if (!by_one && seen < c->pictures && crc != crcs[seen] && looked++ < 5) {
					say("picture %u (of packet %llu, buffer %u, %u bytes, flags %#x): CRC %#x, FFmpeg's %#x\n", seen, s->out_time[n] / 1000, i,
					    s->out_bytes[n], s->out_flags[n], crc, seen < c->pictures ? crcs[seen] : 0);
				}
				seen++;
			}
			if (!(s->out_flags[n] & BUFFER_LAST)) {
				give(s, &s->picture[i % PICTURES_MOST], TYPE_RAW, i, 0, 0);
			}
		}
		idle = did ? 0 : idle + 1;
		if (!did) {
			lck_mtx_unlock(&vidc_lock);
			ms(1);
			lck_mtx_lock(&vidc_lock);
		}
	}
	ended = mach_absolute_time();
	(void)fault("decoded");
	absolutetime_to_nanoseconds(ended - began, &ns);
	say("CLIP %u%s: %u of %u packets given, %u pictures of %u, %u THE SAME AS FFMPEG'S, %u at once, in %llu ms%s\n", which, by_one ? " one by one" : "", next,
	    c->packets, seen, c->pictures, good, looked, ns / 1000000, s->error ? ": AN ERROR" : s->last ? "" : ": it stopped answering");
	session_close(s);
}

static bool
hello(void)
{
	static const uint32_t ubwc[] = { 8, 32, 16, 0, 1, 1, 1 };       /* ubwc_config_pineapple */
	static uint32_t words[256];
	const uint32_t one = 1;
	unsigned n = 0;

	message(words, 0);
	add_data(words, HFI_CMD_INIT, HFI_WANT_ANSWER | HFI_WANT_INTERRUPT | HFI_KEEP, PORT_NONE, HFI_U32, &one, 4);
	for (uint32_t i = 0; i < sizeof(ubwc) / sizeof(ubwc[0]); i++) {
		add_data(words, HFI_UBWC_FIRST + i, 0, PORT_NONE, HFI_U32, &ubwc[i], 4);
	}
	tell(words);
	message(words, 0);
	add_data(words, HFI_IMAGE_VERSION, HFI_WANT_ANSWER | HFI_WANT_INTERRUPT | HFI_GET, PORT_NONE, HFI_NONE, NULL, 0);
	tell(words);
	for (uint32_t t = 0; t < 200 && n < 2; t++) {
		n += hear(ANSWERS);
		(void)hear(DEBUG);
		ms(1);
	}
	message(words, 0);
	add_data(words, HFI_POWER_COLLAPSE, 0, PORT_NONE, HFI_U32, &codec_off_between, 4);
	tell(words);
	return n >= 2;
}

/* ---- ---- */

static bool
look(void)
{
	const struct hakios_board *board = hakios_board();
	uint32_t ahb;

	db = ml_io_map_wcomb(board->rpmh.cmd_db, board->rpmh.cmd_db_size);
	rsc = ml_io_map(board->rpmh.rsc, 0x10000);
	gcc = ml_io_map(board->clocks.gcc, 0x33000);
	if (!rail("mmcx.lvl", false) || !rail("mxc.lvl", false) || !bus(false)) {
		return false;
	}
	say("GCC: the clock controller's bus clock %#x, its crystal %#x, AXI %#x\n", rd(gcc + GCC_VIDEO_AHB), rd(gcc + GCC_VIDEO_XO), rd(gcc + GCC_VIDEO_AXI0));
	if (level >= 2) {
		gcc_clock_on(GCC_VIDEO_AHB);
		gcc_clock_on(GCC_VIDEO_XO);
	}
	ahb = rd(gcc + GCC_VIDEO_AHB);
	if (!(ahb & 1)) {
		say("the clock controller has no clock: not read\n");
		return level == 1;
	}
	cc = ml_io_map(VIDEOCC_PHYS, VIDEOCC_SIZE);
	say("GDSCs: mvs0c %#x %#x, mvs0 %#x %#x; clocks: mvs0c %#x, mvs0 %#x; PLL0 %#x\n", rd(cc + CC_MVS0C_GDSCR), rd(cc + CC_MVS0C_GDSCR + 4),
	    rd(cc + CC_MVS0_GDSCR), rd(cc + CC_MVS0_GDSCR + 4), rd(cc + CC_MVS0C), rd(cc + CC_MVS0), rd(cc));
	return true;
}

static bool chip_is_on;
static uint64_t chip_idle_since;

bool hakios_vidc_is_on(void);           /* (camera_sm8650.c: the bus is not to be taken away) */
bool
hakios_vidc_is_on(void)
{
	return chip_is_on;
}

static bool loaded, dead;               /* dead: it failed; nobody asks for the chip any more in this run (FFmpeg decodes then) */

/* (the lock held) */
static void
chip_off(void)
{
	if (broken) {
		/* (its firmware has given up; it is left alone, and FFmpeg decodes for the rest of the run) */
		if (!dead) {
			dead = true;
			(void)fault("the firmware gave up");
			say("NOT USED AGAIN IN THIS RUN\n");
		}
		return;
	}
	if (!clocks_off()) {
		return;
	}
	(void)fault("at rest");
	blocks_away();
	chip_is_on = false;
	say("at rest\n");
}

static bool
chip_on(void)
{
	if (dead || broken) {
		return false;
	}
	if (chip_is_on) {
		return true;
	}
	if (loaded) {
		dead = !clocks_on();
		chip_is_on = !dead;
		return !dead;
	}
	if (!power_on()) {
		dead = true;
		return false;
	}
	chip_is_on = true;
	loaded = memory_on() && (queues(), firmware()) && (codec_off_between ? codec_handed_over() : (void)0, start()) && hello();
	dead = !loaded;
	(void)fault("the firmware started");
	if (dead) {
		say("it did not come this far: not used again in this run\n");
	}
	return !dead;
}

/* ---- /dev/hakios-vidc ---- */

static int
vidc_clone(__unused dev_t dev, int action)
{
	int n = -1;

	if (action == DEVFS_CLONE_ALLOC) {
		lck_mtx_lock(&vidc_lock);
		for (int i = 0; i < SESSIONS && n < 0; i++) {
			n = sessions[i].there ? -1 : i;
		}
		lck_mtx_unlock(&vidc_lock);
	}
	return n;
}

static int
vidc_open(dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	const unsigned n = minor(dev);
	int error = 0;

	if (n >= SESSIONS) {
		return ENXIO;
	}
	lck_mtx_lock(&vidc_lock);
	if (sessions[n].there) {
		error = EBUSY;
	} else {
		memset(&sessions[n], 0, sizeof(sessions[n]));
		sessions[n].there = true;
	}
	lck_mtx_unlock(&vidc_lock);
	return error;
}

static int
vidc_close(dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	struct session *s = &sessions[minor(dev) % SESSIONS];

	lck_mtx_lock(&vidc_lock);
	if (s->id != 0) {
		if (s->serial != 0) {
			say("session %#x: closed after %llu packets: %llu us to decode one, %llu us to copy it\n", s->id, s->serial, s->decode_ns / s->serial / 1000,
			    s->copy_ns / s->serial / 1000);
		}
		session_close(s);
	}
	s->there = false;
	chip_idle_since = mach_absolute_time();
	lck_mtx_unlock(&vidc_lock);
	return 0;
}

static int
do_open(struct session *s, const struct hakios_vidc_open *o)
{
	const uint32_t pixels = o->width * o->height;

	if (s->id != 0 || o->codec >= CODECS || o->width < 96 || o->height < 96 || o->width > 4096 || o->height > 4096) {
		return EINVAL;
	}
	if (!chip_on()) {
		return ENODEV;
	}
	if (!session_open(s, o->codec, o->width, o->height, MAX(pixels / 2, 0x100000), true)) {
		session_close(s);
		return ENODEV;
	}
	say("session %#x: %s, %u x %u, for %s\n", s->id, o->codec == CODEC_H264 ? "H.264" : o->codec == CODEC_HEVC ? "HEVC" : "VP9", o->width, o->height,
	    proc_best_name(current_proc()));
	return 0;
}

static int
do_decode(struct session *s, struct hakios_vidc_decode *d)
{
	const uint32_t size = d->size;
	uint32_t i = 0;
	uint64_t taken_at = 0, end;
	int error;

	d->status = HAKIOS_VIDC_FAILED;
	if (s->id == 0 || size == 0 || size > (32u << 20)) {
		return EINVAL;
	}
	if (s->error != 0 || !WAIT(s, s->input_with != (1u << INPUTS) - 1, 500)) {
		return 0;
	}
	while (s->input_with & 1u << i) {
		i++;
	}
	if (size > s->input[i].size) {
		block_free(&s->input[i]);
		if (!block_new(&s->input[i], size + size / 2)) {
			return 0;
		}
	}
	lck_mtx_unlock(&vidc_lock);
	error = copyin((user_addr_t)d->data, (void *)s->input[i].va, size);
	flush_dcache64((addr64_t)s->input[i].va, size, FALSE);
	lck_mtx_lock(&vidc_lock);
	if (error != 0) {
		return error;
	}
	s->serial++;
	s->tags[s->serial % 64] = d->tag;
	s->input_with |= 1u << i;
	give(s, &s->input[i], TYPE_BITSTREAM, i, size, s->serial * 1000);
	clock_interval_to_deadline(1000, NSEC_PER_MSEC, &end);
	while (s->error == 0 && mach_absolute_time() < end) {
		uint32_t next;

		(void)hear(ANSWERS);
		(void)hear(DEBUG);
		if (s->changed & 1u << PORT_BITSTREAM) {
			const uint32_t coded = setting(s, HFI_RESOLUTION)[0], cut = setting(s, HFI_CROP)[1];

			if (!(s->started & 1u << PORT_RAW) && session_output(s)) {
				continue;
			}
			d->width = (coded >> 16) - (cut >> 16);
			d->height = (coded & 0xffff) - (cut & 0xffff);
			d->status = (s->started & 1u << PORT_RAW) || d->width != s->width || d->height != s->height ? HAKIOS_VIDC_CHANGED : HAKIOS_VIDC_FAILED;
			say("session %#x: the stream is %u x %u now\n", s->id, d->width, d->height);
			return 0;
		}
		if (s->taken_out < s->out_n) {
			const uint32_t n = s->taken_out++ % 64, coded = setting(s, HFI_RESOLUTION)[0];
			const uint32_t *cut = setting(s, HFI_CROP);

			next = s->out_index[n];
			if (next >= s->pictures) {
				continue;
			}
			if (s->out_bytes[n] == 0) {
				give(s, &s->picture[next], TYPE_RAW, next, 0, 0);
				continue;
			}
			s->held |= 1u << next;
			d->picture = next;
			d->tag = s->tags[(s->out_time[n] / 1000) % 64];
			d->width = (coded >> 16) - (cut[0] >> 16) - (cut[1] >> 16);
			d->height = (coded & 0xffff) - (cut[0] & 0xffff) - (cut[1] & 0xffff);
			d->bits = s->ten ? 10 : 8;
			d->status = HAKIOS_VIDC_PICTURE;
			return 0;
		}
		/* taken, and nothing for a while after: there is no picture of it */
		if (!(s->input_with & 1u << i)) {
			if (taken_at == 0) {
				taken_at = mach_absolute_time();
			} else {
				uint64_t ns;

				absolutetime_to_nanoseconds(mach_absolute_time() - taken_at, &ns);
				if (ns > 60 * NSEC_PER_MSEC) {
					d->status = HAKIOS_VIDC_NOTHING;
					return 0;
				}
			}
		}
		lck_mtx_unlock(&vidc_lock);
		delay_for_interval(200, NSEC_PER_USEC);
		lck_mtx_lock(&vidc_lock);
	}
	say("session %#x: packet %llu (%u bytes): %s\n", s->id, s->serial, size, s->error ? "an error" : "no answer in a second");
	s->error = s->error ? s->error : 1;
	return 0;
}

static int
do_copy(struct session *s, const struct hakios_vidc_copy *c)
{
	const uint32_t i = c->picture;
	int error = 0;

	if (s->id == 0 || i >= s->pictures || !(s->held & 1u << i)) {
		return EINVAL;
	}
	if (c->y != 0) {
		const uint32_t coded = setting(s, HFI_RESOLUTION)[0], *cut = setting(s, HFI_CROP), pixel = s->ten ? 2 : 1;
		const uint32_t left = (cut[0] >> 16) & ~1u, top = (cut[0] & 0xffff) & ~1u;
		const uint32_t width = MIN((coded >> 16) - left, (c->width + 1) & ~1u) * pixel, height = MIN((coded & 0xffff) - top, (c->height + 1) & ~1u);
		const vm_offset_t y = s->picture[i].va + top * s->stride + left * pixel;
		const vm_offset_t uv = s->picture[i].va + (s->lines + top / 2) * s->stride + left * pixel;

		lck_mtx_unlock(&vidc_lock);
		flush_dcache64((addr64_t)s->picture[i].va, s->picture[i].size, FALSE);
		for (uint32_t l = 0; l < MIN(height, c->height) && error == 0; l++) {
			error = copyout((const void *)(y + l * s->stride), (user_addr_t)(c->y + l * c->y_stride), MIN(width, c->width * pixel));
		}
		for (uint32_t l = 0; l < height / 2 && error == 0; l++) {
			error = copyout((const void *)(uv + l * s->stride), (user_addr_t)(c->uv + l * c->uv_stride), width);
		}
		lck_mtx_lock(&vidc_lock);
	}
	s->held &= ~(1u << i);
	give(s, &s->picture[i], TYPE_RAW, i, 0, 0);
	return error;
}

static int
vidc_ioctl(dev_t dev, u_long what, caddr_t data, __unused int flags, __unused struct proc *p)
{
	struct session *s = &sessions[minor(dev) % SESSIONS];
	int error;

	lck_mtx_lock(&vidc_lock);
	if (s->busy) {
		error = EBUSY;
	} else {
		const uint64_t began = mach_absolute_time();
		uint64_t ns;

		s->busy = true;
		error = what == HAKIOS_VIDC_OPEN ? do_open(s, (const struct hakios_vidc_open *)data) :
		    what == HAKIOS_VIDC_DECODE ? do_decode(s, (struct hakios_vidc_decode *)data) :
		    what == HAKIOS_VIDC_COPY ? do_copy(s, (const struct hakios_vidc_copy *)data) : ENOTTY;
		absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
		*(what == HAKIOS_VIDC_COPY ? &s->copy_ns : &s->decode_ns) += ns;
		s->busy = false;
	}
	lck_mtx_unlock(&vidc_lock);
	return error;
}

static const struct cdevsw vidc_cdevsw = {
	.d_open = vidc_open, .d_close = vidc_close, .d_read = eno_rdwrt, .d_write = eno_rdwrt, .d_ioctl = vidc_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_select = eno_select, .d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static void
vidc_thread(__unused void *argument, __unused wait_result_t result)
{
	uint32_t pause = 0, rounds = 3, after = level == 4 ? 3 : 20;       /* (for the tests iOS is up by then, and its log is read) */

	PE_parse_boot_argn("vidc_after", &after, sizeof(after));
	PE_parse_boot_argn("vidc_rounds", &rounds, sizeof(rounds));
	PE_parse_boot_argn("vidc_pause", &pause, sizeof(pause));
	PE_parse_boot_argn("vidc_keep", &keep, sizeof(keep));
	ms(after * 1000);
	if (level == 4) {
		const int major = cdevsw_add(-1, &vidc_cdevsw);

		if (!look() || major < 0 || devfs_make_node_clone(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, vidc_clone, "hakios-vidc") == NULL) {
			say("no " HAKIOS_VIDC_DEVICE "\n");
			thread_terminate(current_thread());
		}
		say(HAKIOS_VIDC_DEVICE " is there\n");
		for (;;) {
			uint64_t ns = 0;
			bool used = false;

			ms(1000);
			lck_mtx_lock(&vidc_lock);
			for (uint32_t i = 0; i < SESSIONS; i++) {
				used = used || sessions[i].id != 0;
			}
			absolutetime_to_nanoseconds(mach_absolute_time() - chip_idle_since, &ns);
			if (chip_is_on && !dead && !used && (broken || ns > 3 * NSEC_PER_SEC)) {
				chip_off();
			}
			lck_mtx_unlock(&vidc_lock);
		}
	}
	if (level == 6 && look()) {
		uint32_t which = CODEC_HEVC, times = 10, order = 0;

		/* what brings the phone down? sessions one after another (vidc_which=, vidc_times=, vidc_order=, vidc_gap=) */
		PE_parse_boot_argn("vidc_which", &which, sizeof(which));
		PE_parse_boot_argn("vidc_times", &times, sizeof(times));
		PE_parse_boot_argn("vidc_order", &order, sizeof(order));
		PE_parse_boot_argn("vidc_gap", &gap, sizeof(gap));
		level = 5;
		lck_mtx_lock(&vidc_lock);
		if (chip_on()) {
			for (uint32_t i = 0; i < times && !broken; i++) {
				for (uint32_t k = 0; k < 6; k++) {
					say("session %u of %u in %u ms (%llu MB taken)\n", i + 1, times, (6 - k) * 250, bytes_taken >> 20);
					ms(250);
				}
				clip_test(which % CODECS, order != 0);
			}
			chip_off();
		}
		lck_mtx_unlock(&vidc_lock);
		say("done\n");
	} else if (look() && level >= 2) {
		lck_mtx_lock(&vidc_lock);
		for (uint32_t round = 0; round < (level >= 3 ? rounds : 1) && !broken; round++) {
			say("round %u\n", round);
			ms(300);
			if (chip_on()) {
				say("THE VIDEO CHIP ANSWERS\n");
				for (uint32_t i = 0; level == 3 && i < CODECS * 2 && !broken; i++) {
					ms(pause);
					clip_test(i % CODECS, i >= CODECS);
				}
				chip_off();
			}
		}
		lck_mtx_unlock(&vidc_lock);
		say("done\n");
	}
	thread_terminate(current_thread());
}

void hakios_vidc_init(void);
void
hakios_vidc_init(void)
{
	thread_t thread;

	if (!PE_parse_boot_argn("vidc", &level, sizeof(level)) || level == 0) {
		return;
	}
	PE_parse_boot_argn("vidc_pc", &codec_off_between, sizeof(codec_off_between));
	if (hakios_board() == NULL || strcmp(hakios_board()->name, "giuliac") != 0) {
		say("only known on the OnePlus Ace 5\n");
		return;
	}
	lck_grp_init(&vidc_group, "vidc", LCK_GRP_ATTR_NULL);
	lck_mtx_init(&vidc_lock, &vidc_group, LCK_ATTR_NULL);
	if (kernel_thread_start(vidc_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
