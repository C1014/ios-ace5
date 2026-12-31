/*
 * haptic_pm8550b.c (giuliac, 2026-12-28): the OnePlus Ace 5's vibration motor, a linear resonant actuator ("ELA0809", 9 ohm, 170 Hz)
 * driven by the haptics part of the PM8550B power chip: peripherals 0xf0 (configuration), 0xf1 (patterns) and 0xf2 (its boost) of
 * slave 7 on the SPMI bus (the tree's qcom,hv-haptics@f000).
 *
 * What is written here is what this phone's own Android was seen to write (the kernel's spmi trace events, 2026-12-28) when it was
 * told to vibrate, in the same order; the registers' names are Qualcomm's (its driver qcom-hv-haptics.c, read for facts, not copied).
 * Android's clicks are samples of 8 bits at 24 kHz through the part's FIFO, 13 to 21 ms of them, and that is how everything is
 * played here: the waveform is made as it goes (haptic_wave.h), at the motor's pitch and as strong as Darwin's is.
 *
 *   haptic=1   a look, reading only: whose the three peripherals are, their revisions, and the registers Android sets
 *   haptic=3   ... and the part configured as Android's driver does at its start. Nothing moves.
 *   haptic=4   ... and played: haptic_effect=0 (the default) a strong tap, 1 a light one, 2 half a second, 3 all of them
 *   haptic=5   the motor for Darwin until the run ends: what it plays on its "Actuator" device (components/audio/audio_plugin.c)
 *              is written to /dev/hakios-haptic as samples of one channel, 48000 a second
 *
 *   haptic_tap_mv=N    the voltage of the strongest tap, for 20 ms at most: 7700 by default and at most, the phone's tree's
 *                      "qcom,fifo-vmax-mv" (OnePlus's own system; what other systems use is often less)
 *   haptic_hold_mv=N   the voltage a vibration of any length goes on at: 1260 by default (the tree's "qcom,vmax-mv"), 2000 at most
 *
 * Limits, whatever asks: those voltages; the longest vibration HOLD_MAX_MS, and then a second of rest; a short circuit the part
 * reports, or a bus that does not answer, and the part is stopped and nothing more is done for the rest of the run. The FIFO never
 * holds more than LEAD_MS of samples and the part drives nothing once it is empty: should this driver stop, so does the motor.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <miscfs/devfs/devfs.h>
#include <sys/conf.h>
#include <sys/systm.h>
#include <sys/uio.h>

#include "kernel.h"
#include "board.h"
#include "log.h"
#include "haptic_wave.h"

void hakios_haptic_pm8550b_init(void);
void hakios_haptic_pm8550b_quiesce(void);

extern void HakiosHapticsReady(void);           /* drivers/iokit/BoardHaptics.cpp */
extern void hakios_spmi_lock(void);             /* board/buttons.c: one transfer at a time, for all drivers of PMICs */
extern void hakios_spmi_unlock(void);

static uint32_t level;
static bool broken, leaving;

HAKIOS_DEFINE_SAY(!leaving && ml_get_interrupts_enabled())

#define HAKIOS_MMIO_SYNC
#include "mmio.h"
#include "time.h"
#include "spmi.h"

/* ---- the two peripherals on the bus ---------------------------------------------------------------- */

#define PPID_CONFIG             0x7f0
#define PPID_PATTERN            0x7f1

static struct peripheral {
	uint32_t        id;
	const char *    name;
	vm_offset_t     reads, writes;
} config = { .id = PPID_CONFIG, .name = "configuration" }, pattern = { .id = PPID_PATTERN, .name = "patterns" };

static struct hakios_spmi arb;
static unsigned dropped;                        /* transfers asked again */

static bool
find(struct peripheral *p)
{
	for (uint32_t n = 0; n < arb.channels; n++) {
		uint32_t map = hakios_spmi_channel_map(&arb, n);

		if (map == 0 || SPMI_ID_OF(map) != p->id) {
			continue;
		}
		if (p->reads == 0) {
			p->reads = hakios_spmi_observer(&arb, n);
		}
		if (hakios_spmi_channel_owner(&arb, n) == arb.system) {
			p->reads = hakios_spmi_observer(&arb, n);
			p->writes = hakios_spmi_map_write(&arb, n);
			say("haptic: the %s (%#x) are channel %u, ours to write\n", p->name, p->id, n);
			return true;
		}
	}
	say("haptic: the %s (%#x): %s\n", p->name, p->id, p->reads ? "ANOTHER SYSTEM'S to write" : "NO CHANNEL");
	return false;
}

