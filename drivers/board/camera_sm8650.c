/*
 * camera_sm8650.c (giuliac, 2026-12-29): the OnePlus Ace 5's cameras, first steps. Boot-arg cam65=N (default 0: nothing at all):
 *
 *   cam65=1  a look, reading only: the pins, GCC's camera branches, the supplies' addresses in the command database
 *   cam65=2  ... and the ultra-wide IMX355 powered up as Android does it, its chip ID read, and powered down again
 *   cam65=2 or 3 with cam65_main=1  the same for the main camera's IMX906 instead: 2048 x 1536 RAW10 (its 50 million pixels, 16 as one),
 *            through CSIPHY 1 in C-PHY, three trios of 2.5 Gsym/s; cam65_main=2: the main camera, then the ultra-wide, the same moment
 *   cam65=3  ... and between the two its frames, 1632 x 1224 RAW10, through CSIPHY 0, CSID-lite 0 and IFE-lite 0 into memory: first the
 *            sensor's own colour bars, then what it sees; each told as a 160 x 120 picture, "cam65: pic NAME ROW.PART hex" (R G B)
 *   cam65=7  /dev/hakios-camera (include/board/camera.h) for iOS's camera daemon (components/camera): sensor 1, Darwin's back camera, is the
 *            main one, 3 the ultra-wide (its number on the Xiaomi: camera_device.c asks for it below the app's 1x); one at a time, powered
 *            only while the device is open. cam65_main=0: the ultra-wide alone, as sensor 1. Also by cam=5, the word the loader knows: it then tells Darwin of a camera
 *            (run.c: /product/camera, /arm-io/isp), without which SpringBoard shows neither Camera nor its button
 *
 * The path's numbers: camcc-pineapple.c, cam_ife_csid_lite880.h, cam_vfe_lite88x.h, cam_csiphy_2_2_0_hwreg.h; the order is
 * camera_sm8850.c's, which shows pictures on the Xiaomi. The frames' stream (0x800, mask 0x20) shares the touch screen's SMMU bank.
 *
 * cam65_delay=S (default 45): seconds after the start before anything. Every number is this phone's or its chip's: Android's device tree
 * (qcom/camera/oplus/giulia_camera_overlay_common.dtsi, cam-sensor1; pineapple-camera.dtsi; pineapple-gdsc.dtsi), camcc-pineapple.c, and
 * the phone's own com.qti.sensormodule.sunny_imx355.bin (chip ID 0x0355 at 0x0016, 19.2 MHz). The shape is camera_sm8850.c's.
 *
 *   ultra-wide IMX355   CCI 0 master 0: gpio113 data, gpio114 clock, driven by hand here; reset gpio14; MCLK2 on gpio102 (function 1)
 *                       VIO L5M 1.8 V, VANA L4M 2.8 V, VDIG L2G 1.2 V
 *   main IMX906         CCI 0 master 1: gpio115 data, gpio116 clock; reset gpio82; MCLK1 on gpio101; C-PHY, three trios, on CSIPHY 1
 *                       (cam-sensor0) VANA L6M 1.8 V, a second L3M 2.8 V, VDIG L1M 1.1 V, VIO L5M 1.8 V, the lens's L7M 2.8 V, in the
 *                       order of the phone's own com.qti.sensormodule.sunny_imx906.bin (scratch-keep/sensormodule.py). Its focus motor, a
 *                       JD5516W on the same wires at 0x0c: that file's commands (lens_start()); cam65_lens=0: left alone. The stabiliser
 *                       (0x0e) is not driven yet
 *   front IMX480        (its chip ID is the IMX471's, as the phone's own file has it) Android's cam-sensor3, on a bus of its own (QUP SE9): gpio4 data, gpio5 clock, by hand as well; reset gpio7; MCLK4 on
 *                       gpio104; D-PHY, four lanes, on CSIPHY 4; VANA L4M 2.8 V, VDIG L2M 1.05 V, VIO L5M 1.8 V; 2304 x 1728 RAW10. Darwin's
 *                       sensor 2; cam65=2 or 3 with cam65_main=3: it alone, a look or its frames
 *
 * Only Android's voltages. The camera's rails are voted to nominal and left there: this processor has one vote a rail, and the display's
 * may hang on it. Everything else that was switched on is switched off again. Nothing here touches storage.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/board/input.h>            /* hakios_rpmh_lock() */
#include <sys/systm.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <miscfs/devfs/devfs.h>
#include <sys/board/camera.h>

#include "kernel.h"
#include "board.h"
#include "mmio.h"
#include "cmd_db.h"
#include "rpmh.h"
#include "own_imx355.h"
#include "own_imx906.h"
#include "own_imx480.h"
#include "lens_sweep.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_wcomb(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t va);
extern void flush_dcache64(addr64_t addr, unsigned count, int phys);
extern bool hakios_touch_smmu_share(uint64_t iova, uint64_t l3, uint32_t *bank);
extern bool hakios_touch_smmu_gigabyte(uint32_t n, uint64_t l2, uint32_t *bank);
extern void hakios_tl(const char *format, ...) __printflike(1, 2);
#define say(...)                hakios_tl("cam65: " __VA_ARGS__)

#define CAMCC_PHYS              0x0ade0000UL
#define CAMCC_SIZE              0x20000UL
#define TITAN_TOP_GDSCR         0x132bc
#define TITAN_TOP_CFG           (TITAN_TOP_GDSCR + 4)
#define MCLK_CMD(n)             (0x15000u + 0x1cu * (n))
#define MCLK_CBCR(n)            (MCLK_CMD(n) + 0x18)
#define GCC_CAMERA_AHB          0x26004
#define CORNER_NOMINAL          256

#define PULL_UP                 3u
#define FUNC(f)                 ((uint32_t)(f) << 2)
#define OUTPUT                  (1u << 9)
#define EGPIO_PRESENT           (1u << 11)
#define EGPIO_ENABLE            (1u << 12)

#define VRM_VOLTAGE             0
#define VRM_ENABLE              4
#define VRM_MODE                8
#define VRM_MODE_HPM            7

struct supply {
	const char *what, *name;
	uint32_t mv, after_ms;
};
static const struct supply uw_supplies[] = {
	{ "VIO", "ldom5", 1800, 1 }, { "VANA", "ldom4", 2800, 1 }, { "VDIG", "ldog2", 1200, 1 },
};
static const struct supply main_supplies[] = {
	{ "VANA", "ldom6", 1800, 1 }, { "V_CUSTOM1", "ldom3", 2800, 1 }, { "VDIG", "ldom1", 1100, 1 }, { "VIO", "ldom5", 1800, 1 },
	{ "VAF", "ldom7", 2800, 1 },
};
static const struct supply front_supplies[] = {
	{ "VANA", "ldom4", 2800, 1 }, { "VDIG", "ldom2", 1050, 1 }, { "VIO", "ldom5", 1800, 1 },
};
static const struct sensor {
	const char *name;
	uint16_t id;
	unsigned sda, scl, reset, mclk, mclk_pin, count;
	const struct supply *supplies;
	uint32_t width, height, phy;
	bool trios;                                     /* C-PHY, three trios (else D-PHY, four lanes and a clock's) */
	uint32_t frame_lines, line_ns, margin;          /* a frame of 30 a second, in lines; it may be twice as long */
	const char *chip;
	uint32_t lines_most, gain_most, gain_scale;     /* exposure lines; analogue gain x 16; its code is scale - scale / gain */
} the_ultra_wide = { "ULTRA-WIDE IMX355", 0x0355, 113, 114, 14, 2, 102, 3, uw_supplies, 1632, 1224, 0, false, 5224, 6375, 20, "IMX355", 5200, 16 * 16, 1024 },
  the_main = { "MAIN IMX906", 0x0906, 115, 116, 82, 1, 101, 5, main_supplies, 2048, 1536, 1, true, 13312, 2504, 48, "IMX906", 13264, 64 * 16, 16384 },
  the_front = { "FRONT IMX480", 0x0471, 4, 5, 7, 4, 104, 3, front_supplies, 2304, 1728, 4, false, 7526, 4429, 20, "IMX480", 7506, 16 * 16, 1024 };
static const struct sensor *sensor = &the_ultra_wide;   /* (chosen once, before anything is touched) */
#define supplies                (sensor->supplies)
#define SUPPLIES                (sensor->count)
#define SDA                     (sensor->sda)
#define SCL                     (sensor->scl)
#define RESET                   (sensor->reset)
#define MCLK                    (sensor->mclk)
#define MCLK_PIN                (sensor->mclk_pin)

static vm_offset_t tlmm, gcc, camcc, db, rsc;

static void
ms(uint32_t n)
{
	delay_for_interval(n, NSEC_PER_MSEC);
}

/* ---- pins, and I2C by hand (some 80 kHz: a line is pulled low or let go) ---- */

static void
pin_cfg(unsigned n, uint32_t cfg)
{
	vm_offset_t at = tlmm + 0x1000UL * n;

	if (rd(at) & EGPIO_PRESENT) {
		cfg |= EGPIO_PRESENT | EGPIO_ENABLE;
	}
	wr(at, cfg);
}

static void
pin_out(unsigned n, bool high)
{
	wr(tlmm + 0x1000UL * n + 4, high ? 2 : 0);
	pin_cfg(n, OUTPUT);
}

static bool
pin_in(unsigned n)
{
	return rd(tlmm + 0x1000UL * n + 4) & 1;
}

static void
half(void)
{
	delay_for_interval(5, NSEC_PER_USEC);
}

static void
line(unsigned n, bool high)
{
	wr(tlmm + 0x1000UL * n + 4, 0);
	pin_cfg(n, PULL_UP | (high ? 0 : OUTPUT));
}

static void
i2c_start(void)
{
	line(SDA, true);
	line(SCL, true);
	half();
	line(SDA, false);
	half();
	line(SCL, false);
	half();
}

static void
i2c_stop(void)
{
	line(SDA, false);
	half();
	line(SCL, true);
	half();
	line(SDA, true);
	half();
}

static bool
i2c_bit(bool out)
{
	bool in;

	line(SDA, out);
	half();
	line(SCL, true);
	for (unsigned stretched = 0; !pin_in(SCL) && stretched < 100; stretched++) {
		half();
	}
	half();
	in = pin_in(SDA);
	line(SCL, false);
	return in;
}

static bool
i2c_write(uint8_t byte)
{
	for (int bit = 7; bit >= 0; bit--) {
		(void)i2c_bit((byte >> bit) & 1);
	}
	return !i2c_bit(true);
}

static uint8_t
i2c_read(bool more)
{
	uint8_t byte = 0;

	for (int bit = 7; bit >= 0; bit--) {
		byte = (uint8_t)(byte << 1 | i2c_bit(true));
	}
	(void)i2c_bit(!more);
	return byte;
}

static bool
read16(uint8_t address, uint16_t reg, uint16_t *value)
{
	bool ok;
	uint8_t high;

	i2c_start();
	ok = i2c_write((uint8_t)(address << 1)) && i2c_write((uint8_t)(reg >> 8)) && i2c_write((uint8_t)reg);
	if (ok) {
		i2c_start();
		ok = i2c_write((uint8_t)(address << 1 | 1));
	}
	if (ok) {
		high = i2c_read(true);
		*value = (uint16_t)(high << 8 | i2c_read(false));
	}
	i2c_stop();
	return ok;
}

/* ---- supplies, rails, clocks ---- */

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

static uint32_t
address_of(const char *name)
{
	return hakios_cmd_db_address((const struct cmd_db_header *)db, hakios_board()->rpmh.cmd_db_size, name);
}

static bool
supply(unsigned i, bool on)
{
	uint32_t at = address_of(supplies[i].name);

	if (at == 0) {
		say("%s: %s is not in the command database\n", supplies[i].what, supplies[i].name);
		return false;
	}
	if (!on) {
		return send(at + VRM_ENABLE, 0, supplies[i].name);
	}
	return send(at + VRM_VOLTAGE, supplies[i].mv, supplies[i].name) && send(at + VRM_MODE, VRM_MODE_HPM, supplies[i].name) &&
	       send(at + VRM_ENABLE, 1, supplies[i].name);
}

