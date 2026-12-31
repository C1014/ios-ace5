/*
 * What a motor that takes samples (haptic_pm8550b.c) is given for a waveform of Darwin's: the motor's own pitch, as strong as
 * Darwin's waveform is at that moment. A linear resonant actuator moves well only near its resonance, and Darwin's waveforms are
 * made for Apple's, so of theirs only the strength is followed. Whole numbers only; tested by workbench/haptic_wave_test.c.
 *
 * In:  one point a millisecond, the peak of Darwin's samples in it (haptic_wave_put()), 0 for silence.
 * Out: WAVE_PER_MS signed samples a millisecond (haptic_wave_ms()), 127 being the voltage a short tap is allowed.
 *
 *   strength   strength^0.65 of the largest peak of this and the next WAVE_AHEAD ms (a wave passes through zero between its peaks,
 *              and a tap is to begin at its full strength): how far the motor is wanted to swing
 *   the swing  what has been given the motor so far, less what it loses by itself (WAVE_LOSES_MS): it is pushed until it swings as
 *              far as wanted, and once nothing is wanted pushed the other way until it rests -- it would ring for 50 ms and more
 *              otherwise. The strongest is WAVE_SWING_MS of full voltage, what OnePlus's own strong key click comes to
 *   overdrive  above the level the motor bears for any time (`steady') only for WAVE_OVERDRIVE_MS, earned again
 *              while nothing is wanted, WAVE_EARN times slower than spent
 */
#ifndef BOARD_HAPTIC_WAVE_H
#define BOARD_HAPTIC_WAVE_H

#include <stdint.h>

#include "haptic_feel.h"

#define WAVE_RATE               24000u
#define WAVE_PER_MS             (WAVE_RATE / 1000)
#define WAVE_POINTS             1024u           /* a power of two: a second of Darwin's */
#define WAVE_AHEAD              4u
#define WAVE_SILENT             256u            /* of 32768: peaks no larger are silence */
#define WAVE_OVERDRIVE_MS       20u             /* what Android's own clicks last (13 to 21 ms) */
#define WAVE_EARN               5u
#define WAVE_LOSES_MS           22              /* its swing falls to a third in this time: a quality factor of about 12 */
#define WAVE_SWING_MS           6
#define WAVE_FULL               (127 * 256)     /* a swing: a millisecond of full voltage */
#define WAVE_HOLD_MS            100u            /* Darwin's next samples may be so late before the waveform is taken to be over */

struct haptic_wave {
	volatile unsigned head, tail;           /* points written, points played */
	uint16_t points[WAVE_POINTS];
	unsigned steady;                        /* of 127: the most for any length of time */
	unsigned hz;                            /* the motor's resonance */
	uint32_t phase;
	unsigned overdrive;                     /* WAVE_EARN for each ms of it left */
	unsigned wanted;                        /* of 127: the swing asked for */
	int swing;                              /* ... and the one it has, WAVE_FULL for each ms of full voltage */
	int push;                               /* of 127, against the swing if negative: the voltage now */
	unsigned held;                          /* ms played without a point from Darwin */
	unsigned quiet;                         /* ms of nothing in a row */
};

static inline void
haptic_wave_init(struct haptic_wave *w, unsigned hz, unsigned steady)
{
	*w = (struct haptic_wave){ .steady = steady, .hz = hz, .overdrive = WAVE_OVERDRIVE_MS * WAVE_EARN };
}

/* false: there is no room (nobody plays): the point is dropped */
static inline int
haptic_wave_put(struct haptic_wave *w, unsigned peak)
{
	unsigned head = w->head;

	if (head - w->tail >= WAVE_POINTS) {
		return 0;
	}
	w->points[head % WAVE_POINTS] = (uint16_t)(peak <= WAVE_SILENT ? 0 : peak > 65535 ? 65535 : peak);
	__atomic_store_n(&w->head, head + 1, __ATOMIC_RELEASE);
	return 1;
}

/*
 * Darwin's next millisecond, as it writes it: silence is kept only where it means something -- the end of a waveform, or the pause
 * to one that may follow while the motor is still at it. Is it something to be felt?
 */
static inline int
haptic_wave_hear(struct haptic_wave *w, unsigned peak)
{
	unsigned head = w->head;

	if (peak > WAVE_SILENT || head != w->tail || (head != 0 && w->points[(head - 1) % WAVE_POINTS] != 0)) {
		(void)haptic_wave_put(w, peak);
	}
	return peak > WAVE_SILENT;
}