static bool
get(const struct peripheral *p, uint8_t reg, uint8_t *bytes, uint32_t count)
{
	const char *problem = NULL;

	for (unsigned attempt = 0; attempt < 3; attempt++) {
		if (!leaving) {
			hakios_spmi_lock();
		}
		problem = hakios_spmi_read(p->reads, reg, bytes, count);
		if (!leaving) {
			hakios_spmi_unlock();
		}
		if (problem == NULL) {
			return true;
		}
		dropped++;
	}
	say("haptic: %#x register 0x%02x not read: %s\n", p->id, reg, problem);
	return false;
}

/* 1 to 4 registers from `reg' on, in one transfer (the FIFO takes its samples four at a time only so) */
static bool
put_bytes(const struct peripheral *p, uint8_t reg, const uint8_t *bytes, uint32_t count)
{
	const char *problem = NULL;
	uint32_t word = 0;

	for (uint32_t i = 0; i < count; i++) {
		word |= (uint32_t)bytes[i] << (8 * i);
	}
	for (unsigned attempt = 0; attempt < 3; attempt++) {
		if (!leaving) {
			hakios_spmi_lock();
		}
		wr(p->writes + CHANNEL_WDATA0, word);
		wr(p->writes + CHANNEL_COMMAND, COMMAND_WRITE | (uint32_t)reg << 4 | (count - 1));
		problem = hakios_spmi_problem(hakios_spmi_wait(p->writes));
		if (!leaving) {
			hakios_spmi_unlock();
		}
		if (problem == NULL) {
			return true;
		}
		dropped++;
		if (problem != (const char *)SPMI_SAYS_DROPPED) {
			break;                  /* (only a transfer that never went out is one to ask again: samples are not to come twice) */
		}
	}
	say("haptic: %#x register 0x%02x not written: %s\n", p->id, reg, problem);
	return false;
}

static bool
put(const struct peripheral *p, uint8_t reg, uint8_t value)
{
	return put_bytes(p, reg, &value, 1);
}

static bool
put_bits(const struct peripheral *p, uint8_t reg, uint8_t mask, uint8_t value)
{
	uint8_t was;

	return get(p, reg, &was, 1) && ((was & mask) == value || put(p, reg, (uint8_t)((was & ~mask) | value)));
}

/* ---- the part -------------------------------------------------------------------------------------- */

/* configuration */
#define CFG_REVISION            0x01            /* 4: the PM8550B's */
#define CFG_STATUS              0x09            /* two bytes, of what is chosen in 0x70 and 0x71 */
#define CFG_POWER               0x0b            /* [1:0] 0: off, 3: up */
#define CFG_FAULTS              0x0c            /* [2] short circuit, [1] resonance lost, [0] the supply was not ready */
#define CFG_KIND                0x0d            /* [1] the high voltage kind: steps of 50 mV */
#define CFG_ENABLE              0x46            /* [7] */
#define CFG_VMAX                0x48            /* 50 mV each */
#define CFG_SHAPE               0x49            /* [4] offset binary, [1:0] 1: sine */
#define CFG_PLAY                0x4c            /* [7] play, [3] brake, [2:0] from where: 0 the FIFO */
#define CFG_BRAKE               0x50
#define CFG_PERIOD              0x5c            /* two bytes: 5 us each */
#define CFG_CLOCK_COUNT         0x5e            /* two bytes */
#define CFG_RESONANCE           0x63            /* [7] followed */
#define CFG_FAULTS_CLEAR        0x66
#define CFG_HEADROOM            0x67            /* 50 mV each: the boost above VMAX */
#define CFG_SUPPLY              0x68            /* [1:0] the supply taken as ready */
#define CFG_STATUS_WHICH        0x70
#define CFG_STATUS_MORE         0x71
#define CFG_CALIBRATE           0x72            /* [3:2] the clock's calibration: 1 by itself, 2 the count given */

