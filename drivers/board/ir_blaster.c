/*
 * The infrared LED of the OnePlus Ace 5 (giuliac), what Android's remote control app sends with ("oplus,kookong_ir_spi"): lit by GPIO 13 and fed
 * by the PMIC's ldob9. Nothing else is on either.
 *
 *   ir=1    a look, reading only: the pin's registers
 *   ir=2    ... and a remote's code sent once on the pin, the LED without its supply: whether the pin follows, and how well the times are kept
 *   ir=3    ... and /dev/hakios-ir until the run ends: struct hakios_ir_send (sys/board/ir.h) written to it goes out of the pin; still dark
 *   ir=4    ... with the LED's supply on while something is being sent: it shines
 *   ir_test=S ir_code=HEX ir_kind=N   (with ir=4) S seconds after the start that code six times, five seconds apart: ir_kind 0 NEC (LG and many
 *                                     others), 1 Samsung, 2 a stand fan's 24 bits; ir_code as remotes' lists have it, the first bit sent the highest (LG's power 20df10ef)
 *
 * The supply. The boot loader leaves it off, and so does everything here but ir=4. The device tree's infrared node asks for 3.2 V, but the
 * rail may have 2.96 to 3.16: Android's regulators refuse the request, its driver does not look at the answer, and the LED works at the 2.96 V
 * the rail starts with (read on the phone, 2026-12-30: /sys/class/regulator, pm_humu_l9, 2960000, nobody else on it). An earlier try of a port
 * took the phone down as it was switched on. So: 2.96 V and no other, the pin dark before it comes on and before it goes off, on for a
 * sending alone, and never again in a run in which RPMh has not answered once.
 *
 * Android sends through an SPI engine (serial engine 3 of QUPv3 wrapper 2) whose data line the pin can be. Its clocks run and it has SPI's
 * firmware, but the firmware has its FIFO switched off (run ir2, 2026-12-30): it takes data by GPI DMA alone. The pin is switched by hand
 * instead, as Linux's gpio-ir-tx.c does; how, and why the LED cannot stay lit: board/ir_pattern.h.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/board/ir.h>
#include <sys/conf.h>
#include <sys/systm.h>
#include <sys/uio.h>

#include "kernel.h"
#include "board.h"
#include "cmd_db.h"
#include "log.h"
#include "mmio.h"
#include "rpmh.h"
#include "time.h"

static volatile bool leaving;

HAKIOS_DEFINE_SAY(!leaving && ml_get_interrupts_enabled())

#define PIN_PHYS                (0x0f100000UL + 0x1000UL * 13)  /* TLMM, GPIO 13 */
#define PIN_CFG                 (pin)                   /* [1:0] pull, [5:2] function, [8:6] drive, [9] output */
#define PIN_IO                  (pin + 4)               /* bit 0 in, bit 1 out */
#define PIN_OUTPUT              (1u << 9 | 2u << 6)     /* a plain output, 6 mA as Android drives it, no pull */
static vm_offset_t pin;
static boolean_t interrupts;            /* (under the lock) as they were */

static uint64_t
ir_now_ns(void)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

static void
ir_pin(bool lit)
{
	wr(PIN_IO, lit && !leaving ? 2 : 0);
}

static void
ir_hold(void)
{
	interrupts = ml_set_interrupts_enabled(FALSE);
}

static void
ir_release(void)
{
	(void)ml_set_interrupts_enabled(interrupts);
}

/* dark: by the clock. Asleep only between two whole codes, and for no more than it leaves time to be woken late: never between two bits */
static void
ir_wait_ns(uint64_t until)
{
	uint64_t now = ir_now_ns();

	if (until > now + 10000000) {
		sleep_us((uint32_t)((until - now - 5000000) / 1000));
	}
	while (ir_now_ns() < until) {
	}
}

#include "ir_pattern.h"

static lck_grp_t *ir_group;
static lck_mtx_t *ir_lock;
static bool ours, usable, fed;           /* (fed: the supply is ours to switch, ir=4) */
static uint32_t told;

/* dark: the level first, so that the pin never drives the other */
static void
pin_dark(void)
{
	wr(PIN_IO, 0);
	wr(PIN_CFG, PIN_OUTPUT);
	ours = true;
}