static bool
rail(const char *name)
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
	say("%s: step %u (level %u)\n", name, at, levels[at]);
	return send(address, at, name);
}

static bool
titan_top(void)
{
	uint32_t before = rd(camcc + TITAN_TOP_GDSCR);

	if (!(rd(camcc + TITAN_TOP_CFG) & (1u << 16))) {
		wr(camcc + TITAN_TOP_GDSCR, before | 1u << 11);                 /* RETAIN_FF_ENABLE ("qcom,retain-regs") */
		wr(camcc + TITAN_TOP_GDSCR, (before | 1u << 11) & ~1u);         /* SW_COLLAPSE off */
		for (unsigned i = 0; i < 50 && !(rd(camcc + TITAN_TOP_CFG) & (1u << 16)); i++) {
			delay_for_interval(100, NSEC_PER_USEC);
		}
	}
	say("titan_top_gdsc: %#x -> %#x, cfg %#x\n", before, rd(camcc + TITAN_TOP_GDSCR), rd(camcc + TITAN_TOP_CFG));
	return (rd(camcc + TITAN_TOP_CFG) & (1u << 16)) != 0;
}

static bool
mclk(bool on)
{
	unsigned ones = 0;

	if (!on) {
		wr(camcc + MCLK_CBCR(MCLK), rd(camcc + MCLK_CBCR(MCLK)) & ~1u);
		pin_out(MCLK_PIN, false);
		return true;
	}
	wr(camcc + MCLK_CMD(MCLK) + 4, 1);                      /* the crystal's 19.2 MHz (source 0), divided by 1 */
	wr(camcc + MCLK_CMD(MCLK), rd(camcc + MCLK_CMD(MCLK)) | 1);
	for (unsigned i = 0; i < 100 && (rd(camcc + MCLK_CMD(MCLK)) & 1); i++) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
	wr(camcc + MCLK_CBCR(MCLK), rd(camcc + MCLK_CBCR(MCLK)) | 1);
	for (unsigned i = 0; i < 100 && (rd(camcc + MCLK_CBCR(MCLK)) & (1u << 31)); i++) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
	pin_cfg(MCLK_PIN, FUNC(1));
	for (unsigned i = 0; i < 1000; i++) {
		ones += pin_in(MCLK_PIN);
	}
	say("MCLK%u: cmd %#x cfg %#x branch %#x; its pin high in %u of 1000 looks\n", MCLK, rd(camcc + MCLK_CMD(MCLK)),
	    rd(camcc + MCLK_CMD(MCLK) + 4), rd(camcc + MCLK_CBCR(MCLK)), ones);
	return !(rd(camcc + MCLK_CBCR(MCLK)) & (1u << 31));
}

/* ---- the way of the frames ---- */

#define LITE_PHYS               0x0accb000UL    /* CSID-lite 0; IFE-lite 0's top at + 0x1000, its bus at + 0x1200 */
#define PHY_PHYS(n)             (0x0ace4000UL + 0x2000UL * (n))
#define SMMU_PHYS               0x15000000UL
#define SMMU_PAGES              128             /* synaptics.c's */
#define FRAME_STREAM            0x800u
#define FRAME_IOVA              0x3c000000ull
#define FRAME_W                 (sensor->width)
#define FRAME_H                 (sensor->height)
#define FRAME_LINE              (FRAME_W * 5u / 4u)             /* 2040 bytes for the ultra-wide */
#define FRAME_STRIDE            ((FRAME_LINE + 15u) & ~15u)
#define FRAMES                  4u
#define FRAME_SIZE              0x500000u                       /* the most is the front one's 2880 x 1728 bytes */
#define FRAME_BYTES             (FRAMES * FRAME_SIZE)           /* ten 2 MB slots */
#define FRAME_SLOTS             (FRAME_BYTES >> 21)
#define FRAME_FILL              0xa5u

#define CSID_RESET_CFG          0x00c
#define CSID_RESET_CMD          0x010
#define CSID_IRQ_CMD            0x014
#define CSID_RUP_AUP            0x018
#define CSID_TOP_STATUS         0x07c
#define CSID_TOP_MASK           0x080
#define CSID_TOP_CLEAR          0x084
#define CSID_RX_STATUS          0x09c
#define CSID_RX_MASK            0x0a0
#define CSID_RX_CLEAR           0x0a4
#define CSID_RDI0_STATUS        0x0ec
#define CSID_RDI0_MASK          0x0f0
#define CSID_RDI0_CLEAR         0x0f4
#define CSID_RX_CFG0            0x200
#define CSID_RX_CFG1            0x204
#define CSID_RX_CAPTURE         0x208
#define CSID_RX_UNMAPPED        0x210
#define CSID_RX_LONG            0x220
#define CSID_RX_PACKETS         0x240
#define CSID_RX_CRC             0x248
#define CSID_RDI0_CFG0          0x500
#define CSID_RDI0_CTRL          0x504
#define CSID_RDI0_MEASURE       0x588
#define IFE_VIOLATION           0x1264
#define IFE_OVERFLOW            0x1268
#define IFE_SIZE_VIOLATION      0x1270
#define WM(n)                   (0x1400 + (n))

static vm_offset_t lite, phy, smmu, context, frame, frame_l3;
static uint32_t bank, groups[2] = { ~0u, ~0u };

static bool
branch(uint32_t off, const char *name)
{
	wr(camcc + off, rd(camcc + off) | 1);
	for (unsigned i = 0; i < 100 && (rd(camcc + off) & (1u << 31)); i++) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
	if (rd(camcc + off) & (1u << 31)) {
		say("clock %s (%#x): %#x: DOES NOT RUN\n", name, off, rd(camcc + off));
		return false;
	}
	return true;
}

static bool
rcg(uint32_t off, uint32_t source, uint32_t half_divider, const char *name)
{
	wr(camcc + off, rd(camcc + off) | 2);                   /* its root forced on: an update nobody asks for may never end */
	wr(camcc + off + 4, (rd(camcc + off + 4) & ~(0x71fu | 1u << 20)) | source << 8 | (half_divider - 1));
	wr(camcc + off, rd(camcc + off) | 1);
	for (unsigned i = 0; i < 100 && (rd(camcc + off) & 1); i++) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
	if (rd(camcc + off) & (1u << 31 | 1u)) {
		say("clock source %s (%#x): %#x %#x: NOT SET\n", name, off, rd(camcc + off), rd(camcc + off + 4));
		return false;
	}
	return true;
}

/* camcc's PLL0, 1200 MHz (Lucid OLE; cam_cc_pll0_config) */
static bool
pll0(void)
{
	static const struct { uint32_t off, value; } set[] = {
		{ 0x10, 0x3e | 0x44u << 16 | 0x44u << 24 }, { 0x14, 0x8000 }, { 0x20, 0x20485699 }, { 0x24, 0x00182261 }, { 0x28, 0x82aa299c },
		{ 0x2c, 0 }, { 0x30, 3 }, { 0x34, 0x9000 }, { 0x38, 0x34 }, { 0x18, 0x8400 }, { 0x1c, 5 },
	};

	if ((rd(camcc) & (1u << 31)) && (rd(camcc + 4) & 1)) {
		return true;
	}
	for (unsigned i = 0; i < sizeof(set) / sizeof(set[0]); i++) {
		wr(camcc + set[i].off, set[i].value);
	}
	wr(camcc, rd(camcc) & ~1u);
	wr(camcc + 4, 0);
	wr(camcc, rd(camcc) | 4);
	wr(camcc + 4, 1);
	for (unsigned i = 0; i < 100 && !(rd(camcc) & (1u << 31)); i++) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
	say("PLL0: mode %#x: %s\n", rd(camcc), (rd(camcc) & (1u << 31)) ? "locked" : "DOES NOT LOCK");
	if (!(rd(camcc) & (1u << 31))) {
		return false;
	}
	wr(camcc + 0x18, rd(camcc + 0x18) | 7);
	wr(camcc, rd(camcc) | 1);
	return true;
}

/*
 * MM1, the cameras' way to memory and the video chip's (vidc_sm8650.c): a switch, not a bandwidth (Linux's interconnect/qcom/pineapple.c,
 * enable_mask). Not taken away while a video is being decoded.
 */
extern bool hakios_vidc_is_on(void);

static void
bus_vote(bool on)
{
	const uint32_t address = hakios_cmd_db_address((const struct cmd_db_header *)db, hakios_board()->rpmh.cmd_db_size, "MM1");

	if (address == 0) {
		say("MM1: not in the command database\n");
	} else if (on || !hakios_vidc_is_on()) {
		(void)send(address, on ? 1u << 30 | 1u << 29 | 1 : 1u << 30, "MM1");
	}
}

static bool
clocks(void)
{
	const uint32_t half = sensor == &the_ultra_wide ? 6 : 5;        /* 1200 MHz by 2.5 for the fast links, by 3 */
	const uint32_t timer = 0x150e0 + (sensor->phy == 4 ? 0x84 : 0x24 * sensor->phy);        /* its CSIPHY's; the branches follow */
	bool ok;

	wr(gcc + 0x26010, rd(gcc + 0x26010) | 1);               /* camera_hf_axi, camera_sf_axi */
	wr(gcc + 0x2601c, rd(gcc + 0x2601c) | 1);
	if (!pll0()) {
		return false;
	}
	ok = rcg(0x10034, 2, 15, "slow_ahb") & rcg(0x10018, 2, 4, "fast_ahb") & rcg(0x1325c, 2, 4, "camnoc_axi_rt") &
	    rcg(0x1104c, 1, half, "cphy_rx") & rcg(0x13000, 1, half, "ife_lite") & rcg(0x13028, 1, half, "ife_lite_csid") &
	    rcg(timer, 1, 6, "csiphytimer");
	ok &= branch(0x132d0, "core_ahb") & branch(0x13220, "cpas_ahb") & branch(0x1322c, "cpas_fast_ahb") &
	    branch(0x13294, "camnoc_xo") & branch(0x13290, "camnoc_dcd_xo") & branch(0x13274, "camnoc_axi_rt") &
	    branch(0x13024, "cpas_ife_lite") & branch(0x13050, "ife_lite_ahb") & branch(0x13018, "ife_lite") &
	    branch(0x13040, "ife_lite_csid") & branch(0x1304c, "ife_lite_cphy_rx") & branch(0x15100, "csid_csiphy_rx") &
	    branch(timer + 0x18, "csiphytimer") & branch(timer + 0x1c, "csiphy") & branch(0x13284, "camnoc_axi_nrt") &
	    branch(0x132b8, "qdss_debug_xo") & branch(0x13318, "drv_ahb") & branch(0x13314, "drv_xo");
	return ok;
}

/*
 * The cameras' own network on the chip (cpastop_v880_100.h; camera_sm8850.c found the same: without this the writer overflows, as nothing
 * leaves it): its Q-channel's yes waited for, asked for by force if it does not come, then the IFE-lites' port ("RT3-IFE_PDAF_
 * LINEAR_IFELITE") as Android has it.
 */
static vm_offset_t cpas, camnoc;