/* patterns */
#define PTN_REVISION            0x01
#define PTN_FIFO                0x20            /* four samples */
#define PTN_RATE                0x24            /* [3:0] the FIFO's: 10 is 24 kHz; [7:4] the memory's (14: not used) */
#define PTN_EMPTY               0x2a            /* [3:0] at how many samples left it says so, 32 each */
#define PTN_MEMORY              0x2d            /* [0] flush */
#define PTN_MAP_FIFO            0xa0            /* [7] there is one, [3:0] its length, 128 samples each, less one */
#define PTN_MAP_PATTERNS        0xa1            /* four bytes: none */

#define FAULT_SHORT             0x04
#define CLOCK_COUNT             592             /* what Android gives it while the FIFO plays (586: an exact clock) */
#define PERIOD_US               5882            /* the tree's qcom,lra-period-us */
#define MOTOR_HZ                170

#define LEAD_MS                 12              /* samples in the FIFO, at most */
#define HOLD_MAX_MS             30000           /* (a ringtone goes on longer than the 5 s of 2026-12-28; at hold_mv, what the motor bears) */

static uint32_t tap_mv = 7700, hold_mv = 1260;

static void
give_up(const char *why)
{
	broken = true;
	say("haptic: %s: THE MOTOR IS STOPPED and nothing more is done\n", why);
	(void)put(&config, CFG_PLAY, 0);
}

static void
show(const char *when)
{
	static const uint8_t regs[] = { CFG_KIND, CFG_ENABLE, 0x47, CFG_VMAX, CFG_SHAPE, 0x4a, 0x4b, CFG_PLAY, 0x4d, 0x4e, CFG_BRAKE, 0x51,
		                        0x5a, 0x60, 0x61, 0x62, CFG_RESONANCE, 0x64, 0x65, CFG_HEADROOM, CFG_SUPPLY, CFG_CALIBRATE, 0x77 };
	char line[200];
	size_t at = 0;
	uint8_t v = 0, period[4] = { 0 }, state[4] = { 0 };

	for (unsigned i = 0; i < sizeof(regs) && at < sizeof(line) - 8; i++) {
		at += (size_t)snprintf(line + at, sizeof(line) - at, get(&config, regs[i], &v, 1) ? " %02x=%02x" : " %02x=??", regs[i], v);
	}
	(void)get(&config, CFG_PERIOD, period, 4);
	(void)get(&config, CFG_STATUS, state, 4);
	say("haptic: %s:%s; period %u us, count %u; power %u, faults %x\n", when, line, ((period[0] & 15u) << 8 | period[1]) * 5,
	    (period[2] & 3u) << 8 | period[3], state[2] & 3, state[3] & 7);
}

/* As Android's driver at its start. */
static bool
configure(void)
{
	static const uint8_t none[4];
	const uint8_t period[2] = { PERIOD_US / 5 >> 8, PERIOD_US / 5 & 0xff };

	return put_bits(&config, CFG_SHAPE, 0x13, 0x01) && put_bits(&config, CFG_BRAKE, 0xcf, 0x01) &&
	       put_bits(&config, CFG_CALIBRATE, 0x0c, 0x04) && put_bytes(&config, CFG_PERIOD, period, 2) &&
	       put_bits(&config, CFG_RESONANCE, 0x80, 0) && put_bits(&config, CFG_ENABLE, 0x80, 0x80) &&
	       put(&pattern, PTN_MAP_FIFO, 0x8f) && put_bytes(&pattern, PTN_MAP_PATTERNS, none, 4) &&
	       put_bits(&pattern, PTN_RATE, 0xf0, 0xe0);
}

/* how many samples the FIFO holds, or -1 */
static int
filled(void)
{
	uint8_t v[2];

	if (!put(&config, CFG_STATUS_MORE, 0x80) || !put(&config, CFG_STATUS_WHICH, 0x05) || !get(&config, CFG_STATUS, v, 2)) {
		return -1;
	}
	return (v[0] & 15) << 8 | v[1];
}

static struct haptic_wave wave;
static unsigned plays, holds, cut, ran_dry;
static uint64_t written_frames;

