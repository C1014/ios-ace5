/*
 * sia9177.c (giuliac, 2026-12-28): the OnePlus Ace 5's two speaker amplifiers, Si-in SIA9177, on I2C: left at 0x6c (reset GPIO 173),
 * right at 0x6d (reset GPIO 178), data GPIO 78, clock GPIO 79 (the tree's i2c@99c000, a serial engine of the I2C hub). They are fed by the
 * secondary I2S, which the audio DSP drives (board/sm8850_dsp.c, play_giuliac()).
 *
 * No data sheet is public. What is written here is what this phone's own Android was seen to write on the bus (the kernel's i2c trace
 * events, 2026-12-28) when it switched them on and off around a stream of silence: registers of 8 bits, values of 16, high byte first.
 * The values that differ between left and right (0x15, 0x16, 0x19, 0x1b, 0x2e) are this phone's: another one's may be trimmed differently.
 *
 * Android also runs the maker's speaker protection in the DSP (module 0x1700e900, libsixth_rx_v3.so). Without it nothing here knows how hot
 * the voice coils are or how far they move: whoever plays keeps the level low.
 *
 * I2C is done by hand, as board/cs35l43.c does it: a pin is driven low or let go, and pulled up.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/param.h>
#include <sys/systm.h>
#include "board.h"
#include "log.h"

extern vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size);

#define SDA             78
#define SCL             79
#define GPIO_CFG(pin)   (tlmm + 0x1000UL * (pin))
#define GPIO_IO(pin)    (tlmm + 0x1000UL * (pin) + 4)
#define PULL_UP         3u
#define OUTPUT          (1u << 9)

struct amplifier {
	const char *name;
	uint8_t address;
	unsigned reset;
	uint16_t r15, r16, r19, r1b, r2e;
	bool there, on;
};

static struct amplifier amplifiers[2] = {
	{ "left", 0x6c, 173, 0x8808, 0x003b, 0x2c28, 0x83bb, 0x63df, false, false },
	{ "right", 0x6d, 178, 0x8848, 0x0b30, 0x3428, 0x83cc, 0x601f, false, false },
};
static vm_offset_t tlmm;
static LCK_GRP_DECLARE(sia_group, "hakios-sia9177");
static LCK_MTX_DECLARE(sia_lock, &sia_group);

/* where it can be read while the phone runs: a start that fails is looked for after the fact */
static void __printflike(1, 2)
say(const char *format, ...)
{
	va_list list;

	va_start(list, format);
	(void)hakios_vsay(true, format, list);
	va_end(list);
}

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

static void
spin_us(uint32_t us)
{
	uint64_t end;

	clock_interval_to_deadline(us, NSEC_PER_USEC, &end);
	while (mach_absolute_time() < end) {
	}
}

static void
line(unsigned pin, bool high)
{
	wr(GPIO_IO(pin), 0);
	wr(GPIO_CFG(pin), PULL_UP | (high ? 0 : OUTPUT));
}

static bool
level(unsigned pin)
{
	return rd(GPIO_IO(pin)) & 1;
}

static void
clock_high(void)
{
	line(SCL, true);
	for (int i = 0; i < 1000 && !level(SCL); i++) {
		spin_us(1);
	}
	spin_us(4);
}

static void
start(void)
{
	line(SDA, true);
	clock_high();
	line(SDA, false);
	spin_us(4);
	line(SCL, false);
	spin_us(4);
}

static void
stop(void)
{
	line(SDA, false);
	spin_us(4);
	clock_high();
	line(SDA, true);
	spin_us(4);
}

static bool
put_byte(uint8_t byte)
{
	bool acked;

	for (int bit = 7; bit >= 0; bit--) {
		line(SDA, (byte >> bit) & 1);
		spin_us(4);
		clock_high();
		line(SCL, false);
	}
	line(SDA, true);
	spin_us(4);
	clock_high();
	acked = !level(SDA);
	line(SCL, false);
	spin_us(4);
	return acked;
}

static uint8_t
get_byte(bool more)
{
	uint8_t byte = 0;

	line(SDA, true);
	for (int bit = 7; bit >= 0; bit--) {
		spin_us(4);
		clock_high();
		byte = (uint8_t)(byte << 1 | level(SDA));
		line(SCL, false);
	}
	line(SDA, !more);
	spin_us(4);
	clock_high();
	line(SCL, false);
	line(SDA, true);
	return byte;
}

