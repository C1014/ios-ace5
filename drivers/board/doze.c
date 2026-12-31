/*
 * The doze: the display is dark, nothing is heard and nobody calls. The drivers here ask their chips at intervals whether there is
 * something new (the Wi-Fi's rings, the modem's and the audio DSP's links, the speakers' feeder, the processors' governor), each every
 * few milliseconds, and the window server's sensor threads ask the kernel. On a phone that lay still with its display dark that was
 * 85 % of all the processors did (2026-12-31, OnePlus Ace 5: 1.75 of 2.1 s in 12), and no core slept for longer than the shortest wait.
 *
 * While the phone dozes they wait in hakios_doze_sleep(): for DOZE_MS, and all to the same moments, so that one wake-up serves them
 * all. It begins DOZE_AFTER_MS after the display went dark and ends at once when the display is switched on, or something is played or
 * recorded: whoever waits is woken. What comes in from outside (a message, a call) is seen DOZE_MS later at the most.
 *
 * The Wi-Fi's own two loops are left out (nw_doze= names them): in one of six starts with them in it the Wi-Fi lost the network twice, joined
 * again and then carried nothing. Whether that had to do with it is not known; without them, and with no doze, no start of three each did so.
 *
 * The sysctl hw.doze says whether it is on now, hw.doze_times how often it began. Boot-args:
 *
 * doze=0: never (default 1)
 * doze_ms=N: the moments are N ms apart (default 40, at most 50: the speakers' feeder is late after 60)
 * doze_after=N: it begins N ms after the display went dark (default 3000)
 * doze_mhz=N: the governed cores' most while it lasts (default 1400; 0: no limit)
 */
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>

#include "doze.h"

static TUNABLE(uint32_t, doze_on, "doze", 1);
static TUNABLE(uint32_t, doze_ms, "doze_ms", 40);
static TUNABLE(uint32_t, doze_after_ms, "doze_after", 3000);
static TUNABLE(uint32_t, doze_mhz, "doze_mhz", 1400);

static volatile uint64_t dark_at;       /* the display went dark; 0: it is on */
static volatile uint64_t heard_at;      /* something was played or recorded, or a call goes on */
static volatile uint32_t dozing, doze_times, doze_event;

static uint64_t
ms_since(uint64_t at)
{
	uint64_t now = mach_absolute_time(), ns = 0;

	absolutetime_to_nanoseconds(now > at ? now - at : 0, &ns);
	return ns / NSEC_PER_MSEC;
}

static void
doze_end(void)
{
	if (dozing != 0) {
		dozing = 0;
		thread_wakeup((event_t)&doze_event);
	}
}

/* (backlight.c) the display is dark, or not */
void
hakios_doze_display(bool dark)
{
	if (!dark) {
		dark_at = 0;
		doze_end();
	} else if (dark_at == 0) {
		dark_at = mach_absolute_time();
	}
}

/* (sm8850_dsp.c) iOS plays or records, or a call goes on: said again and again while it does */
void
hakios_doze_heard(void)
{
	heard_at = mach_absolute_time();
	doze_end();
}

bool
hakios_dozing(void)
{
	uint64_t dark = dark_at, heard = heard_at;

	if (doze_on == 0 || dark == 0 || ms_since(dark) < doze_after_ms || (heard != 0 && ms_since(heard) < doze_after_ms)) {
		dozing = 0;
		return false;
	}
	if (dozing == 0) {
		dozing = 1;
		doze_times++;
		if (dark_at == 0) {             /* (switched on meanwhile, and doze_end() had nothing to end yet) */
			doze_end();
			return false;
		}
	}
	return true;
}

/* MS as usual; while the phone dozes until the next of the moments they all share, or until it is over */
void
hakios_doze_sleep(uint32_t ms)
{
	uint64_t step, now, deadline;

	if (!hakios_dozing() || ms >= doze_ms) {
		delay_for_interval(ms, NSEC_PER_MSEC);
		return;
	}
	nanoseconds_to_absolutetime((uint64_t)MIN(MAX(doze_ms, 1u), 50u) * NSEC_PER_MSEC, &step);
	now = mach_absolute_time();
	deadline = (now / step + 1) * step;
	assert_wait_deadline((event_t)&doze_event, THREAD_UNINT, deadline);
	if (dozing == 0) {
		clear_wait(current_thread(), THREAD_AWAKENED);
		return;
	}
	(void)thread_block(THREAD_CONTINUE_NULL);
}

/* what is left, in US, until the next of those moments; US itself while the phone does not doze, or where it is longer */
uint32_t
hakios_doze_wait_us(uint32_t us)
{
	uint64_t now, ns, step = (uint64_t)MIN(MAX(doze_ms, 1u), 50u) * NSEC_PER_MSEC;

	if (us >= step / NSEC_PER_USEC || !hakios_dozing()) {
		return us;
	}
	now = mach_absolute_time();
	absolutetime_to_nanoseconds(now, &ns);
	return (uint32_t)((step - ns % step) / NSEC_PER_USEC) + 1;
}

uint32_t
hakios_doze_mhz(void)
{
	return doze_mhz != 0 && hakios_dozing() ? doze_mhz : 0;
}

static int
sysctl_doze SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	return sysctl_io_number(req, (int)hakios_dozing(), sizeof(int), NULL, NULL);
}
SYSCTL_PROC(_hw, OID_AUTO, doze, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0, sysctl_doze, "I",
    "the display is dark, nothing is heard: the drivers ask their chips less often");
SYSCTL_UINT(_hw, OID_AUTO, doze_times, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &doze_times), 0, "how often that began");