/* `ms' more of the waveform into the FIFO. How many ms of nothing it ends with; ~0u: the bus failed. */
static unsigned
feed(unsigned ms)
{
	int8_t samples[WAVE_PER_MS];
	unsigned quiet = 0;

	while (ms-- > 0) {
		quiet = haptic_wave_ms(&wave, samples);
		for (unsigned i = 0; i < WAVE_PER_MS; i += 4) {
			if (!put_bytes(&pattern, PTN_FIFO, (const uint8_t *)samples + i, 4)) {
				return ~0u;
			}
		}
	}
	return quiet;
}

/* the motor started on what waits in `wave' */
static bool
start(void)
{
	const uint8_t count[2] = { CLOCK_COUNT >> 8, CLOCK_COUNT & 0xff };
	/* (Android's for a motor under 15 ohm: 1500 mV above 7000, 1000 above 3500, 500 below) */
	unsigned headroom = tap_mv > 7000 ? 1500 : tap_mv > 3500 ? 1000 : 500;

	return put(&config, CFG_HEADROOM, (uint8_t)(headroom / 50)) && put(&config, CFG_VMAX, (uint8_t)(tap_mv / 50)) &&
	       put(&pattern, PTN_RATE, 0xea) && put_bytes(&config, CFG_CLOCK_COUNT, count, 2) &&
	       put_bits(&config, CFG_CALIBRATE, 0x0c, 0x08) && put(&pattern, PTN_MEMORY, 1) && put(&pattern, PTN_MEMORY, 0) &&
	       feed(LEAD_MS) != ~0u && put(&pattern, PTN_EMPTY, 0) && put(&config, CFG_FAULTS_CLEAR, 7) &&
	       put_bits(&config, CFG_SUPPLY, 3, 3) && put(&config, CFG_PLAY, 0x80);
}

/* ... and stopped, once the FIFO is empty or at once. */
static bool
stop(bool at_once)
{
	uint8_t v = 0;
	bool ok;

	for (unsigned i = 0; !at_once && i < 2 * LEAD_MS; i++) {
		int left = filled();

		if (left < 0) {
			return false;
		}
		if (left == 0) {
			break;
		}
		sleep_ms(1);
	}
	ok = put_bits(&config, CFG_SUPPLY, 3, 0) && put(&config, CFG_PLAY, 0);
	for (unsigned i = 0; ok && i < 8 && get(&config, CFG_POWER, &v, 1) && (v & 3) != 0; i++) {
		sleep_ms(2);
	}
	if (ok && (v & 3) != 0) {
		/* (as Android's driver does when the part does not come to rest) */
		say("haptic: the supply is still %u after the stop: the part off and on\n", v & 3);
		ok = put(&config, CFG_ENABLE, 0);
		sleep_ms(1);
		ok = ok && put(&config, CFG_ENABLE, 0x80);
	}
	return ok && put(&pattern, PTN_RATE, 0xe0) && put_bits(&config, CFG_CALIBRATE, 0x0c, 0x04);
}

/* What waits in `wave', until there is nothing more of it. */
static bool
play(bool say_so)
{
	uint64_t began = now_us();
	unsigned quiet = 0, dry = 0, first = wave.head - wave.tail;
	uint8_t faults = 0, lowest_known = 0;
	int left = 0, lowest = LEAD_MS * (int)WAVE_PER_MS;
	bool was_cut = false;

	if (!start()) {
		return false;
	}
	plays++;
	while (!leaving) {
		uint64_t now = now_us();

		if ((left = filled()) < 0 || !get(&config, CFG_FAULTS, &faults, 1)) {
			return false;
		}
		if (faults & FAULT_SHORT) {
			give_up("the part reports a SHORT CIRCUIT");
			return false;
		}
		lowest = left < lowest ? left : lowest;
		lowest_known = 1;
		/* (nothing for longer than the brake and the FIFO: the end) */
		if (quiet >= 4 && !haptic_wave_more(&wave)) {
			break;
		}
		if (now - began > HOLD_MAX_MS * 1000ull) {
			was_cut = true;
			cut++;
			break;
		}
		if (left == 0) {
			/* too late: the part has stopped by itself; begun again with what there is */
			dry++;
			if (!stop(true) || !start()) {
				return false;
			}
		} else if (left < LEAD_MS * (int)WAVE_PER_MS) {
			quiet = feed((LEAD_MS * WAVE_PER_MS - (unsigned)left) / WAVE_PER_MS);
			if (quiet == ~0u) {
				return false;
			}
		}
		sleep_ms(3);
	}
	if (!stop(was_cut)) {
		return false;
	}
	ran_dry += dry;
	holds += now_us() - began > 100000;
	if (say_so) {
		say("haptic: played %u: %llu ms (%u of Darwin's ms waited at its start)%s; faults %x, the FIFO never under %d samples, "
		    "dry %u times, %u transfers asked again\n", plays, (now_us() - began) / 1000, first, was_cut ? ", CUT at the limit" : "",
		    faults, lowest_known ? lowest : 0, dry, dropped);
	}
	if (was_cut) {
		sleep_ms(1000);
		wave.tail = wave.head;
	}
	return true;
}