/* ---- the supply (ldob9), through RPMh ---------------------------------------------------------------- */

#define SUPPLY                  "ldob9"
#define SUPPLY_MV               2960            /* what Android's LED runs at */
#define SUPPLY_LEAST_MV         2960            /* the device tree's limits for the rail */
#define SUPPLY_MOST_MV          3160
_Static_assert(SUPPLY_MV >= SUPPLY_LEAST_MV && SUPPLY_MV <= SUPPLY_MOST_MV, "the infrared LED's supply outside what its rail may have");
#define VRM_VOLTAGE             0
#define VRM_ENABLE              4
#define VRM_MODE                8
#define VRM_MODE_LDO_HPM        7               /* its full current, as Android has it ("fast") */
extern void hakios_rpmh_lock(void);
extern void hakios_rpmh_unlock(void);
static vm_offset_t rsc;
static uint32_t supply_at;                      /* its address in RPMh's space; 0: not found */
static bool supply_is_on, supply_broken;

static bool
supply_write(uint32_t what, uint32_t value)
{
	const uint32_t address = supply_at + what;
	const char *problem;

	if (!leaving) {
		hakios_rpmh_lock();
	}
	problem = hakios_rpmh_send_rsc(rsc, hakios_board()->rpmh.tcs_offset, &address, &value, 1);
	if (!leaving) {
		hakios_rpmh_unlock();
	}
	if (problem != NULL) {
		supply_broken = true;
		say("ir: the supply's register %u <- %u: %s: not switched on again in this run\n", what, value, problem);
	}
	return problem == NULL;
}

/* (the pin is dark: whoever calls sees to it) off is asked for whatever went before */
static void
supply_off(void)
{
	if (supply_is_on) {
		(void)supply_write(VRM_ENABLE, 0);
		supply_is_on = false;
	}
}

static bool
supply_on(void)
{
	if (supply_at == 0 || supply_broken || leaving) {
		return false;
	}
	/* the voltage and the mode while it is off, then on; each waited for */
	if (!supply_write(VRM_VOLTAGE, SUPPLY_MV) || !supply_write(VRM_MODE, VRM_MODE_LDO_HPM)) {
		return false;
	}
	supply_is_on = true;
	if (!supply_write(VRM_ENABLE, 1)) {
		supply_off();
		return false;
	}
	sleep_us(1000);
	return true;
}

static bool
supply_find(void)
{
	const struct hakios_board *board = hakios_board();
	const void *db = (const void *)ml_io_map(board->rpmh.cmd_db, board->rpmh.cmd_db_size);

	if (!hakios_cmd_db_valid(db)) {
		say("ir: no command database\n");
		return false;
	}
	supply_at = hakios_cmd_db_address(db, board->rpmh.cmd_db_size, SUPPLY);
	if (supply_at == 0 || (supply_at >> 16 & 0xf) != 4) {
		say("ir: no regulator \"" SUPPLY "\" (%#x)\n", supply_at);
		supply_at = 0;
		return false;
	}
	rsc = ml_io_map(board->rpmh.rsc, 0x10000);
	return true;
}

extern kern_return_t kernel_thread_start_priority(thread_continue_t, void *, integer_t, thread_t *);   /* osfmk/kern/thread.h */
#define SENDER_PRIORITY         95              /* MAXPRI_KERNEL (osfmk/kern/sched.h) */

/* a code is sent by a thread of its own, above every other but the real-time ones: an app's own thread gives way between two bits */
static struct {
	uint32_t        carrier, count;
	const uint32_t  *times;
	struct ir_sent  sent;
	bool            done;
} job;                                          /* (under the lock) */

static void
send_thread(__unused void *arg, __unused wait_result_t w)
{
	job.sent = ir_pattern_send(job.carrier, job.times, job.count);
	pin_dark();
	__atomic_store_n(&job.done, true, __ATOMIC_RELEASE);
	thread_wakeup((event_t)&job);
	thread_terminate(current_thread());
}