static bool
network_on(void)
{
	static const struct { uint16_t off; uint32_t value; } rt3[] = {
		{ 0x9630, 0x65555544 }, { 0x9634, 0x66666666 }, { 0x9638, 0x1c40 }, { 0x9640, 0xffffff00 }, { 0x9648, 0x000f },
	};
	uint32_t before;

	cpas = cpas != 0 ? cpas : ml_io_map(0x0ac13000, 0x1000);
	camnoc = camnoc != 0 ? camnoc : ml_io_map(0x0ac19000, 0xb000);
	/* (Android's errata list for this chip, "enable_icp_clk_for_qchannel": it says yes only while the cameras' processor has its clock) */
	if (!rcg(0x131a4, 3, 2, "icp") || !branch(0x131bc, "icp") || !branch(0x131c8, "icp_ahb")) {
		return false;
	}
	before = rd(cpas + 0x60);
	for (unsigned i = 0; i < 100 && !(rd(cpas + 0x60) & 1); i++) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
	if (!(rd(cpas + 0x60) & 1)) {
		wr(cpas + 0x5c, 1);
		for (unsigned i = 0; i < 100 && !(rd(cpas + 0x60) & 1); i++) {
			delay_for_interval(10, NSEC_PER_USEC);
		}
	}
	say("CPAS %#x %#x; the network's Q-channel: %#x -> %#x (ctrl %#x)\n", rd(cpas), rd(cpas + 4), before, rd(cpas + 0x60), rd(cpas + 0x5c));
	wr(camcc + 0x131bc, rd(camcc + 0x131bc) & ~1u);
	wr(camcc + 0x131c8, rd(camcc + 0x131c8) & ~1u);
	if (!(rd(cpas + 0x60) & 1)) {
		return false;                   /* (its registers are not to be touched then: that reset the Xiaomi) */
	}
	for (unsigned i = 0; i < sizeof(rt3) / sizeof(rt3[0]); i++) {
		wr(camnoc + rt3[i].off, rt3[i].value);
	}
	wr(camnoc + 0x8, 1);                    /* its error logger on */
	return true;
}

/* a match group for one stream: free ("fault") as the other drivers take theirs; exact streams only (a masked group is refused) */
static bool
stream(unsigned which, uint32_t id)
{
	uint32_t count = rd(smmu + 0x20) & 0xff;

	for (uint32_t n = count; n-- > 6;) {
		if (rd(smmu + 0x800 + 4 * n) == 0 && (rd(smmu + 0xc00 + 4 * n) >> 16 & 3) == 2) {
			wr(smmu + 0xc00 + 4 * n, bank);
			wr(smmu + 0x800 + 4 * n, 1u << 31 | id);
			groups[which] = n;
			return true;
		}
	}
	say("memory: no free match group for stream %#x\n", id);
	return false;
}