static bool
reg_read(const struct amplifier *a, uint8_t reg, uint16_t *value)
{
	bool ok;

	start();
	ok = put_byte((uint8_t)(a->address << 1)) && put_byte(reg);
	if (ok) {
		start();
		ok = put_byte((uint8_t)(a->address << 1 | 1));
	}
	if (ok) {
		*value = (uint16_t)(get_byte(true) << 8);
		*value |= get_byte(false);
	}
	stop();
	return ok;
}

/* nine clocks with the data line let go, then a stop: whoever was left in the middle of a byte is out of it */
static void
bus_clear(void)
{
	line(SDA, true);
	for (int i = 0; i < 9; i++) {
		line(SCL, false);
		spin_us(4);
		clock_high();
	}
	line(SCL, false);
	spin_us(4);
	stop();
	spin_us(50);
}

/*
 * (12-31) A write nobody acknowledges is made again, WRITE_TRIES times in all: one of the 25 of a start was enough for no sound until the phone
 * was started again (12-30 22:07, 12-31).
 */
#define WRITE_TRIES     4
static uint32_t writes_again;

static bool
reg_write(const struct amplifier *a, uint8_t reg, uint16_t value)
{
	for (unsigned attempt = 1; attempt <= WRITE_TRIES; attempt++) {
		bool ok;

		start();
		ok = put_byte((uint8_t)(a->address << 1)) && put_byte(reg) && put_byte((uint8_t)(value >> 8)) && put_byte((uint8_t)value);
		stop();
		if (ok) {
			if (attempt > 1 && writes_again++ < 20) {
				say("sia9177: %s: register %#x written at try %u\n", a->name, reg, attempt);
			}
			return true;
		}
		bus_clear();
	}
	say("sia9177: %s: register %#x NOT WRITTEN (%#x): nobody acknowledged, %u times\n", a->name, reg, value, WRITE_TRIES);
	return false;
}

/* the registers Android's driver shows, in its order */
static void
dump(const struct amplifier *a, const char *when)
{
	static const uint8_t regs[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x08, 0x09, 0x0a, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
		                        0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x20, 0x23, 0x24, 0x25, 0x26, 0x28, 0x29, 0x2a, 0x2b,
		                        0x2c, 0x2d, 0x2e, 0x2f, 0x30, 0x31, 0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0x72, 0x74, 0x75 };
	char text[640];
	int at = 0;

	for (unsigned i = 0; i < sizeof(regs); i++) {
		uint16_t value = 0;

		if (!reg_read(a, regs[i], &value)) {
			printf("sia9177: %s, %s: register %#x NOT READ\n", a->name, when, regs[i]);
			return;
		}
		at += snprintf(text + at, sizeof(text) - (size_t)at, " %02x:%04x", regs[i], value);
		if (i % 17 == 16) {
			printf("sia9177: %s, %s:%s\n", a->name, when, text);
			at = 0;
		}
	}
}

/* out of reset, and there? (nothing is written into them) */
bool
hakios_sia9177_prepare(void)
{
	bool all = true;

	if (hakios_board() == NULL || strcmp(hakios_board()->name, "giuliac") != 0) {
		return false;
	}
	lck_mtx_lock(&sia_lock);
	if (tlmm == 0) {
		tlmm = ml_io_map(0x0f100000UL, 0x100000);
	}
	for (unsigned i = 0; i < 2; i++) {
		struct amplifier *a = &amplifiers[i];

		if (!a->there) {
			wr(GPIO_IO(a->reset), 0);
			wr(GPIO_CFG(a->reset), 2u << 6 | OUTPUT);
			delay_for_interval(2, NSEC_PER_MSEC);
			wr(GPIO_IO(a->reset), 2);
		}
	}
	delay_for_interval(10, NSEC_PER_MSEC);
	for (unsigned i = 0; i < 2; i++) {
		struct amplifier *a = &amplifiers[i];
		uint16_t id = 0;

		if (!a->there) {
			for (unsigned attempt = 0; attempt < WRITE_TRIES && !a->there; attempt++) {
				a->there = reg_read(a, 0x50, &id) && id != 0 && id != 0xffff;
				if (!a->there) {
					bus_clear();
				}
			}
			printf("sia9177: the %s amplifier (%#x): %s (%#x)\n", a->name, a->address, a->there ? "there" : "NOT THERE", id);
		}
		all &= a->there;
	}
	lck_mtx_unlock(&sia_lock);
	return all;
}