/* ---- haptic=5: the motor for Darwin ----------------------------------------------------------------- */

static int waker;
static unsigned part_peak, part_at;             /* the millisecond that is being written */

/* From the audio server's I/O thread: never waits. */
static int
haptic_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t samples[240];
	bool sounds = false;
	int error = 0;

	while (uio_resid(uio) >= 2) {
		user_ssize_t bytes = MIN(uio_resid(uio), (user_ssize_t)sizeof(samples)) & ~(user_ssize_t)1;

		if ((error = uiomove((caddr_t)samples, (int)bytes, uio)) != 0) {
			break;
		}
		written_frames += (uint64_t)bytes / 2;
		for (unsigned i = 0; i < bytes / 2; i++) {
			unsigned v = samples[i] < 0 ? (unsigned)-(int)samples[i] : (unsigned)samples[i];

			part_peak = v > part_peak ? v : part_peak;
			if (++part_at == 48) {
				sounds |= haptic_wave_hear(&wave, part_peak) != 0;
				part_at = part_peak = 0;
			}
		}
	}
	if (sounds) {
		thread_wakeup((event_t)&waker);
	}
	return error;
}

static int
haptic_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static const struct cdevsw haptic_cdevsw = {
	.d_open = haptic_open, .d_close = haptic_open, .d_read = eno_rdwrt, .d_write = haptic_write,
	.d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

#define TOLD_PLAYS              60

static void
serve(void)
{
	int major = cdevsw_add(-1, &haptic_cdevsw);

	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-haptic") == NULL) {
		say("haptic: /dev/hakios-haptic cannot be made\n");
		return;
	}
	say("haptic: THE MOTOR PLAYS WHAT DARWIN PLAYS ON ITS ACTUATOR (/dev/hakios-haptic) from here on, until the run ends: taps up to "
	    "%u mV, vibrations up to %u mV\n", tap_mv, hold_mv);
	while (!broken && !leaving) {
		assert_wait_timeout((event_t)&waker, THREAD_UNINT, 500, NSEC_PER_MSEC);
		if (haptic_wave_waiting(&wave)) {
			clear_wait(current_thread(), THREAD_AWAKENED);
			if (!play(plays < TOLD_PLAYS) && !broken) {
				give_up("the bus to the power chip failed");
			}
			continue;
		}
		thread_block(THREAD_CONTINUE_NULL);
	}
	say("haptic: the motor is given up on (%u plays)\n", plays);
}

/* ---- haptic=4 ----------------------------------------------------------------------------------------- */

static bool
test(const char *what, unsigned peak, unsigned ms, unsigned times, unsigned apart)
{
	say("haptic: test: %s\n", what);
	haptic_wave_init(&wave, MOTOR_HZ, hold_mv * 127 / tap_mv);
	for (unsigned t = 0; t < times; t++) {
		for (unsigned i = 0; i < ms; i++) {
			(void)haptic_wave_put(&wave, peak);
		}
		for (unsigned i = 0; i < MAX(apart, 1); i++) {
			(void)haptic_wave_put(&wave, 0);
		}
	}
	if (!haptic_wave_waiting(&wave) || !play(true)) {
		return false;
	}
	show("after it");
	sleep_ms(1000);
	return true;
}