/* one sending, under the lock: dark, fed, sent, dark, off. False: not sent */
static bool
send(uint32_t carrier, const uint32_t *times, uint32_t count, struct ir_sent *sent)
{
	thread_t thread;

	pin_dark();
	if (fed && !supply_on()) {
		return false;
	}
	job.carrier = carrier;
	job.times = times;
	job.count = count;
	__atomic_store_n(&job.done, false, __ATOMIC_RELAXED);
	if (kernel_thread_start_priority(send_thread, NULL, SENDER_PRIORITY, &thread) != KERN_SUCCESS) {
		supply_off();
		return false;
	}
	thread_deallocate(thread);
	for (;;) {
		(void)assert_wait((event_t)&job, THREAD_UNINT);
		if (__atomic_load_n(&job.done, __ATOMIC_ACQUIRE)) {
			(void)clear_wait(current_thread(), THREAD_AWAKENED);
			break;
		}
		(void)thread_block(THREAD_CONTINUE_NULL);
	}
	*sent = job.sent;
	supply_off();
	return true;
}

/* ---- /dev/hakios-ir --------------------------------------------------------------------------------- */

static int
ir_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return usable && !leaving ? 0 : ENXIO;
}

static int
ir_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static int
ir_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	static struct hakios_ir_send s;         /* (under the lock) */
	const user_ssize_t size = uio_resid(uio), head = offsetof(struct hakios_ir_send, times);
	const char *problem;
	struct ir_sent sent;
	int error;

	if (size < head + 4 || size > (user_ssize_t)sizeof(s)) {
		return EINVAL;
	}
	lck_mtx_lock(ir_lock);
	bzero(&s, sizeof(s));
	error = uiomove((caddr_t)&s, (int)size, uio);
	if (error == 0 && (s.magic != HAKIOS_IR_MAGIC || s.count > HAKIOS_IR_TIMES || size != head + 4 * (user_ssize_t)s.count)) {
		error = EINVAL;
	}
	if (error == 0 && (problem = ir_pattern_refused(s.carrier, s.times, s.count)) != NULL) {
		say("ir: %u times at %u Hz refused: %s\n", s.count, s.carrier, problem);
		error = EINVAL;
	}
	if (error == 0 && (leaving || !usable)) {
		error = ENXIO;
	}
	if (error == 0 && !send(s.carrier, s.times, s.count, &sent)) {
		error = EIO;
	}
	if (error == 0) {
		static uint64_t last;
		const uint64_t now = ir_now_ns() / 1000000;

		if (told++ < 40) {
			say("ir: sent: %u times at %u Hz, %llu ms after the last; %u cycles, %u left out (%u us at a stretch at most), moved by %u us, "
			    "lit for %u ns at most\n", s.count, s.carrier, last != 0 ? now - last : 0, sent.cycles, sent.missed, sent.hole_us,
			    sent.late_us, sent.longest_ns);
		}
		last = now;
	}
	lck_mtx_unlock(ir_lock);
	return error;
}