void
hakios_sia9177_report(const char *when)
{
	lck_mtx_lock(&sia_lock);
	for (unsigned i = 0; i < 2; i++) {
		if (amplifiers[i].there) {
			dump(&amplifiers[i], when);
		}
	}
	lck_mtx_unlock(&sia_lock);
}

static void
off(struct amplifier *a)
{
	reg_write(a, 0x13, 0x0380);
	delay_for_interval(2, NSEC_PER_MSEC);
	reg_write(a, 0x13, 0x0381);
	a->on = false;
}

static bool start_some(unsigned which);

/* on: only while the bit clock runs */
bool
hakios_sia9177_start(void)
{
	return start_some(3);
}

/* (a call) one alone: 0 the left, which is the top one, the earpiece of Android */
bool
hakios_sia9177_start_one(unsigned i)
{
	return i < 2 && start_some(1u << i);
}

static bool
start_some(unsigned which)
{
	static TUNABLE(uint32_t, fail_starts, "amp_fail", 0);   /* (a test: this many starts fail, from the second on) */
	static uint32_t started, failed;
	bool all = true;

	if (++started > 1 && failed < fail_starts) {
		failed++;
		say("sia9177: start %u fails, as amp_fail=%u asks\n", started, fail_starts);
		return false;
	}
	lck_mtx_lock(&sia_lock);
	for (unsigned i = 0; i < 2; i++) {
		if ((which & 1u << i) == 0) {
			continue;
		}
		struct amplifier *a = &amplifiers[i];
		const struct { uint8_t reg; uint16_t value; } writes[] = {
			{ 0x17, 0x0474 }, { 0x18, 0x16b1 }, { 0x19, a->r19 }, { 0x1a, 0x6400 }, { 0x1b, a->r1b }, { 0x1c, 0x8b40 }, { 0x1d, 0xae80 },
			{ 0x1e, 0x8000 }, { 0x20, 0x8322 }, { 0x23, 0x1aa8 }, { 0x24, 0x4800 }, { 0x25, 0x0800 }, { 0x29, 0x6000 }, { 0x2b, 0x90f0 },
			{ 0x2d, 0x12fd }, { 0x2e, a->r2e }, { 0x30, 0x0000 }, { 0x31, 0x800b }, { 0x09, 0xffff }, { 0x14, 0x93a8 }, { 0x15, a->r15 },
			{ 0x16, a->r16 }, { 0x12, 0x9d60 }, { 0x13, 0x0384 }, { 0x17, 0x0474 },
		};

		a->on = a->there;
		for (unsigned w = 0; w < sizeof(writes) / sizeof(writes[0]) && a->on; w++) {
			a->on = reg_write(a, writes[w].reg, writes[w].value);
		}
		all &= a->on;
	}
	if (!all) {
		for (unsigned i = 0; i < 2; i++) {
			if (amplifiers[i].there) {
				off(&amplifiers[i]);
			}
		}
	}
	lck_mtx_unlock(&sia_lock);
	return all;
}

/* (a call, the loudspeaker button) one of them off, the other as it is */
void
hakios_sia9177_stop_one(unsigned i)
{
	lck_mtx_lock(&sia_lock);
	if (i < 2 && amplifiers[i].on) {
		off(&amplifiers[i]);
	}
	lck_mtx_unlock(&sia_lock);
}

void
hakios_sia9177_stop(void)
{
	lck_mtx_lock(&sia_lock);
	for (unsigned i = 0; i < 2; i++) {
		if (amplifiers[i].on) {
			off(&amplifiers[i]);
		}
	}
	lck_mtx_unlock(&sia_lock);
}

/* held in reset, without a lock or a wait: the run is over, or the kernel has panicked */
void
hakios_sia9177_quiesce(void)
{
	if (tlmm == 0) {
		return;
	}
	for (unsigned i = 0; i < 2; i++) {
		wr(GPIO_IO(amplifiers[i].reset), 0);
		amplifiers[i].there = amplifiers[i].on = false;
	}
}

/* boot-arg amp_look=1: out of reset, every register read, back into reset */
void
hakios_sia9177_init(void)
{
	uint32_t look = 0;

	if (!PE_parse_boot_argn("amp_look", &look, sizeof(look)) || look == 0) {
		return;
	}
	hakios_sia9177_prepare();
	hakios_sia9177_report("out of reset");
	hakios_sia9177_quiesce();
}