/* While it plays: is there more to be felt, now or after a pause? */
static inline int
haptic_wave_more(const struct haptic_wave *w)
{
	unsigned head = __atomic_load_n(&w->head, __ATOMIC_ACQUIRE);

	for (unsigned at = w->tail; at != head; at++) {
		if (w->points[at % WAVE_POINTS] != 0) {
			return 1;
		}
	}
	return 0;
}

/* Before a start: the silence at the front dropped. Is there anything to play? */
static inline int
haptic_wave_waiting(struct haptic_wave *w)
{
	unsigned head = __atomic_load_n(&w->head, __ATOMIC_ACQUIRE);

	while (w->tail != head && w->points[w->tail % WAVE_POINTS] == 0) {
		w->tail++;
	}
	return w->tail != head;
}

/* strength^0.65 of a peak, of 127 */
static inline unsigned
haptic_wave_level(unsigned peak)
{
	uint32_t level = 127u << 16;

	if (peak == 0) {
		return 0;
	}
	for (unsigned quarter_db = feel_attenuation(peak); quarter_db > 0; quarter_db--) {
		level = (uint32_t)(((uint64_t)level * 63676) >> 16);    /* 10^(-1/80) */
	}
	return (level + 0x8000) >> 16;
}

/* a sine, of 127; the phase's upper bits are the place in it (Bhaskara's approximation, within 0.2 %) */
static inline int
haptic_wave_sine(uint32_t phase)
{
	uint32_t x = (phase >> 16) & 0x7fff;                    /* 0 .. 32767: half a turn */
	uint64_t p = (uint64_t)x * (32768 - x);                 /* 0 .. 2^28 */
	int s = (int)((127ull * 16 * p) / ((5ull << 30) - 4 * p));

	return (phase >> 31) ? -s : s;
}

/* The next millisecond. How many ms of nothing there have been with it (0: something is played). */
static inline unsigned
haptic_wave_ms(struct haptic_wave *w, int8_t out[WAVE_PER_MS])
{
	unsigned head = __atomic_load_n(&w->head, __ATOMIC_ACQUIRE), ready = head - w->tail, peak = 0;
	uint32_t step = (uint32_t)(((uint64_t)w->hz << 32) / WAVE_RATE);
	int from = w->push, most = 127, push, missing;

	if (ready != 0) {
		for (unsigned i = 0; i < ready && i < WAVE_AHEAD; i++) {
			unsigned p = w->points[(w->tail + i) % WAVE_POINTS];

			peak = p > peak ? p : peak;
		}
		w->tail++;
		w->held = 0;
		w->wanted = haptic_wave_level(peak);
	} else if (++w->held > WAVE_HOLD_MS) {
		w->wanted = 0;                  /* (until then it goes on as it was: Darwin's samples are late, or over) */
	}
	if (w->wanted == 0 && w->swing < WAVE_FULL / 8) {
		w->swing = w->push = 0;
		if (from == 0) {
			for (unsigned i = 0; i < WAVE_PER_MS; i++) {
				out[i] = 0;
			}
			if (w->overdrive < WAVE_OVERDRIVE_MS * WAVE_EARN) {
				w->overdrive++;
			}
			return ++w->quiet;
		}
	} else if (w->swing == 0 && from == 0) {
		w->phase = 0;
	}
	w->quiet = 0;

	/* what the swing lacks, in two milliseconds, and what it loses meanwhile */
	missing = (int)w->wanted * 256 * WAVE_SWING_MS - w->swing;
	push = missing / (2 * 256) + (w->wanted != 0 ? w->swing / (256 * WAVE_LOSES_MS) : 0);
	if (w->overdrive < WAVE_EARN) {
		most = (int)w->steady;
	}
	push = push > most ? most : push < -most ? -most : push;
	if (w->swing == 0 && w->wanted == 0) {
		push = 0;
	}
	if (push > (int)w->steady || push < -(int)w->steady) {
		w->overdrive = w->overdrive >= WAVE_EARN ? w->overdrive - WAVE_EARN : 0;
	} else if (w->wanted == 0 && w->overdrive < WAVE_OVERDRIVE_MS * WAVE_EARN) {
		w->overdrive++;                 /* (not while it vibrates: a long one would burst again and again) */
	}
	if (from == 0 && w->swing == 0) {
		from = push;                    /* (at once: a tap) */
	}
	for (unsigned i = 0; i < WAVE_PER_MS; i++) {
		int level = from + (push - from) * (int)i / (int)WAVE_PER_MS;

		out[i] = (int8_t)(haptic_wave_sine(w->phase) * level / 127);
		w->phase += step;
	}
	w->push = push;
	w->swing += (from + push) * 128 - w->swing / WAVE_LOSES_MS;
	w->swing = w->swing < 0 ? 0 : w->swing;
	return 0;
}

#endif /* BOARD_HAPTIC_WAVE_H */