static const struct cdevsw ir_cdevsw = {
	.d_open = ir_open, .d_close = ir_close, .d_read = eno_rdwrt, .d_write = ir_write,
	.d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

/* ir_test=S: a code, for somebody with a television, or a camera that sees infrared */
static uint32_t test_after, test_code = 0x20df10ef, test_kind;

static void
test_thread(__unused void *arg, __unused wait_result_t w)
{
	static uint32_t times[3 * 48];
	const uint32_t carrier = test_kind == 2 ? 39130 : 38000;
	uint32_t n = 0;
	struct ir_sent sent;

	if (test_kind == 2) {
		/* a stand fan's ("Lianchuang" in Android's remote, as recorded there): 24 bits, a one long lit and a nought long dark, three times */
		for (int i = 3 * 24 - 1; i >= 0; i--) {
			const bool one = test_code >> i % 24 & 1;

			times[n++] = one ? 1901 : 634;
			times[n++] = i % 24 == 0 ? one ? 21712 : 22952 : one ? 637 : 1877;
		}
		n--;            /* (it ends dark by itself) */
	} else {
		times[n++] = test_kind == 1 ? 4500 : 9000;
		times[n++] = 4500;
		for (int i = 31; i >= 0; i--) {
			times[n++] = 562;
			times[n++] = test_code >> i & 1 ? 1687 : 562;
		}
		times[n++] = 562;
	}
	sleep_ms(test_after * 1000);
	for (int i = 0; i < 6 && !leaving; i++) {
		bool went;

		lck_mtx_lock(ir_lock);
		went = send(carrier, times, n, &sent);
		lck_mtx_unlock(ir_lock);
		if (!went) {
			say("ir: the test stops: not sent\n");
			break;
		}
		say("ir: test %d of 6: %#x sent, %u cycles, %u left out, lit for %u ns at most; the supply is off again\n", i + 1, test_code, sent.cycles,
		    sent.missed, sent.longest_ns);
		sleep_ms(5000);
	}
	thread_terminate(current_thread());
}

void hakios_ir_init(void);
void
hakios_ir_init(void)
{
	/* a remote's code: NEC's leader, some bits, the last mark */
	static const uint32_t test[] = { 9000, 4500, 562, 562, 562, 1687, 562, 562, 562, 1687, 562, 1687, 562, 562, 562 };
	const uint32_t tests = sizeof(test) / sizeof(test[0]);
	struct ir_sent sent;
	uint32_t mode = 0, high, low;
	uint64_t began, took, want = 0;
	int major;

	if (!PE_parse_boot_argn("ir", &mode, sizeof(mode)) || mode == 0) {
		return;
	}
	if (strcmp(hakios_board()->name, "giuliac") != 0) {
		say("ir: disabled: this driver knows the OnePlus Ace 5's infrared LED alone\n");
		return;
	}
	pin = ml_io_map(PIN_PHYS, 0x1000);
	say("ir: GPIO 13: %#x, level %#x\n", rd(PIN_CFG), rd(PIN_IO));
	if (mode == 1) {
		say("ir: looked at only (ir=1)\n");
		return;
	}
	ir_group = lck_grp_alloc_init("hakios_ir", LCK_GRP_ATTR_NULL);
	ir_lock = lck_mtx_alloc_init(ir_group, LCK_ATTR_NULL);
	/* does the pin follow? (once up for some 2 us, and down again) */
	pin_dark();
	ir_hold();
	ir_pin(true);
	delay(2);
	high = rd(PIN_IO);
	ir_pin(false);
	delay(2);
	low = rd(PIN_IO);
	ir_release();
	for (uint32_t i = 0; i < tests; i++) {
		want += test[i];
	}
	lck_mtx_lock(ir_lock);
	began = ir_now_ns();
	sent = ir_pattern_send(38000, test, tests);
	took = (ir_now_ns() - began) / 1000;
	pin_dark();
	lck_mtx_unlock(ir_lock);
	say("ir: the pin reads %u up and %u down; a code of %llu us took %llu: %u cycles, %u left out, lit for %u ns at most (of %u)\n", high & 1, low & 1,
	    want, took, sent.cycles, sent.missed, sent.longest_ns, 1000000000u / 38000 / 4);
	if ((high & 1) != 1 || (low & 1) != 0) {
		say("ir: the pin does not follow: not used\n");
		return;
	}
	if (mode < 3) {
		return;
	}
	major = cdevsw_add(-1, &ir_cdevsw);
	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-ir") == NULL) {
		say("ir: /dev/hakios-ir cannot be made\n");
		return;
	}
	usable = true;
	fed = mode >= 4 && supply_find();
	if (!fed) {
		say("ir: /dev/hakios-ir takes a remote's codes; the LED's supply is not touched: it stays dark\n");
		return;
	}
	say("ir: /dev/hakios-ir takes a remote's codes; the LED's supply (" SUPPLY " at %#x) comes on for each, %u mV\n", supply_at, SUPPLY_MV);
	if (PE_parse_boot_argn("ir_test", &test_after, sizeof(test_after)) && test_after != 0 && test_after <= 3600) {
		thread_t thread;

		(void)PE_parse_boot_argn("ir_code", &test_code, sizeof(test_code));
		(void)PE_parse_boot_argn("ir_kind", &test_kind, sizeof(test_kind));
		if (kernel_thread_start(test_thread, NULL, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		}
	}
}

/* the run's end, or a panic: dark */
void hakios_ir_quiesce(void);
void
hakios_ir_quiesce(void)
{
	leaving = true;
	usable = false;
	if (ours) {
		pin_dark();
	}
	supply_off();
}
