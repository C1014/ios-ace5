/*
 * The doze (drivers/board/doze.c), run as a host program over workbench/fakekernel: when it begins and ends, and how its waits do.
 */
#include <pthread.h>
#include <unistd.h>

#include "fakekernel.h"

#pragma GCC diagnostic ignored "-Wformat"
#include "board/doze.c"

static unsigned checks, failed;
#define CHECK(what) do { checks++; if (!(what)) { failed++; printf("doze_test:%d: NOT %s\n", __LINE__, #what); } } while (0)

static volatile uint64_t slept_ms;

static void *
sleeper(void *arg)
{
	uint64_t began = mach_absolute_time();

	hakios_doze_sleep((uint32_t)(uintptr_t)arg);
	slept_ms = ms_since(began);
	return NULL;
}

int
main(void)
{
	pthread_t thread;
	uint64_t at, step;

	CHECK(doze_on == 0);                    /* (the default) */
	doze_on = 1;
	doze_ms = 50;
	doze_after_ms = 60;
	/* lit: never, and a wait is what was asked for */
	CHECK(!hakios_dozing());
	CHECK(hakios_doze_wait_us(1000) == 1000);
	CHECK(hakios_doze_mhz() == 0);
	/* dark: only after the time set */
	hakios_doze_display(true);
	CHECK(!hakios_dozing());
	usleep(30000);
	hakios_doze_display(true);              /* (said again: the time goes on) */
	usleep(40000);
	CHECK(hakios_dozing());
	CHECK(doze_times == 1);
	CHECK(hakios_doze_mhz() == doze_mhz);
	/* waits end together, at multiples of the step; those as long as it or longer are left alone */
	step = 50 * NSEC_PER_MSEC;
	for (int i = 0; i < 3; i++) {
		usleep(7000 * (useconds_t)(i + 1));
		hakios_doze_sleep(2);
		at = mach_absolute_time();
		CHECK(at % step < 25 * NSEC_PER_MSEC);
	}
	CHECK(hakios_doze_wait_us(1000) <= 50001);
	CHECK(hakios_doze_wait_us(60000) == 60000);
	at = mach_absolute_time();
	hakios_doze_sleep(70);
	CHECK(ms_since(at) >= 70);
	/* a sound ends it, for as long as there is one and the time after it */
	hakios_doze_heard();
	CHECK(dozing == 0 && !hakios_dozing());
	usleep(70000);
	CHECK(hakios_dozing() && doze_times == 2);
	/* the display on: who waits is woken at once */
	hakios_doze_sleep(2);                   /* (from here nearly a whole step is left) */
	CHECK(pthread_create(&thread, NULL, sleeper, (void *)(uintptr_t)2) == 0);
	usleep(5000);
	hakios_doze_display(false);
	pthread_join(thread, NULL);
	CHECK(slept_ms < 40);
	CHECK(!hakios_dozing() && hakios_doze_mhz() == 0);
	/* doze=0: never */
	doze_on = 0;
	hakios_doze_display(true);
	usleep(70000);
	CHECK(!hakios_dozing());
	printf("doze_test: %u checks, %u failed\n", checks, failed);
	return failed != 0;
}