static bool
memory_on(void)
{
	bool shared = false;
	uint64_t *l3;

	if (frame == 0 && (kmem_alloc(kernel_map, &frame, FRAME_BYTES, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS ||
	    kmem_alloc(kernel_map, &frame_l3, FRAME_SLOTS * 0x1000, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS)) {
		say("memory: none\n");
		return false;
	}
	l3 = (uint64_t *)frame_l3;
	for (uint32_t off = 0; off < FRAME_BYTES; off += 0x1000) {
		l3[off >> 12] = kvtophys(frame + off) | 3 | 1u << 6 | 3u << 8 | 1u << 10;
	}
	flush_dcache64((addr64_t)frame_l3, FRAME_SLOTS * 0x1000, FALSE);
	for (unsigned tries = 0; tries < 50 && !shared; tries++) {
		shared = hakios_touch_smmu_share(FRAME_IOVA, kvtophys(frame_l3), &bank);
		ms(shared ? 0 : 100);
	}
	for (uint32_t s = 1; shared && s < FRAME_SLOTS; s++) {
		shared = hakios_touch_smmu_share(FRAME_IOVA + ((uint64_t)s << 21), kvtophys(frame_l3 + s * 0x1000), &bank);
	}
	if (!shared) {
		say("memory: the touch screen's SMMU bank is not to be shared\n");
		return false;
	}
	smmu = smmu != 0 ? smmu : ml_io_map(SMMU_PHYS, 0x2000);
	context = context != 0 ? context : ml_io_map(SMMU_PHYS + (SMMU_PAGES + bank) * 0x1000UL, 0x1000);
	return stream(0, FRAME_STREAM) && stream(1, FRAME_STREAM | 0x20);
}

static void
memory_off(void)
{
	uint32_t b;

	for (unsigned i = 0; i < 2; i++) {
		if (groups[i] != ~0u) {
			wr(smmu + 0x800 + 4 * groups[i], 0);
			wr(smmu + 0xc00 + 4 * groups[i], 2u << 16);
			groups[i] = ~0u;
		}
	}
	/* (the pages are kept for good: a write still on its way must not land in somebody else's) */
	for (uint32_t s = 0; s < FRAME_SLOTS; s++) {
		(void)hakios_touch_smmu_share(FRAME_IOVA + ((uint64_t)s << 21), 0, &b);
	}
}

static bool
phy_rails(void)
{
	static const struct { const char *name; uint32_t mv; } rails[] = { { "ldoi3", 1200 }, { "ldoi2", 880 } };

	for (unsigned i = 0; i < 2; i++) {                      /* (others may hang on them: put on, never off) */
		uint32_t at = address_of(rails[i].name);

		if (at == 0 || !send(at + VRM_VOLTAGE, rails[i].mv, rails[i].name) || !send(at + VRM_MODE, VRM_MODE_HPM, rails[i].name) ||
		    !send(at + VRM_ENABLE, 1, rails[i].name)) {
			say("%s: not switched on\n", rails[i].name);
			return false;
		}
	}
	return true;
}

/* CSIPHY 1, C-PHY, three trios (csiphy_3ph_v2_2_0_reg; datarate_220_2p5Gsps, for up to 2.5 Gsym/s, or FAST: _3p3Gsps, its standard channel); the settle
 * time of 33 ns the sensor's own file gives, in 5 ns */
static bool
phy_on_trios(bool fast)
{
	static const uint16_t trios[] = { 0x000, 0x400, 0x800 };
	static const struct { uint16_t off; uint8_t value; } rate[] = {
		{ 0x268, 0xf1 }, { 0x294, 0x01 }, { 0x278, 0x20 }, { 0x288, 0x20 }, { 0x26c, 0x05 }, { 0x28c, 0x37 }, { 0x270, 0x00 }, { 0x274, 0x03 },
	}, faster[] = {
		{ 0x278, 0x10 }, { 0x26c, 0x2d }, { 0x270, 0x01 }, { 0x274, 0x00 },
	}, all[] = {
		{ 0x204, 0x00 }, { 0x2e4, 0x00 }, { 0x2e8, 0x7f }, { 0x2ec, 0x7f }, { 0x218, 0x3e }, { 0x21c, 0x41 }, { 0x220, 0x41 }, { 0x224, 0x7f },
		{ 0x228, 0x00 }, { 0x22c, 0x00 }, { 0x264, 0x01 }, { 0x244, 0xb2 }, { 0x310, 0x35 }, { 0x2bc, 0xd0 }, { 0x254, 0x00 }, { 0x240, 0x00 },
		{ 0x260, 0xa8 }, { 0x284, 0x00 }, { 0x290, 0x02 },
	};
	static const uint8_t masks[] = { 0xff, 0xff, 0xfb, 0xff, 0x7f, 0xff, 0xff, 0xef, 0xff, 0xff, 0xff };
	uint32_t settle = 6;

	PE_parse_boot_argn("cam65_settle", &settle, sizeof(settle));
	if (!phy_rails()) {
		return false;
	}
	wr(phy + 0x1000, 0x01);
	ms(2);
	wr(phy + 0x1084, 0x00);
	wr(phy + 0x108c, 0x00);
	delay_for_interval(1, NSEC_PER_USEC);
	wr(phy + 0x101c, 0x7a);
	wr(phy + 0x1018, 0x01);
	wr(phy + 0x1014, 1u << 1 | 1u << 3 | 1u << 5);          /* trios 0 to 2 */
	for (unsigned l = 0; l < 3; l++) {
		for (unsigned i = 0; i < sizeof(rate) / sizeof(rate[0]); i++) {
			wr(phy + trios[l] + rate[i].off, rate[i].value);
		}
		for (unsigned i = 0; fast && i < sizeof(faster) / sizeof(faster[0]); i++) {
			wr(phy + trios[l] + faster[i].off, faster[i].value);
		}
	}
	delay_for_interval(10, NSEC_PER_USEC);
	for (unsigned l = 0; l < 3; l++) {
		wr(phy + trios[l] + 0x20c, settle & 0xff);
		wr(phy + trios[l] + 0x208, settle >> 8 & 0xff);
		wr(phy + trios[l] + 0x210, 0x00);
		wr(phy + trios[l] + 0x214, 0x00);
	}
	for (unsigned l = 0; l < 3; l++) {
		wr(phy + trios[l] + 0x2f4, 0x00);
		wr(phy + trios[l] + 0x2f8, 0x00);
		wr(phy + trios[l] + 0x2fc, 0x00);
		wr(phy + trios[l] + 0x2f0, 0xef);
		delay_for_interval(0xd3, NSEC_PER_USEC);
	}
	for (unsigned l = 0; l < 3; l++) {
		for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
			wr(phy + trios[l] + all[i].off, all[i].value);
		}
	}
	for (unsigned i = 0; i < sizeof(masks); i++) {
		wr(phy + 0x102c + 4 * i, masks[i]);
	}
	delay_for_interval(100, NSEC_PER_USEC);
	wr(phy + 0x1000, 0x0e);
	delay_for_interval(3100, NSEC_PER_USEC);
	say("CSIPHY 1: trios %#x, settle %u, reset %#x\n", rd(phy + 0x1014), rd(phy + 0x20c), rd(phy + 0x1000));
	return true;
}

/* CSIPHY 0 or 4, D-PHY, four lanes and a clock lane (csiphy_2ph_v2_2_0_reg); the settle count of 2.5 ns */
static bool
phy_on(void)
{
	static const uint16_t lanes[] = { 0xe00, 0x000, 0x400, 0x800, 0xc00 };
	static const struct { uint16_t off; uint8_t value; } common[] = {
		{ 0x2c, 0x01 }, { 0x34, 0x0f }, { 0x1c, 0x0a }, { 0x14, 0x60 }, { 0x3c, 0xb8 }, { 0x04, 0x0c }, { 0x20, 0x00 },
	};
	static const uint8_t masks[] = { 0xff, 0xff, 0xfb, 0xff, 0x7f, 0xff, 0xff, 0xef, 0xff, 0xff, 0xff };
	uint32_t settle = 50;

	PE_parse_boot_argn("cam65_settle", &settle, sizeof(settle));
	if (!phy_rails()) {
		return false;
	}
	wr(phy + 0x1000, 0x01);
	ms(2);
	wr(phy + 0x1084, 0x00);
	wr(phy + 0x108c, 0x00);
	delay_for_interval(1, NSEC_PER_USEC);
	wr(phy + 0x101c, 0x7a);
	wr(phy + 0x1018, 0x01);
	wr(phy + 0x1014, 0xd5);                                 /* lanes 0 to 3 and the clock's */
	for (unsigned l = 0; l < 5; l++) {
		wr(phy + lanes[l] + 0x94, 0x00);
		wr(phy + lanes[l] + 0xa0, 0x00);
		wr(phy + lanes[l] + 0x90, 0x0f);
		wr(phy + lanes[l] + 0x98, 0x08);
		wr(phy + lanes[l] + 0x94, 0x07);
		delay_for_interval(0xd1, NSEC_PER_USEC);
	}
	for (unsigned l = 0; l < 5; l++) {
		vm_offset_t at = phy + lanes[l];

		wr(at + 0x30, 0x00);
		if (l == 0) {
			wr(at + 0x28, 0x04);
			wr(at + 0x00, 0x80);
			wr(at + 0x0c, 0xff);
			wr(at + 0x38, 0x1f);
		} else {
			wr(at + 0x00, 0x8e);
			wr(at + 0x38, 0xfe);
		}
		for (unsigned i = 0; i < sizeof(common) / sizeof(common[0]); i++) {
			wr(at + common[i].off, common[i].value);
		}
		wr(at + 0x08, settle & 0xff);
		wr(at + 0x10, 0x52);
	}
	for (unsigned i = 0; i < sizeof(masks); i++) {
		wr(phy + 0x102c + 4 * i, masks[i]);
	}
	delay_for_interval(100, NSEC_PER_USEC);
	wr(phy + 0x1000, 0x02);
	say("CSIPHY %u: lanes %#x, settle %u, reset %#x\n", sensor->phy, rd(phy + 0x1014), rd(phy + 0x08), rd(phy + 0x1000));
	return true;
}

/* where the frames go: the four of the moving picture, or a photograph's two (full_take()) */
static struct { uint32_t width, height, stride, size; uint64_t iova; } target;

static void
target_frames(void)
{
	target.width = FRAME_W;
	target.height = FRAME_H;
	target.stride = FRAME_STRIDE;
	target.size = FRAME_SIZE;
	target.iova = FRAME_IOVA;
}

/* (the first frame to the target's buffer N) */
static void
receiver_on(uint32_t n)
{
	wr(lite + CSID_TOP_CLEAR, 0xffffffff);
	wr(lite + CSID_RX_CLEAR, 0x0fffffff);
	wr(lite + CSID_RDI0_CLEAR, 0xffffffff);
	wr(lite + CSID_IRQ_CMD, 1);
	wr(lite + CSID_TOP_MASK, 1);
	wr(lite + CSID_RESET_CFG, 1u << 4 | 1u);                /* all of it, at once */
	wr(lite + CSID_RESET_CMD, 1);
	for (unsigned i = 0; i < 100 && !(rd(lite + CSID_TOP_STATUS) & 1); i++) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
	say("CSID-lite 0: version %#x, reset %s; IFE-lite 0: %#x, bus %#x\n", rd(lite), (rd(lite + CSID_TOP_STATUS) & 1) ? "done" : "NOT DONE",
	    rd(lite + 0x1000), rd(lite + 0x1200));
	wr(lite + CSID_TOP_CLEAR, 0xffffffff);
	wr(lite + CSID_IRQ_CMD, 1);
	wr(lite + CSID_TOP_MASK, 0xffffffff);                   /* (a status keeps only what is unmasked; nobody takes the interrupt) */
	wr(lite + CSID_RX_MASK, 0x0fffffff);
	wr(lite + CSID_RDI0_MASK, 0x3fffffff);
	wr(lite + CSID_RX_CFG0, (sensor->phy + 1) << 20 |                                       /* (the CSIPHYs counted from 1) */
	    (sensor->trios ? 1u << 24 | 0x210u << 4 | 2u : 0x3210u << 4 | 3u));                 /* C-PHY, 3 trios, or D-PHY, 4 lanes */
	wr(lite + CSID_RX_CFG1, 1u);                            /* ECC */
	wr(lite + CSID_RX_CAPTURE, 0x2bu << 4 | 3u);            /* (the last line's header, for the log: its bytes) */
	wr(lite + CSID_RDI0_CFG0, 0x2bu << 16 | 0xfu << 12 | 1u << 6 | 2u << 8);        /* VC 0, RAW10, as it comes */
	wr(lite + 0x510, 1u << 3);                              /* (the frames' size measured, for the log) */
	wr(lite + 0x580, 3);
	wr(lite + CSID_RDI0_CFG0, rd(lite + CSID_RDI0_CFG0) | 1u << 31);
	wr(lite + 0x514, 9);                                   /* overflow recovery (overflow_ctrl_en, _mode_val) */
	wr(lite + WM(0x18), 0);                                 /* packer: none */
	wr(lite + WM(0x60), 1);
	wr(lite + WM(0x64), 0xffffffff);
	wr(lite + WM(0x0c), target.height << 16 | target.stride / 16);
	wr(lite + WM(0x10), 0);
	wr(lite + WM(0x14), target.stride);
	wr(lite + WM(0x30), 0);
	wr(lite + WM(0x34), 1);
	wr(lite + WM(0x04), (uint32_t)((target.iova + (uint64_t)n * target.size) >> 8));       /* ("expanded_memory": addresses / 256) */
	wr(lite + WM(0x70), 0);
	wr(lite + WM(0x08), ((target.stride * target.height + 0xfffu) & ~0xfffu) >> 8);
	wr(lite + WM(0x88), 11u << 8);
	wr(lite + WM(0x00), 1);
	wr(lite + CSID_RUP_AUP, 0x100010);
	wr(lite + CSID_RDI0_CTRL, 1);
}

static void
receiver_off(void)
{
	wr(lite + WM(0x00), 0);
	wr(lite + CSID_RDI0_CTRL, 0);
	wr(lite + CSID_RDI0_CFG0, rd(lite + CSID_RDI0_CFG0) & ~(1u << 31));
	wr(lite + CSID_RUP_AUP, 0x100010);
	ms(1);
	wr(lite + CSID_RX_CFG0, 0);
	wr(lite + CSID_RX_CFG1, 0);
}

static bool
write8(uint8_t address, uint16_t reg, uint8_t value)
{
	bool ok;

	i2c_start();
	ok = i2c_write((uint8_t)(address << 1)) && i2c_write((uint8_t)(reg >> 8)) && i2c_write((uint8_t)reg) && i2c_write(value);
	i2c_stop();
	return ok;
}

/* the 8 high bits of a cell's reds, greens and blues (RGGB), averaged: 160 x 120 of them, 40 to a line of the log */
static void
picture(const char *name)
{
	const uint8_t *f = (const uint8_t *)frame;
	uint32_t written = 0, most = 0;

	flush_dcache64((addr64_t)frame, FRAME_BYTES, FALSE);
	for (uint32_t i = 0; i < FRAME_STRIDE * FRAME_H; i += 7) {
		written += f[i] != FRAME_FILL;
		most = MAX(most, f[i]);
	}
	say("%s: %u %% of the frame's memory written, brightest %u\n", name, written * 100 / (FRAME_STRIDE * FRAME_H / 7), most);
	if (written == 0) {
		return;
	}
	for (uint32_t row = 0; row < 120; row++) {
		for (uint32_t part = 0; part < 4; part++) {
			char text[40 * 6 + 1];

			for (uint32_t col = 0; col < 40; col++) {
				uint32_t sum[3] = { 0, 0, 0 }, count[3] = { 0, 0, 0 }, x0 = (part * 40 + col) * 10, y0 = row * 10;

				for (uint32_t y = y0; y < y0 + 10; y++) {
					for (uint32_t x = x0; x < x0 + 10; x++) {
						unsigned c = (y & 1) + (x & 1);

						sum[c] += f[y * FRAME_STRIDE + x / 4 * 5 + x % 4];
						count[c]++;
					}
				}
				snprintf(text + col * 6, 7, "%02x%02x%02x", sum[0] / count[0], sum[1] / count[1], sum[2] / count[2]);
			}
			say("pic %s %u.%u.0 %.120s\n", name, row, part, text);
			say("pic %s %u.%u.1 %s\n", name, row, part, text + 120);
		}
	}
}

/* the last picture larger: 408 x 306, a cell of 4 x 4, "big ROW.PART hex" of 20 cells; slowly, for the log to keep up */
static void
big_picture(void)
{
	const uint8_t *f = (const uint8_t *)frame;

	for (uint32_t row = 0; row < 306; row++) {
		for (uint32_t part = 0; part * 20 < 408; part++) {
			char text[20 * 6 + 1] = "";

			for (uint32_t col = 0; col < 20 && part * 20 + col < 408; col++) {
				uint32_t sum[3] = { 0, 0, 0 }, count[3] = { 0, 0, 0 };

				for (uint32_t y = row * 4; y < row * 4 + 4; y++) {
					for (uint32_t x = (part * 20 + col) * 4; x < (part * 20 + col) * 4 + 4; x++) {
						unsigned c = (y & 1) + (x & 1);

						sum[c] += f[y * FRAME_STRIDE + x / 4 * 5 + x % 4];
						count[c]++;
					}
				}
				snprintf(text + col * 6, 7, "%02x%02x%02x", sum[0] / count[0], sum[1] / count[1], sum[2] / count[2]);
			}
			say("big %u.%u %s\n", row, part, text);
			ms(1);
		}
	}
}

/* exposure lines (a frame less some: 30 a second) and analogue gain, as one number: lines x gain x 16. The gain's code is the IMX355's
 * 1024 - 1024 / gain, up to 16 times, and the IMX906's 16384 - 16384 / gain, up to 64 (its com.qti.sensor.imx906.so) */
static uint32_t light = 5200 * 16 * 4;

static unsigned
expose(uint8_t address)
{
	uint32_t lines = MIN(light / 16, sensor->lines_most), gain, code;
	unsigned failed = 0;

	lines = MAX(lines, 8u);
	gain = MIN(MAX(light / lines, 16u), sensor->gain_most); /* 16: once */
	code = sensor->gain_scale - sensor->gain_scale * 16 / gain;
	failed += !write8(address, 0x0104, 1);
	failed += !write8(address, 0x0202, (uint8_t)(lines >> 8));
	failed += !write8(address, 0x0203, (uint8_t)lines);
	failed += !write8(address, 0x0204, (uint8_t)(code >> 8));
	failed += !write8(address, 0x0205, (uint8_t)code);
	failed += !write8(address, 0x0104, 0);
	return failed;
}

/* the mean of every 97th byte of the frame that is a pixel's 8 high bits, less the black level (16) */
static uint32_t
brightness(void)
{
	const uint8_t *f = (const uint8_t *)frame;
	uint64_t sum = 0;
	uint32_t count = 0, mean;

	flush_dcache64((addr64_t)frame, FRAME_BYTES, FALSE);
	for (uint32_t y = 0; y < FRAME_H; y += 7) {
		for (uint32_t x = 0; x < FRAME_W; x += 11) {
			sum += f[y * FRAME_STRIDE + x / 4 * 5 + x % 4];
			count++;
		}
	}
	mean = (uint32_t)(sum / count);
	return mean > 16 ? mean - 16 : 0;
}

/* the middle of the frame as the sensor gave it, 10 bits, one colour at a time: least, most, mean and spread (x 100). A sensor that looks into
 * the dark has some spread at a high gain; one whose pixels are not read has none */
static void
raw_noise(const char *name)
{
	const uint8_t *f = (const uint8_t *)frame;

	for (unsigned c = 0; c < 4; c++) {
		uint32_t least = 1023, most = 0, count = 0;
		uint64_t sum = 0, squares = 0, mean, spread, root = 0;

		for (uint32_t y = FRAME_H / 2 - 200 + (c >> 1); y < FRAME_H / 2 + 200; y += 2) {
			for (uint32_t x = FRAME_W / 2 - 200 + (c & 1); x < FRAME_W / 2 + 200; x += 2) {
				const uint8_t *at = f + y * FRAME_STRIDE + x / 4 * 5;
				uint32_t v = (uint32_t)at[x % 4] << 2 | (at[4] >> (x % 4 * 2) & 3);

				least = MIN(least, v);
				most = MAX(most, v);
				sum += v;
				squares += (uint64_t)v * v;
				count++;
			}
		}
		mean = sum * 100 / count;
		spread = squares * 10000 / count - mean * mean;
		while ((root + 1) * (root + 1) <= spread) {
			root++;
		}
		say("%s: colour %u: least %u, most %u, mean %llu.%02llu, spread %llu.%02llu\n", name, c, least, most, mean / 100, mean % 100,
		    root / 100, root % 100);
	}
}

static void
shoot(uint8_t address, const char *name, bool bars, bool big)
{
	unsigned failed = 0;
	uint32_t mean = 0;

	memset((void *)frame, FRAME_FILL, FRAME_BYTES);
	flush_dcache64((addr64_t)frame, FRAME_BYTES, FALSE);
	target_frames();
	receiver_on(0);
	failed += !write8(address, 0x0600, 0);
	failed += !write8(address, 0x0601, bars ? 2 : 0);       /* the sensor's test pattern: colour bars */
	if (sensor->id == the_ultra_wide.id) {                        /* (the main one's table has its own 9410, 30 a second) */
		failed += !write8(address, 0x0340, 0x14);       /* 5224 lines a frame */
		failed += !write8(address, 0x0341, 0x68);
	}
	failed += expose(address);
	failed += !write8(address, 0x0100, 1);
	ms(300);
	for (unsigned i = 0; !bars && i < 8; i++) {             /* towards a mean of 40 of 239 */
		mean = brightness();
		if (mean >= 30 && mean <= 55) {
			break;
		}
		light = (uint32_t)MIN(MAX((uint64_t)light * 40 / MAX(mean, 3u), 16u * 8), (uint64_t)sensor->lines_most * sensor->gain_most);
		failed += expose(address);
		ms(150);
	}
	say("%s: refused %u; packets %u, CRC errors %u; overflow %#x; bank fault %#x; mean %u at light %u\n", name, failed,
	    rd(lite + CSID_RX_PACKETS), rd(lite + CSID_RX_CRC), rd(lite + IFE_OVERFLOW), rd(context + 0x58), mean, light / 16);
	say("%s: receiver %#x, packets %#x (type and words %#x), path %#x, measured %#x %#x\n", name, rd(lite + CSID_RX_STATUS),
	    rd(lite + CSID_RX_PACKETS), rd(lite + CSID_RX_LONG), rd(lite + CSID_RDI0_STATUS), rd(lite + CSID_RDI0_MEASURE),
	    rd(lite + CSID_RDI0_MEASURE + 4));
	(void)write8(address, 0x0100, 0);
	ms(100);
	receiver_off();
	picture(name);
	raw_noise(name);
	uint32_t larger = 1;

	PE_parse_boot_argn("cam65_big", &larger, sizeof(larger));
	if (big && larger != 0) {
		big_picture();
	}
}

static unsigned
tables(uint8_t address)
{
	unsigned refused = 0;

	if (sensor->id == the_main.id) {
		for (unsigned i = 0; i < sizeof(imx906_start) / sizeof(imx906_start[0]); i++) {
			refused += !write8(address, imx906_start[i].reg, imx906_start[i].value);
		}
		for (unsigned i = 0; i < sizeof(imx906_2048x1536) / sizeof(imx906_2048x1536[0]); i++) {
			refused += !write8(address, imx906_2048x1536[i].reg, imx906_2048x1536[i].value);
		}
	} else if (sensor->id == the_front.id) {
		for (unsigned i = 0; i < sizeof(imx480_start) / sizeof(imx480_start[0]); i++) {
			refused += !write8(address, imx480_start[i].reg, imx480_start[i].value);
		}
		for (unsigned i = 0; i < sizeof(imx480_2304x1728) / sizeof(imx480_2304x1728[0]); i++) {
			refused += !write8(address, imx480_2304x1728[i].reg, imx480_2304x1728[i].value);
		}
	} else {
		for (unsigned i = 0; i < sizeof(imx355_1632x1224) / sizeof(imx355_1632x1224[0]); i++) {
			refused += !write8(address, imx355_1632x1224[i].reg, imx355_1632x1224[i].value);
		}
	}
	return refused;
}

static void
frames(uint8_t address)
{
	unsigned refused = 0;

	lite = ml_io_map(LITE_PHYS, 0x2800);
	phy = ml_io_map(PHY_PHYS(sensor->phy), 0x2000);
	if (!memory_on()) {
		memory_off();
		return;
	}
	bus_vote(true);
	if (clocks() && network_on() && (sensor->trios ? phy_on_trios(false) : phy_on())) {
		refused = tables(address);
		say("the sensor's table: %u registers refused\n", refused);
		uint32_t shots = 1, pause = 3;

		PE_parse_boot_argn("cam65_shots", &shots, sizeof(shots));
		PE_parse_boot_argn("cam65_pause", &pause, sizeof(pause));
		shoot(address, "bars", true, false);
		for (uint32_t n = 1; n <= MIN(shots, 9u); n++) {
			char name[] = "view0";

			memcpy(name, sensor->id == the_main.id ? "main" : sensor->id == the_front.id ? "face" : "view", 4);

			name[4] = (char)('0' + n);
			shoot(address, name, false, n == shots);
			ms(n < shots ? MIN(pause, 60u) * 1000 : 0);
		}
		wr(phy + 0x1000, 0x01);                         /* the line receiver held in reset */
	}
	bus_vote(false);
	memory_off();
}

/* ---- /dev/hakios-camera ---- */

#define GAIN_UNITY              0x100u
#define GAIN_MOST               (sensor->gain_most * 16u)
#define SENSOR_BACK             1u              /* what Darwin knows them by */
#define SENSOR_FRONT            2u
#define SENSOR_ULTRA            3u
static uint32_t number = SENSOR_BACK, number_asked = SENSOR_BACK;       /* the one that streams, and the one that is to (cam_lock) */
static bool ultra_alone;

enum { FREE, WRITING, READY, HELD };
static LCK_GRP_DECLARE(cam_group, "hakios-cam65");
static LCK_MTX_DECLARE(cam_lock, &cam_group);
static bool wanted, fault;
static int state[FRAMES], newest = -1;
static uint32_t readers[FRAMES];
static uint64_t sequence;
static struct hakios_camera_frame meta[FRAMES];
static struct { bool pending; uint32_t lines, gain, frame_lines; } asked;
static struct { int pid; uint64_t seen; } who[4];

/*
 * The main camera's focus motor: one byte registers; 0x02 its mode, 0x03 and 0x04 the position, 10 bits, 0 the lens at rest (further than the
 * furthest), its file's nearest 626. HAKIOS_CAMERA_FOCUS's 0 to 1023 is the position as it is: camera_device.c searches from 16 to 768. The lens
 * is walked, not thrown: it would knock. Everything on the camera's own thread, which has the wires.
 */
#define LENS                    0x0cu
#define LENS_BEGIN              120u
#define LENS_STEP               40u
static uint32_t lens_at = HAKIOS_CAMERA_NO_FOCUS;       /* no motor, or it does not answer */
static struct { bool pending; uint32_t to; } lens_asked;        /* (cam_lock) */
static struct { bool pending; uint32_t from, to, step; } sweep_asked;   /* (cam_lock) */
#define SWEEP_LEAST             16u             /* off the stop at 0, and not beyond what its module file uses (camera_device.c AF_NEAR, AF_FAR) */
#define SWEEP_MOST              768u

static bool
lens_write(uint8_t reg, const uint8_t *data, unsigned count)
{
	bool ok;

	i2c_start();
	ok = i2c_write((uint8_t)(LENS << 1)) && i2c_write(reg);
	for (unsigned i = 0; ok && i < count; i++) {
		ok = i2c_write(data[i]);
	}
	i2c_stop();
	return ok;
}

static bool
lens_to(uint32_t position)
{
	const uint8_t data[2] = { (uint8_t)(position >> 8 & 3), (uint8_t)position };

	return lens_write(0x03, data, 2);
}

static void
lens_walk(uint32_t from, uint32_t to)
{
	while (from != to) {
		from = from < to ? MIN(from + LENS_STEP, to) : from - MIN(from - to, LENS_STEP);
		if (!lens_to(from)) {
			lens_at = HAKIOS_CAMERA_NO_FOCUS;
			return;
		}
		ms(3);
	}
}

static void
lens_start(void)
{
	static const uint8_t wake[][2] = { { 0x02, 0x01 }, { 0x02, 0x00 }, { 0x02, 0x02 }, { 0x06, 0x40 }, { 0x07, 0x08 }, { 0x08, 0x01 } };
	uint32_t on = 1;

	lens_at = HAKIOS_CAMERA_NO_FOCUS;
	PE_parse_boot_argn("cam65_lens", &on, sizeof(on));
	if (sensor->id != the_main.id || on == 0) {
		return;
	}
	for (unsigned i = 0; i < sizeof(wake) / sizeof(wake[0]); i++) {
		if (!lens_write(wake[i][0], &wake[i][1], 1)) {
			say("ios: the focus motor does not take %#x = %#x: no focus\n", wake[i][0], wake[i][1]);
			return;
		}
		delay_for_interval(200, NSEC_PER_USEC);
	}
	lens_at = LENS_BEGIN;
	lens_walk(0, LENS_BEGIN);
	say("ios: the focus motor %s\n", lens_at == LENS_BEGIN ? "is awake" : "DOES NOT MOVE");
}

static void
lens_stop(void)
{
	const uint8_t asleep = 0x01;

	if (lens_at != HAKIOS_CAMERA_NO_FOCUS) {
		lens_walk(lens_at, 0);
		(void)lens_write(0x02, &asleep, 1);
		lens_at = HAKIOS_CAMERA_NO_FOCUS;
	}
}

static bool power_on(uint8_t *address);
static void power_off(void);

static void
sensor_light(uint8_t address, uint32_t lines, uint32_t gain, uint32_t frame_lines)
{
	uint32_t code = sensor->gain_scale - sensor->gain_scale * GAIN_UNITY / MIN(MAX(gain, GAIN_UNITY), GAIN_MOST);
	const uint16_t values[] = { (uint16_t)frame_lines, (uint16_t)lines, (uint16_t)code };
	static const uint16_t regs[] = { 0x0340, 0x0202, 0x0204 };

	(void)write8(address, 0x0104, 1);
	for (unsigned i = 0; i < 3; i++) {
		(void)write8(address, regs[i], (uint8_t)(values[i] >> 8));
		(void)write8(address, regs[i] + 1, (uint8_t)values[i]);
	}
	(void)write8(address, 0x0104, 0);
}

/* (cam65_full=0: none, 1: 12 million pixels only) */
static uint32_t
full_can(void)
{
	static uint32_t may = ~0u;

	if (may == ~0u) {
		may = 3;
		PE_parse_boot_argn("cam65_full", &may, sizeof(may));
	}
	return sensor->id != the_main.id ? 0 : (may & 1 ? HAKIOS_CAMERA_CAN_FULL : 0) | (may & 2 ? HAKIOS_CAMERA_CAN_MOST : 0);
}

static void
writer_to(uint32_t n)
{
	wr(lite + WM(0x04), (uint32_t)((target.iova + (uint64_t)n * target.size) >> 8));
	wr(lite + CSID_RUP_AUP, 0x100010);
}

/*
 * A photograph of more pixels than the moving picture has (HAKIOS_CAMERA_FULL): the sensor stopped, the registers changed that are other ones in its
 * list of 4096 x 3072 or 8192 x 6144, one frame taken into memory of its own, and all of it back. The link is the same but for the last, which has a
 * faster one: the line receiver is set up anew for it, and again after. The exposure is the moving picture's in time and gain.
 */
#define FULL_IOVA               0xc0000000ull   /* the bank's last gigabyte (the video chip has the two before it) */
#define FULL_DROPPED            (1u << 19 | 1u << 18 | 1u << 2 | 1u << 1)       /* the path's: its buffer full, a frame dropped */
#define FULL_SLOTS              64u             /* of 2 MB: two frames of every pixel */
struct reg { uint16_t reg; uint8_t value; };
#define LIST(l)                 (const struct reg *)(const void *)(l), sizeof(l) / sizeof((l)[0])
static const struct full {
	uint32_t width, height, line_ns, frame_lines;
	const struct reg *list;
	uint32_t count;
	bool fast;                              /* over the faster link */
} fulls[] = { { 4096, 3072, 4430, 9410, LIST(imx906_4096x3072), false }, { 8192, 6144, 5228, 6400, LIST(imx906_8192x6144), true } };

enum { FULL_NONE, FULL_ASKED, FULL_READY, FULL_FAILED };
static struct {
	uint32_t ns, gain;                      /* (cam_lock) the exposure asked for (0: the moving picture's) */
	int state, which, at;                   /* (cam_lock) which of fulls[]; in which of its two buffers it is */
	bool read;                              /* it is being copied: its memory stays */
	vm_offset_t va, l3, l2;
	uint32_t bytes;
	struct hakios_camera_frame head;
} full;

static bool
full_memory(uint32_t bytes)
{
	uint64_t *l3, *l2;
	uint32_t b;

	if (full.va != 0 && full.bytes >= bytes) {
		return true;
	}
	if (full.va != 0) {
		(void)hakios_touch_smmu_gigabyte(3, 0, &b);
		kmem_free(kernel_map, full.va, full.bytes);
		full.va = 0;
	}
	if (full.l3 == 0 && (kmem_alloc(kernel_map, &full.l3, FULL_SLOTS * 0x1000, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS ||
	    kmem_alloc(kernel_map, &full.l2, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS)) {
		return false;
	}
	if (bytes > FULL_SLOTS << 21 ||
	    kmem_alloc(kernel_map, &full.va, bytes, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		full.va = 0;
		return false;
	}
	full.bytes = bytes;
	flush_dcache64((addr64_t)full.va, bytes, FALSE);
	l3 = (uint64_t *)full.l3;
	l2 = (uint64_t *)full.l2;
	for (uint32_t off = 0; off < FULL_SLOTS << 21; off += 0x1000) {
		l3[off >> 12] = off < bytes ? kvtophys(full.va + off) | 3 | 1u << 6 | 3u << 8 | 1u << 10 : 0;
	}
	for (uint32_t i = 0; i < FULL_SLOTS; i++) {
		l2[i] = kvtophys(full.l3 + i * 0x1000) | 3;
	}
	flush_dcache64((addr64_t)full.l3, FULL_SLOTS * 0x1000, FALSE);
	flush_dcache64((addr64_t)full.l2, PAGE_SIZE, FALSE);
	return hakios_touch_smmu_gigabyte(3, kvtophys(full.l2), &b);
}

/* (the camera is off: nothing writes there any more) */
static void
full_memory_off(void)
{
	uint32_t b;

	lck_mtx_lock(&cam_lock);
	while (full.read) {
		(void)msleep(&full, &cam_lock, PZERO, "hakful", NULL);
	}
	full.state = FULL_NONE;
	wakeup(&full);
	lck_mtx_unlock(&cam_lock);
	if (full.va != 0) {
		(void)hakios_touch_smmu_gigabyte(3, 0, &b);
		kmem_free(kernel_map, full.va, full.bytes);
		full.va = 0;
	}
}

/* from one list to another: what they have in common stays */
static unsigned
registers(uint8_t address, const struct reg *to, uint32_t to_count, const struct reg *from, uint32_t from_count)
{
	unsigned written = 0;

	for (uint32_t i = 0; i < to_count; i++) {
		bool same = false;

		for (uint32_t k = 0; k < from_count && !same; k++) {
			same = from[k].reg == to[i].reg && from[k].value == to[i].value;
		}
		if (!same) {
			written += write8(address, to[i].reg, to[i].value) ? 1 : 0x10000;
		}
	}
	return written;
}

/* (cam65_try=1, a test: every second photograph is written by frames, not by lines; and all is told of each) */
static uint32_t full_try;

static void
full_told(void)
{
	say("ios: the receiver %#x, long packets %#x %#x, unmapped %#x %#x, short %#x %#x; path %#x, measured %#x %#x %#x\n", rd(lite + CSID_RX_STATUS),
	    rd(lite + CSID_RX_LONG), rd(lite + CSID_RX_LONG + 4), rd(lite + CSID_RX_UNMAPPED), rd(lite + CSID_RX_UNMAPPED + 4), rd(lite + 0x218), rd(lite + 0x21c),
	    rd(lite + CSID_RDI0_STATUS), rd(lite + CSID_RDI0_MEASURE), rd(lite + CSID_RDI0_MEASURE + 4), rd(lite + CSID_RDI0_MEASURE + 8));
	say("ios: the writer: violation %#x, size %#x, interrupts %#x, set to %#x %#x %#x %#x, at %#x %#x %#x %#x, state %#x %#x; bank fault %#x\n",
	    rd(lite + IFE_VIOLATION), rd(lite + IFE_SIZE_VIOLATION), rd(lite + 0x1228), rd(lite + WM(0x00)), rd(lite + WM(0x04)), rd(lite + WM(0x0c)),
	    rd(lite + WM(0x14)), rd(lite + WM(0x78)), rd(lite + WM(0x7c)), rd(lite + WM(0x80)), rd(lite + WM(0x84)), rd(lite + WM(0x8c)), rd(lite + WM(0x90)),
	    rd(context + 0x58));
}

static void
full_take(uint8_t address, uint32_t lines, uint32_t gain)
{
	const struct full *w = &fulls[full.which];
	uint32_t tries = 0, path = 0;
	const uint32_t stride = w->width * 5 / 4, size = (stride * w->height + 0x1fffffu) & ~0x1fffffu;
	uint32_t full_lines, frame_lines;
	uint32_t skip = 0, bars = 0, there = 0, back = 0, overflow = 0, at = 0;
	uint64_t began = mach_absolute_time(), end, ns;
	int current = -1, taken = -1;

	PE_parse_boot_argn("cam65_skip", &skip, sizeof(skip));         /* (cam65_skip=N: not the first frame but the one N later) */
	PE_parse_boot_argn("cam65_try", &tries, sizeof(tries));
	full_lines = (uint32_t)((uint64_t)lines * sensor->line_ns / w->line_ns);
	if (full.ns != 0 && full.gain != 0) {
		full_lines = MIN(MAX(full.ns / w->line_ns, 8u), full_lines);    /* (never longer than the moving picture's) */
		gain = MIN(MAX(full.gain, GAIN_UNITY), GAIN_MOST);
	}
	frame_lines = MAX(w->frame_lines, full_lines + sensor->margin);
	(void)write8(address, 0x0100, 0);
	ms(5);
	receiver_off();
	if (full_memory(2 * size)) {
		if (w->fast) {
			(void)phy_on_trios(true);
		}
		there = registers(address, w->list, w->count, LIST(imx906_2048x1536));
		target.width = w->width;
		target.height = w->height;
		target.stride = stride;
		target.size = size;
		target.iova = FULL_IOVA;
		receiver_on(0);
		if (tries != 0 && full_try++ % 2 != 0) {
			/* (by frames: what comes is written one after another, whatever its lines -- to see what a wrong list gives) */
			wr(lite + WM(0x0c), 0xffff);
			wr(lite + WM(0x14), 0xffff);
			wr(lite + WM(0x00), 1u << 16 | 1u);
		}
		sensor_light(address, full_lines, gain, frame_lines);
		if (PE_parse_boot_argn("cam65_bars", &bars, sizeof(bars)) && bars != 0) {
			(void)write8(address, 0x0601, 2);       /* (cam65_bars=1, a test: the sensor's own colour bars) */
		}
		(void)write8(address, 0x0100, 1);
		ms(10);
		writer_to(1);
		clock_interval_to_deadline((uint32_t)((uint64_t)frame_lines * w->line_ns / 1000000) * (skip + 3) + 200, NSEC_PER_MSEC, &end);
		while (taken < 0 && mach_absolute_time() < end) {
			int n;

			at = rd(lite + WM(0x78));
			n = at == (uint32_t)(FULL_IOVA >> 8) ? 0 : at == (uint32_t)((FULL_IOVA + size) >> 8) ? 1 : -1;
			overflow |= rd(lite + IFE_OVERFLOW);
			path |= rd(lite + CSID_RDI0_STATUS);
			if (n >= 0 && n != current) {
				if (current >= 0 && skip-- == 0) {
					taken = current;        /* (the next has begun: this one is whole) */
				} else if (current >= 0) {
					writer_to((uint32_t)current);
				}
				current = n;
			}
			ms(1);
		}
		/* (lines left out where memory did not keep up: not a picture) */
		overflow |= path & FULL_DROPPED | (rd(lite + IFE_SIZE_VIOLATION) & 1) << 31;
		if (taken < 0 || overflow != 0 || tries != 0) {
			full_told();
		}
		(void)write8(address, 0x0100, 0);
		ms(5);
		receiver_off();
		back = registers(address, LIST(imx906_2048x1536), w->list, w->count);
		if (w->fast) {
			(void)phy_on_trios(false);
		}
		if (bars != 0) {
			(void)write8(address, 0x0601, 0);
		}
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
	say("ios: a frame of %u x %u: %s, in %llu ms; %u and %u registers, overflow %#x, writer %#x, packets %u, CRC errors %u; %u lines, gain %u\n", w->width, w->height,
	    taken >= 0 && overflow == 0 ? "taken" : "NOT TAKEN", ns / 1000000, there, back, overflow, at, rd(lite + CSID_RX_PACKETS), rd(lite + CSID_RX_CRC),
	    full_lines, gain);
	lck_mtx_lock(&cam_lock);
	full.at = taken;
	full.state = taken >= 0 && overflow == 0 ? FULL_READY : FULL_FAILED;
	if (full.state == FULL_READY) {
		struct hakios_camera_frame *m = &full.head;

		*m = meta[newest >= 0 ? newest : 0];
		memcpy(m->magic, HAKIOS_CAMERA_MAGIC, sizeof(m->magic));
		m->header_bytes = sizeof(*m);
		m->width = w->width;
		m->height = w->height;
		m->stride = stride;
		m->format = 1;
		m->black = 64;
		m->sequence = sequence;
		m->time = mach_absolute_time();
		m->exposure_lines = full_lines;
		m->line_ns = w->line_ns;
		m->gain = gain;
		m->gain_unity = GAIN_UNITY;
		m->gain_max = GAIN_MOST;
		m->frame_lines = frame_lines;
		m->sensor = number;
		m->sweep = 0;
	}
	wakeup(&full);
	lck_mtx_unlock(&cam_lock);
}

/* the frames, while the device is open: the writer has one frame, the next one is given to it as soon as it begins */
static void
stream_frames(uint8_t address)
{
	uint32_t lines = sensor->lines_most, gain = 4 * GAIN_UNITY, frame_lines = sensor->frame_lines, frames_seen = 0, overflows = 0;
	uint64_t began = mach_absolute_time(), last = began, limit;
	int current = -1;
	struct lens_sweep sweep = { 0 };        /* (lens_sweep.h) */
	uint32_t sweep_lines = 0, sweep_gain = 0;

	nanoseconds_to_absolutetime(NSEC_PER_SEC, &limit);
	lck_mtx_lock(&cam_lock);
	for (uint32_t i = 0; i < FRAMES; i++) {
		state[i] = i < 2 ? WRITING : FREE;
		readers[i] = 0;
	}
	newest = -1;
	lck_mtx_unlock(&cam_lock);
	target_frames();
	receiver_on(0);
	sensor_light(address, lines, gain, frame_lines);
	(void)write8(address, 0x0100, 1);
	ms(10);
	writer_to(1);
	while (wanted && number_asked == number) {
		uint32_t at = rd(lite + WM(0x78));
		uint64_t now = mach_absolute_time();
		int n = -1;

		/* the lens at once: moved early in a frame, the next one is taken with it at rest (camera_device.c measures that one) */
		if (lens_asked.pending) {
			uint32_t to;

			lck_mtx_lock(&cam_lock);
			lens_asked.pending = false;
			sweep_asked.pending = false;
			to = lens_asked.to;
			lck_mtx_unlock(&cam_lock);
			sweep.over = sweep.on;
			if (lens_at != HAKIOS_CAMERA_NO_FOCUS) {
				uint32_t from = lens_at;

				lens_at = to;
				lens_walk(from, to);
			}
		}

		if (sweep_asked.pending) {
			uint32_t from, to, step, at_least;

			lck_mtx_lock(&cam_lock);
			sweep_asked.pending = false;
			from = MIN(MAX(sweep_asked.from, SWEEP_LEAST), SWEEP_MOST);
			to = MIN(MAX(sweep_asked.to, SWEEP_LEAST), SWEEP_MOST);
			step = MIN(MAX(sweep_asked.step, 16u), 128u);
			lck_mtx_unlock(&cam_lock);
			if (lens_at != HAKIOS_CAMERA_NO_FOCUS) {
				uint32_t was = lens_at;

				/* half as long a frame, and what is lost of the exposure made up by the gain, as far as it goes */
				at_least = sensor->frame_lines / 2;
				sweep_lines = MIN(lines, at_least - sensor->margin);
				sweep_gain = (uint32_t)MIN((uint64_t)gain * lines / sweep_lines, GAIN_MOST);
				sensor_light(address, sweep_lines, sweep_gain, at_least);
				lens_at = from;
				lens_walk(was, from);
				lens_sweep_start(&sweep, from, to, step);
			}
		}
		if (sweep.over) {
			sweep.on = sweep.over = false;
			sensor_light(address, lines, gain, frame_lines);
		}

		if (full.state == FULL_ASKED && !sweep.on) {
			int first = -1, second = -1;

			full_take(address, lines, gain);
			lck_mtx_lock(&cam_lock);
			for (uint32_t i = 0; i < FRAMES; i++) {
				if (state[i] != HELD) {
					state[i] = first < 0 || second < 0 ? WRITING : FREE;
					second = first >= 0 && second < 0 ? (int)i : second;
					first = first < 0 ? (int)i : first;
				}
			}
			newest = -1;
			lck_mtx_unlock(&cam_lock);
			target_frames();
			receiver_on((uint32_t)MAX(first, 0));
			sensor_light(address, lines, gain, frame_lines);
			(void)write8(address, 0x0100, 1);
			ms(10);
			writer_to((uint32_t)MAX(second, 0));
			current = -1;
			last = mach_absolute_time();
			continue;
		}

		if (rd(lite + IFE_OVERFLOW) != 0) {
			overflows++;
			wr(lite + 0x1260, 1);
		}
		for (uint32_t i = 0; i < FRAMES; i++) {
			n = at == (uint32_t)((FRAME_IOVA + (uint64_t)i * FRAME_SIZE) >> 8) ? (int)i : n;
		}
		if (n >= 0 && n != current) {
			int next = -1;

			lck_mtx_lock(&cam_lock);
			if (current >= 0) {
				struct hakios_camera_frame *m = &meta[current];

				if (newest >= 0 && state[newest] == READY) {
					state[newest] = FREE;
				}
				bzero(m, sizeof(*m));
				memcpy(m->magic, HAKIOS_CAMERA_MAGIC, sizeof(m->magic));
				m->header_bytes = sizeof(*m);
				m->width = FRAME_W;
				m->height = FRAME_H;
				m->stride = FRAME_STRIDE;
				m->format = 1;
				m->bayer = sensor->id == the_front.id ? 3 : 0;  /* BGGR: its start-up list turns the picture half round */
				m->black = 64;
				m->sequence = ++sequence;
				m->time = now;
				m->exposure_lines = sweep.on ? sweep_lines : lines;
				m->line_ns = sensor->line_ns;
				m->gain = sweep.on ? sweep_gain : gain;
				m->gain_unity = GAIN_UNITY;
				m->gain_max = GAIN_MOST;
				m->frame_lines = sweep.on ? sensor->frame_lines / 2 : frame_lines;
				m->frame_lines_min = sensor->frame_lines;
				m->frame_lines_max = 2 * sensor->frame_lines;
				m->margin = sensor->margin;
				m->sensor = number;
				m->upside_down = sensor->id == the_front.id;     /* (as the owner saw it: camera_isp.c turns it half round) */
				m->focus = sweep.on ? sweep.seen : lens_at;
				m->can = (lens_at != HAKIOS_CAMERA_NO_FOCUS ? HAKIOS_CAMERA_CAN_SWEEP : 0) | full_can();
				m->sweep = (uint8_t)lens_sweep_says(&sweep);
				strlcpy(m->chip, sensor->chip, sizeof(m->chip));
				m->darwin_back = SENSOR_BACK;
				m->darwin_front = ultra_alone ? HAKIOS_CAMERA_NONE : SENSOR_FRONT;
				state[current] = READY;
				newest = current;
				frames_seen++;
			}
			for (uint32_t i = 0; i < FRAMES && next < 0; i++) {
				next = state[i] == FREE ? (int)i : -1;
			}
			if (next < 0) {                         /* every other one is being read: this one again, and no new frame */
				next = current >= 0 ? current : n;
				newest = newest == next ? -1 : newest;
			}
			state[next] = WRITING;
			wakeup(&sequence);
			lck_mtx_unlock(&cam_lock);
			writer_to((uint32_t)next);
			current = n;
			last = now;
			if (lens_sweep_next(&sweep) && lens_at != HAKIOS_CAMERA_NO_FOCUS) {
				uint32_t was = lens_at;

				lens_at = sweep.at;             /* (early in the frame that begins now) */
				lens_walk(was, lens_at);
			}
			sweep.over |= sweep.on && lens_at == HAKIOS_CAMERA_NO_FOCUS;
			if (asked.pending && !sweep.on) {
				lck_mtx_lock(&cam_lock);
				asked.pending = false;
				frame_lines = MIN(MAX(MAX(asked.frame_lines, sensor->frame_lines), asked.lines + sensor->margin), 2 * sensor->frame_lines);
				lines = MIN(MAX(asked.lines, 8u), frame_lines - sensor->margin);
				gain = MIN(MAX(asked.gain, GAIN_UNITY), GAIN_MOST);
				lck_mtx_unlock(&cam_lock);
				sensor_light(address, lines, gain, frame_lines);
			}
		} else if (now - last > 2 * limit) {
			say("ios: no frame for 2 s after %u: packets %u, rdi0 %#x, writer at %#x: a fault\n", frames_seen, rd(lite + CSID_RX_PACKETS),
			    rd(lite + CSID_RDI0_STATUS), at);
			lck_mtx_lock(&cam_lock);
			fault = true;
			wakeup(&sequence);
			lck_mtx_unlock(&cam_lock);
			break;
		}
		ms(sweep.on ? 1 : 3);
	}
	(void)write8(address, 0x0100, 0);
	ms(60);
	receiver_off();
	absolutetime_to_nanoseconds(mach_absolute_time() - began, &limit);
	say("ios: %s: %u frames in %llu ms, %u overflows\n", sensor->chip, frames_seen, limit / 1000000, overflows);
}

static void
device_thread(__unused void *arg, __unused wait_result_t w)
{
	for (;;) {
		uint8_t address = 0;

		lck_mtx_lock(&cam_lock);
		while (!wanted || fault) {
			(void)msleep(&wanted, &cam_lock, PZERO, "hakcam", NULL);
		}
		number = number_asked;
		sensor = number == SENSOR_ULTRA || ultra_alone ? &the_ultra_wide : number == SENSOR_FRONT ? &the_front : &the_main;
		asked.pending = false;                          /* (the other one's exposure, and lens) */
		lens_asked.pending = false;
		sweep_asked.pending = false;
		newest = -1;
		lck_mtx_unlock(&cam_lock);
		if (power_on(&address)) {
			stream_frames(address);
		} else {
			say("ios: the camera does not come up\n");
			fault = true;
			wakeup(&sequence);
		}
		power_off();
		full_memory_off();
		lck_mtx_lock(&cam_lock);
		newest = -1;
		lck_mtx_unlock(&cam_lock);
	}
}

static int
cam_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	lck_mtx_lock(&cam_lock);
	if (!wanted) {
		wanted = true;
		fault = false;
		number_asked = SENSOR_BACK;
		wakeup(&wanted);
		say("ios: opened\n");
	}
	lck_mtx_unlock(&cam_lock);
	return 0;
}

static int
cam_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	lck_mtx_lock(&cam_lock);
	wanted = false;
	bzero(who, sizeof(who));
	wakeup(&sequence);
	lck_mtx_unlock(&cam_lock);
	say("ios: closed\n");
	return 0;
}

static uint64_t *
seen_by(int pid)
{
	unsigned at = 0;

	for (unsigned i = 0; i < 4; i++) {
		if (who[i].pid == pid) {
			return &who[i].seen;
		}
		at = who[i].seen < who[at].seen ? i : at;
	}
	who[at].pid = pid;
	who[at].seen = 0;
	return &who[at].seen;
}

/* the frame of more pixels, once it is there: read once */
static int
full_read(struct uio *uio)
{
	struct timespec most = { 3, 0 };
	size_t bytes;
	int error;

	lck_mtx_lock(&cam_lock);
	while (full.state == FULL_ASKED && !fault && wanted) {
		if (msleep(&full, &cam_lock, PCATCH, "hakful", &most) != 0) {
			break;
		}
	}
	bytes = (size_t)full.head.stride * full.head.height;
	if (full.state != FULL_READY || full.read || (size_t)uio_resid(uio) < sizeof(full.head) + bytes) {
		full.state = full.state == FULL_READY ? FULL_READY : FULL_NONE;
		lck_mtx_unlock(&cam_lock);
		return ENODATA;
	}
	full.read = true;
	lck_mtx_unlock(&cam_lock);
	error = uiomove((caddr_t)&full.head, sizeof(full.head), uio);
	if (error == 0) {
		const vm_offset_t from = full.va + (uint32_t)full.at * (full.bytes / 2);

		flush_dcache64((addr64_t)from, (unsigned)bytes, FALSE);
		error = uiomove((caddr_t)from, (int)bytes, uio);
	}
	lck_mtx_lock(&cam_lock);
	full.read = false;
	full.state = FULL_NONE;
	wakeup(&full);
	lck_mtx_unlock(&cam_lock);
	return error;
}

static int
cam_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	bool header_only = (size_t)uio_resid(uio) <= sizeof(struct hakios_camera_frame);
	struct hakios_camera_frame head;
	struct timespec second = { 1, 0 };
	int n, error, pid = proc_selfpid();
	size_t bytes;

	if (uio_offset(uio) == HAKIOS_CAMERA_FULL_AT) {
		return full_read(uio);
	}
	lck_mtx_lock(&cam_lock);
	while (!fault && (newest < 0 || (!header_only && sequence == *seen_by(pid)))) {
		if (msleep(&sequence, &cam_lock, PCATCH, "hakcam", &second) != 0) {
			break;
		}
	}
	if (fault || newest < 0 || (!header_only && sequence == *seen_by(pid))) {
		error = fault ? EIO : EAGAIN;
		lck_mtx_unlock(&cam_lock);
		return error;
	}
	n = newest;
	head = meta[n];
	if (!header_only) {
		readers[n]++;
		state[n] = HELD;
		*seen_by(pid) = sequence;
	}
	lck_mtx_unlock(&cam_lock);
	error = uiomove((caddr_t)&head, (int)MIN((size_t)uio_resid(uio), sizeof(head)), uio);
	if (header_only) {
		return error;
	}
	bytes = MIN((size_t)uio_resid(uio), (size_t)head.stride * head.height);       /* (the frame's own: the sensor may have changed since) */
	if (error == 0) {
		flush_dcache64((addr64_t)(frame + (uint32_t)n * FRAME_SIZE), head.stride * head.height, FALSE);
		error = uiomove((caddr_t)(frame + (uint32_t)n * FRAME_SIZE), (int)bytes, uio);
	}
	lck_mtx_lock(&cam_lock);
	if (readers[n] > 0 && --readers[n] == 0) {
		state[n] = newest == n ? READY : FREE;
	}
	lck_mtx_unlock(&cam_lock);
	return error;
}

static int
cam_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	struct hakios_camera_command c;
	int error;

	if ((size_t)uio_resid(uio) < sizeof(c)) {
		return EINVAL;
	}
	if ((error = uiomove((caddr_t)&c, sizeof(c), uio)) != 0) {
		return error;
	}
	if (c.command == HAKIOS_CAMERA_SENSOR) {
		if (c.a != SENSOR_BACK && ((c.a != SENSOR_ULTRA && c.a != SENSOR_FRONT) || ultra_alone)) {
			return ENODEV;
		}
		lck_mtx_lock(&cam_lock);
		if (number_asked != c.a) {
			say("ios: sensor %u asked for\n", c.a);
		}
		number_asked = c.a;
		lck_mtx_unlock(&cam_lock);
	}
	if (c.command == HAKIOS_CAMERA_FULL) {
		const uint32_t need = c.a == 1 ? HAKIOS_CAMERA_CAN_FULL : c.a == 2 ? HAKIOS_CAMERA_CAN_MOST : 0;

		if (need == 0 || !(full_can() & need)) {
			return ENODEV;
		}
		lck_mtx_lock(&cam_lock);
		if (full.state == FULL_ASKED || full.read || newest < 0) {
			lck_mtx_unlock(&cam_lock);
			return EBUSY;
		}
		full.which = (int)c.a - 1;
		full.ns = c.b;
		full.gain = c.c;
		full.state = FULL_ASKED;
		lck_mtx_unlock(&cam_lock);
	}
	if (c.command == HAKIOS_CAMERA_FOCUS) {
		lck_mtx_lock(&cam_lock);
		lens_asked.to = MIN(c.a, 1023u);
		lens_asked.pending = true;
		lck_mtx_unlock(&cam_lock);
	}
	if (c.command == HAKIOS_CAMERA_SWEEP) {
		lck_mtx_lock(&cam_lock);
		sweep_asked.from = c.a;
		sweep_asked.to = c.b;
		sweep_asked.step = c.c;
		sweep_asked.pending = true;
		lens_asked.pending = false;
		lck_mtx_unlock(&cam_lock);
	}
	if (c.command == HAKIOS_CAMERA_EXPOSURE) {
		lck_mtx_lock(&cam_lock);
		asked.lines = c.a;
		asked.gain = c.b;
		asked.frame_lines = c.c;
		asked.pending = true;
		lck_mtx_unlock(&cam_lock);
	}
	uio_setresid(uio, 0);
	return 0;
}

static const struct cdevsw cam_cdevsw = {
	.d_open = cam_open, .d_close = cam_close, .d_read = cam_read, .d_write = cam_write, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_select = eno_select, .d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static void
device_make(void)
{
	int major = cdevsw_add(-1, &cam_cdevsw);
	thread_t thread;

	for (unsigned tries = 0; major >= 0 && tries < 60; tries++) {
		if (devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-camera") != NULL) {
			say("ios: /dev/hakios-camera is there\n");
			if (kernel_thread_start(device_thread, NULL, &thread) == KERN_SUCCESS) {
				thread_deallocate(thread);
			}
			return;
		}
		ms(500);
	}
	say("ios: /dev/hakios-camera NOT MADE (%d)\n", major);
}

static uint32_t wanted_level;

static void
ultra_wide(void)
{
	static const uint8_t addresses[] = { 0x10, 0x1a, 0x36, 0x20 };
	unsigned up = 0;
	uint16_t id = 0;
	uint8_t at = 0;
	bool heard = false, ours;

	if (!rail("mmcx.lvl") || !rail("mxc.lvl")) {
		return;
	}
	ms(1);
	ours = !(rd(camcc + TITAN_TOP_CFG) & (1u << 16));
	if (!titan_top()) {
		say("the camera's power domain does not come on: ended\n");
		return;
	}
	pin_out(RESET, false);
	ms(1);
	while (up < SUPPLIES && supply(up, true)) {
		ms(supplies[up].after_ms);
		up++;
	}
	if (up == SUPPLIES && mclk(true)) {
		ms(1);
		pin_out(RESET, true);
		ms(10);
		line(SDA, true);
		line(SCL, true);
		ms(1);
		say("up: data %u clock %u (both 1: the lines are free)\n", pin_in(SDA), pin_in(SCL));
		for (unsigned i = 0; i < sizeof(addresses) && !heard; i++) {
			heard = read16(addresses[i], 0x0016, &id);
			at = addresses[i];
			say("I2C %#x: %s\n", addresses[i], heard ? "ANSWERS" : "nobody");
		}
		say("chip ID %#x: %s\n", id, id != sensor->id ? heard ? "not the one looked for" : "not read" :
		    sensor->id == the_main.id ? "THE MAIN IMX906 IS HERE" : sensor->id == the_front.id ? "THE FRONT IMX480 IS HERE" : "THE ULTRA-WIDE IMX355 IS HERE");
		if (id == sensor->id && wanted_level >= 3) {
			frames(at);
		}
	}
	(void)mclk(false);
	pin_out(RESET, false);
	ms(1);
	while (up-- > 0) {
		(void)supply(up, false);
		ms(1);
	}
	line(SDA, true);
	line(SCL, true);
	if (ours && wanted_level < 3) {         /* (after frames its clocks run still: not switched off under them yet) */
		wr(camcc + TITAN_TOP_GDSCR, rd(camcc + TITAN_TOP_GDSCR) | 1u);
	}
	say("powered down again\n");
}

/* everything between the wish and the first frame, and the way back; the rails stay where the first use put them */
static bool on_titan, on_memory, on_bus;
static unsigned on_supplies;

static bool
power_on(uint8_t *address)
{
	uint16_t id = 0;
	uint64_t began = mach_absolute_time(), ns;
	unsigned refused = 0;

	lite = lite != 0 ? lite : ml_io_map(LITE_PHYS, 0x2800);
	static vm_offset_t phys[5];

	phys[sensor->phy] = phys[sensor->phy] != 0 ? phys[sensor->phy] : ml_io_map(PHY_PHYS(sensor->phy), 0x2000);
	phy = phys[sensor->phy];
	*address = sensor->id == the_front.id ? 0x10 : 0x1a;
	if (!rail("mmcx.lvl") || !rail("mxc.lvl")) {
		return false;
	}
	ms(1);
	if (!(on_titan = titan_top())) {
		return false;
	}
	pin_out(RESET, false);
	ms(1);
	for (on_supplies = 0; on_supplies < SUPPLIES; on_supplies++) {
		if (!supply(on_supplies, true)) {
			return false;
		}
		ms(supplies[on_supplies].after_ms);
	}
	if (!mclk(true)) {
		return false;
	}
	ms(1);
	pin_out(RESET, true);
	ms(10);
	line(SDA, true);
	line(SCL, true);
	ms(1);
	if (!read16(*address, 0x0016, &id) || id != sensor->id) {
		say("ios: chip ID %#x: not the %s\n", id, sensor->chip);
		return false;
	}
	on_memory = true;
	if (!memory_on()) {
		return false;
	}
	bus_vote(on_bus = true);
	if (!clocks() || !network_on() || !(sensor->trios ? phy_on_trios(false) : phy_on())) {
		return false;
	}
	refused = tables(*address);
	lens_start();
	absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
	say("ios: up after %llu ms, %u registers refused\n", ns / 1000000, refused);
	return refused == 0;
}

/*
 * (2026-12-29 16:19, run app1) The first close, with the clocks, the network and the power domain all switched off as well: the phone died
 * within the second (Qualcomm's dump mode). So the default is what every run before had come through: the sensor, its supplies, the
 * line receiver, the memory and the bus vote off, the domain with its clocks left on (cam65_down=0). cam65_down=N goes N steps further, each
 * told and waited on before it is taken, to find the one that kills: 1 the network's rest, 2 the branches, 3 PLL0, 4 the domain.
 */
static void
power_off(void)
{
	uint32_t down = 0;

	static const uint32_t branches[] = {
		0x150fc, 0x150f8, 0x15100, 0x1304c, 0x13040, 0x13018, 0x13050, 0x13024, 0x13274, 0x13284, 0x13290, 0x13294, 0x132b8, 0x13318,
		0x13314, 0x1322c, 0x13220, 0x132d0,
	};

	lens_stop();
	(void)mclk(false);
	pin_out(RESET, false);
	ms(1);
	while (on_supplies > 0) {
		(void)supply(--on_supplies, false);
		ms(1);
	}
	line(SDA, true);
	line(SCL, true);
	if (on_bus) {
		wr(phy + 0x1000, 0x01);
		/* the network asked to rest, with its processor's clock on as when it woke, before its clocks go */
		PE_parse_boot_argn("cam65_down", &down, sizeof(down));
		if (down >= 1) {
			say("down 1: the network's rest\n");
			ms(400);
		}
		if (down >= 1 && cpas != 0 && branch(0x131bc, "icp") && branch(0x131c8, "icp_ahb")) {
			wr(cpas + 0x5c, 0);
			for (unsigned i = 0; i < 200 && (rd(cpas + 0x60) & 3); i++) {
				delay_for_interval(10, NSEC_PER_USEC);
			}
			say("ios: the network at rest: %#x\n", rd(cpas + 0x60));
			wr(camcc + 0x131bc, rd(camcc + 0x131bc) & ~1u);
			wr(camcc + 0x131c8, rd(camcc + 0x131c8) & ~1u);
		}
		bus_vote(on_bus = false);
	}
	if (on_memory) {
		memory_off();
		on_memory = false;
	}
	if (on_titan && down >= 2) {
		for (unsigned i = 0; i < sizeof(branches) / sizeof(branches[0]); i++) {
			say("down 2: branch %#x\n", branches[i]);
			ms(100);
			wr(camcc + branches[i], rd(camcc + branches[i]) & ~1u);
		}
		if (down < 3) {
			return;
		}
		say("down 3: PLL0\n");
		ms(400);
		wr(camcc, rd(camcc) & ~1u);                     /* PLL0: its outputs off, then itself */
		wr(camcc + 4, 0);
		wr(camcc, rd(camcc) & ~4u);
		if (down < 4) {
			return;
		}
		say("down 4: the domain\n");
		ms(400);
		wr(camcc + TITAN_TOP_GDSCR, rd(camcc + TITAN_TOP_GDSCR) | 1u);
		ms(1);
		on_titan = false;
		say("ios: off: titan_top %#x\n", rd(camcc + TITAN_TOP_CFG));
	}
}

static void
camera_thread(void *level, __unused wait_result_t w)
{
	const struct hakios_board *b = hakios_board();
	uint32_t delay = 45;
	uint32_t main_one = 0;

	if ((uintptr_t)level < 7 && PE_parse_boot_argn("cam65_main", &main_one, sizeof(main_one)) && main_one != 0) {
		sensor = main_one == 3 ? &the_front : &the_main;
	}
	if ((uintptr_t)level >= 7 && PE_parse_boot_argn("cam65_main", &main_one, sizeof(main_one))) {
		ultra_alone = main_one == 0;
	}
	const unsigned pins[] = { SDA, SCL, RESET, MCLK_PIN };

	PE_parse_boot_argn("cam65_delay", &delay, sizeof(delay));
	ms((uintptr_t)level >= 7 ? 500 : MIN(delay, 600) * 1000);
	tlmm = ml_io_map(b->pins.tlmm, 0x100000);
	gcc = ml_io_map(b->clocks.gcc, 0x30000);
	db = ml_io_map_wcomb(b->rpmh.cmd_db, b->rpmh.cmd_db_size);
	rsc = ml_io_map(b->rpmh.rsc, 0x10000);
	for (unsigned i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
		say("gpio%u: %#x, level %u\n", pins[i], rd(tlmm + 0x1000UL * pins[i]), pin_in(pins[i]));
	}
	for (unsigned i = 0; i < SUPPLIES; i++) {
		say("%s = %s at %#x\n", supplies[i].what, supplies[i].name, address_of(supplies[i].name));
	}
	say("GCC camera_ahb %#x\n", rd(gcc + GCC_CAMERA_AHB));
	if ((uintptr_t)level >= 2) {
		wr(gcc + GCC_CAMERA_AHB, rd(gcc + GCC_CAMERA_AHB) | 1);
		camcc = ml_io_map(CAMCC_PHYS, CAMCC_SIZE);
		wanted_level = (uint32_t)(uintptr_t)level;
		if (wanted_level >= 7) {
			device_make();
		} else {
			ultra_wide();
			if (main_one == 2) {
				sensor = &the_ultra_wide;
				light = 5200 * 16 * 4;
				ultra_wide();
				say("both done\n");
			}
		}
	}
	thread_terminate(current_thread());
}

void hakios_camera_sm8650_init(void);
void
hakios_camera_sm8650_init(void)
{
	const struct hakios_board *b = hakios_board();
	uint32_t level = 0, cam = 0;
	thread_t thread;

	if (PE_parse_boot_argn("cam", &cam, sizeof(cam)) && cam == 5) {
		level = 7;
	}
	PE_parse_boot_argn("cam65", &level, sizeof(level));
	if (level == 0 || b == NULL || strcmp(b->name, "giuliac") != 0) {
		return;
	}
	if (kernel_thread_start(camera_thread, (void *)(uintptr_t)level, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
