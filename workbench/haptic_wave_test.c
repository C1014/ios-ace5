/*
 * drivers/board/haptic_wave.h: what the PM8550B's motor is given for a waveform of Darwin's.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "haptic_wave.h"

static unsigned wrong;

static void
check(const char *what, int ok)
{
	printf("%-64s %s\n", what, ok ? "ok" : "WRONG");
	wrong += !ok;
}

static struct haptic_wave w;

/* a mass on a spring as the motor is one (170 Hz, quality factor q), pushed by what was played: how strong its strongest
 * shake is, and for how many ms it shakes a tenth of that or more */
static double
shake(unsigned ms, double q, double *lasts, const int8_t *d)
{
	double k = 2 * 3.14159265358979 * 170, x = 0, v = 0, dt = 1.0 / WAVE_RATE / 8, most = 0;
	static double out[4000 * WAVE_PER_MS];
	unsigned n = ms * WAVE_PER_MS, first = 0, last = 0;

	for (unsigned i = 0; i < n; i++) {
		for (unsigned s = 0; s < 8; s++) {
			v += (d[i] / 127.0 - k / q * v - k * k * x) * dt;
			x += v * dt;
		}
		out[i] = fabs(k * k * x);
		most = out[i] > most ? out[i] : most;
	}
	for (unsigned i = n; i-- > 0;) {
		if (out[i] > most / 10) {
			last = last ? last : i;
			first = i;
		}
	}
	*lasts = (double)(last - first) / WAVE_PER_MS;
	return most;
}
static int8_t played[4000 * WAVE_PER_MS];

static int
peak_ms(unsigned from, unsigned to)
{
	int most = 0;

	for (unsigned i = from * WAVE_PER_MS; i < to * WAVE_PER_MS; i++) {
		most = abs(played[i]) > most ? abs(played[i]) : most;
	}
	return most;
}

static unsigned
play(unsigned ms)
{
	unsigned quiet = 0;

	for (unsigned i = 0; i < ms; i++) {
		quiet = haptic_wave_ms(&w, played + i * WAVE_PER_MS);
	}
	return quiet;
}

int
main(void)
{
	double worst = 0;
	unsigned ups = 0;

	for (uint32_t i = 0; i < 1024; i++) {
		double off = fabs(haptic_wave_sine(i << 22) - 127 * sin(2 * 3.14159265358979 * i / 1024));

		worst = off > worst ? off : worst;
	}
	check("the sine is one", worst < 1.6);
	check("full strength, silence, in between", haptic_wave_level(32768) == 127 && haptic_wave_level(0) == 0 &&
	    haptic_wave_level(2500) >= 22 && haptic_wave_level(2500) <= 26);

	haptic_wave_init(&w, 170, 21);
	for (unsigned i = 0; i < 9; i++) {
		haptic_wave_put(&w, 0);
	}
	check("silence is nothing to play", !haptic_wave_waiting(&w));
	for (unsigned i = 0; i < 10; i++) {
		haptic_wave_put(&w, 32767);
	}
	for (unsigned i = 0; i < 60; i++) {
		haptic_wave_put(&w, 0);
	}
	check("a tap is, and without the silence before it", haptic_wave_waiting(&w) && w.head - w.tail == 70);
	check("then quiet", play(100) > 70);
	check("full strength from its first half wave, and never more", peak_ms(0, 3) >= 125 && peak_ms(0, 100) <= 127);
	for (int q = 6; q <= 18; q += 6) {
		/* OnePlus's own clicks shake it by 1.4 (weak) to 2.6 of what full voltage would hold it at, for 12 to 28 ms */
		double lasts, most = shake(100, q, &lasts, played);

		printf("  quality factor %2d: shakes by %.2f, for %.0f ms\n", q, most, lasts);
		check("as strong as OnePlus's strongest click, and as soon over", most > 2.2 && most < 4 && lasts < 35);
	}
	haptic_wave_init(&w, 170, 21);
	for (unsigned i = 0; i < 600; i++) {
		haptic_wave_put(&w, 30000);
	}
	haptic_wave_waiting(&w);
	play(600);
	printf("  a long one: %d in its first 20 ms, %d until 30, %d from 30, %d from 300\n", peak_ms(0, 20), peak_ms(20, 30), peak_ms(30, 600), peak_ms(300, 600));
	check("a long one: strong at first, then what the motor bears", peak_ms(0, 20) > 115 && peak_ms(30, 600) <= 21 &&
	    peak_ms(300, 600) >= 20);
	for (unsigned i = 24 * WAVE_PER_MS + 1; i < 524 * WAVE_PER_MS; i++) {
		ups += played[i - 1] < 0 && played[i] >= 0;
	}
	check("at the motor's pitch", ups >= 84 && ups <= 86);

	check("late samples: it goes on, for so long and no longer", (play(200), peak_ms(WAVE_HOLD_MS - 10, WAVE_HOLD_MS) >= 19) &&
	    peak_ms(WAVE_HOLD_MS + 15, 200) == 0);

	{
		/* taps one after another, 10 ms in every 30: never more of the overdrive than earned */
		unsigned strong = 0;

		haptic_wave_init(&w, 170, 21);
		for (unsigned i = 0; i < 900; i++) {
			haptic_wave_put(&w, i % 30 < 10 ? 32767 : 0);
		}
		haptic_wave_waiting(&w);
		play(900);
		for (unsigned i = 0; i < 900; i++) {
			strong += peak_ms(i, i + 1) > 21;
		}
		printf("  a rattle: %u ms of 900 above what the motor bears\n", strong);
		check("a rattle is held back", strong > 20 && strong <= (900 + 20 * WAVE_EARN) / (WAVE_EARN + 1) * 5 / 4);
	}

	/* as the audio server writes: silence, a tap, all of it played, then its silence only */
	haptic_wave_init(&w, 170, 21);
	check("silence at rest is not kept", !haptic_wave_hear(&w, 0) && !haptic_wave_hear(&w, 100) && w.head == 0);
	for (unsigned i = 0; i < 8; i++) {
		haptic_wave_hear(&w, 20000);
	}
	play(8);
	check("a tap played before its end has come", w.head == w.tail && !haptic_wave_more(&w));
	haptic_wave_hear(&w, 0);
	check("its end is heard, and it does not go on", w.head - w.tail == 1 && play(40) > 20);
	for (unsigned i = 0; i < 60; i++) {
		haptic_wave_hear(&w, i >= 1 && i < 50 ? 0 : 20000);
	}
	play(20);
	check("a pause between two taps is a pause", haptic_wave_more(&w) && w.head - w.tail == 40 && (play(32), 1) &&
	    peak_ms(0, 26) == 0 && peak_ms(28, 32) > 60);

	haptic_wave_init(&w, 170, 21);
	for (unsigned i = 0; i < WAVE_POINTS; i++) {
		haptic_wave_put(&w, 1000);
	}
	check("a full row takes no more", !haptic_wave_put(&w, 1000));
	return wrong != 0;
}