static void
haptic_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint8_t kind = 0, revision[2] = { 0 };
	bool ok;

	say("haptic: level %u on the PM8550B: %s\n", level, level < 3 ? "a look, reading only" : level == 3 ? "configured, nothing played" :
	    level == 4 ? "played once" : "the motor for Darwin");
	ok = hakios_spmi_map(&arb);
	if (!ok) {
		say("haptic: the arbiter (version %#x) is not to be used\n", arb.version);
	}
	/* (both looked for, whatever the first says) */
	ok = ok && (find(&config) & find(&pattern));
	ok = ok && get(&config, CFG_REVISION, &revision[0], 1) && get(&pattern, PTN_REVISION, &revision[1], 1) &&
	    get(&config, CFG_KIND, &kind, 1);
	if (ok) {
		say("haptic: revisions %u and %u, the %s voltage kind\n", revision[0], revision[1], kind & 2 ? "high" : "MIDDLE");
		show("as found");
		if (revision[0] != 4 || revision[1] != 4 || !(kind & 2)) {
			say("haptic: not the part this was written for: left alone\n");
			ok = false;
		}
	}
	if (ok && level >= 3) {
		ok = configure();
		show("configured");
	}
	if (ok && level == 4) {
		uint32_t effect = 0;

		PE_parse_boot_argn("haptic_effect", &effect, sizeof(effect));
		if (effect == 0 || effect == 3) {
			ok = test("ONE STRONG TAP, 12 ms", 32767, 12, 1, 0);
		}
		if (ok && (effect == 1 || effect == 3)) {
			ok = test("ONE LIGHT TAP, 8 ms at a thirteenth", 2500, 8, 1, 0);
		}
		if (ok && (effect == 2 || effect == 3)) {
			ok = test("HALF A SECOND", 32767, 500, 1, 0);
		}
		if (ok && effect == 3) {
			ok = test("FIVE TAPS, 150 ms apart", 32767, 10, 5, 140);
		}
	}
	if (ok && level >= 5) {
		HakiosHapticsReady();   /* the service iOS's haptic server waits for */
		haptic_wave_init(&wave, MOTOR_HZ, hold_mv * 127 / tap_mv);
		serve();
	} else if (level >= 5) {
		/* iOS plays a sound that goes with a vibration only once it is told of a motor: said, so that those are heard at least */
		say("haptic: NO MOTOR for iOS; it is told of one all the same, for the sounds that go with vibrations\n");
		HakiosHapticsReady();
	}
	say("haptic: %s\n", ok ? "done" : "STOPPED");
	thread_terminate(current_thread());
}

void
hakios_haptic_pm8550b_init(void)
{
	thread_t thread;

	if (!PE_parse_boot_argn("haptic", &level, sizeof(level)) || level == 0) {
		return;
	}
	if (!hakios_board_has(HAKIOS_HAS_HAPTIC_PM8550B)) {
		level = 0;              /* (quietly: board/haptic.c says what a board without one has) */
		return;
	}
	level = MIN(level, 5);
	(void)PE_parse_boot_argn("haptic_tap_mv", &tap_mv, sizeof(tap_mv));
	(void)PE_parse_boot_argn("haptic_hold_mv", &hold_mv, sizeof(hold_mv));
	tap_mv = MIN(MAX(tap_mv, 1000), 7700);
	hold_mv = MIN(MIN(MAX(hold_mv, 200), 2000), tap_mv);
	if (kernel_thread_start(haptic_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_set_thread_name(thread, "haptic");
		thread_deallocate(thread);
	}
}

/* At the run's end and on a panic's way out: the motor stopped (the other cores are; the bus is taken without its lock). */
void
hakios_haptic_pm8550b_quiesce(void)
{
	if (level >= 3 && config.writes != 0) {
		leaving = true;
		(void)put(&config, CFG_PLAY, 0);
		if (level == 5) {
			say("haptic: at the run's end: played %u times (%u longer than 100 ms, %u cut at %u ms, dry %u times), from %llu frames "
			    "Darwin wrote\n", plays, holds, cut, HOLD_MAX_MS, ran_dry, written_frames);
		}
	}
}
