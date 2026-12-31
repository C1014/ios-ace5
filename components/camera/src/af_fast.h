/*
 * The quick search of the main camera's focus (camera_device.c, 2026-12-30): what a sweep of the lens has shown, and where the picture is
 * sharpest. The kernel moves the lens from frame to frame (HAKIOS_CAMERA_SWEEP) and says which frames it stood still for; here each of those is
 * one place and its sharpness. Two places well under the sharpest, once it has risen to it, end it, and the sharpest place itself lies between the places
 * measured: the top of the parabola through the logarithms of those near it (the curve of a lens is near a bell's there), so
 * no second, finer search. Plain C: workbench/af_fast_test.c.
 */
#ifndef HAKIOS_AF_FAST_H
#define HAKIOS_AF_FAST_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#define AF_FAST_STEP    64
#define AF_FAST_MOST    16
#define AF_FAST_PLAIN   0.004f          /* under this there is little to see (a plain wall, a white page on a screen): then only a clear curve counts */
#define AF_FAST_NO_HILL 0.3f            /* rougher than this (af_fast_rough()) is noise: a dark ceiling 0.35 to 2.1, what can be focused on at most 0.11 */
#define AF_FAST_ENOUGH  6               /* ... and that is not told from fewer places */

struct af_fast {
	unsigned        count, best, worse;
	uint32_t        at[AF_FAST_MOST];
	float           sharpness[AF_FAST_MOST];
	bool            past;           /* the sharpest has been passed */
};

/* one more place; true: enough seen */
static inline bool
af_fast_add(struct af_fast *s, uint32_t at, float sharpness)
{
	if (s->count == AF_FAST_MOST) {
		return true;
	}
	s->at[s->count] = at;
	s->sharpness[s->count] = sharpness;
	if (s->count == 0 || sharpness > s->sharpness[s->best]) {
		s->best = s->count;
		s->worse = 0;
	} else if (sharpness < 0.8f * s->sharpness[s->best]) {
		s->worse++;
	}
	s->count++;
	/* passed only when it had risen to it: at the foot of the curve the first place may be the sharpest by a hair (12-30, 17:58:05) */
	{
		float before = INFINITY;

		for (unsigned i = 0; i < s->best; i++) {
			before = fminf(before, s->sharpness[i]);
		}
		s->past = s->worse >= 2 && s->sharpness[s->best] > 1.5f * before &&
		    (s->sharpness[s->best] >= AF_FAST_PLAIN || s->count >= AF_FAST_ENOUGH);
	}
	return s->past || s->count == AF_FAST_MOST;
}

/* how far from one hill it is: all that falls before the sharpest and rises after it, as a part of the hill's height (0: a lens's curve) */
static inline float
af_fast_rough(const struct af_fast *s)
{
	float least = INFINITY, wrong = 0;

	for (unsigned i = 0; i < s->count; i++) {
		least = fminf(least, s->sharpness[i]);
		if (i > 0) {
			float up = s->sharpness[i] - s->sharpness[i - 1];

			wrong += i <= s->best ? fmaxf(-up, 0) : fmaxf(up, 0);
		}
	}
	return s->count > 0 && s->sharpness[s->best] > least ? wrong / (s->sharpness[s->best] - least) : 0;
}

/*
 * Worth a second sweep, from the other end: something is there, but the places do not make one hill (a screen's flicker, a hand that moved;
 * 12-30, a laptop's screen: 0.064 0.048 0.060 0.054 0.056)
 */
static inline bool
af_fast_doubtful(const struct af_fast *s)
{
	float least = INFINITY;

	for (unsigned i = 0; i < s->count; i++) {
		least = fminf(least, s->sharpness[i]);
	}
	return s->count >= 3 && s->sharpness[s->best] >= 0.0005f && s->sharpness[s->best] > 1.5f * least && af_fast_rough(s) > 0.15f;
}

/* the two sweeps as one, by place: the mean where both were, and each place then evened out with its neighbours */
static inline void
af_fast_join(struct af_fast *s, const struct af_fast *other)
{
	struct af_fast both = { 0 };
	float even[AF_FAST_MOST];

	for (uint32_t at = 0; both.count < AF_FAST_MOST;) {
		uint32_t next = UINT32_MAX;
		float sum = 0;
		unsigned n = 0;

		for (unsigned i = 0; i < s->count; i++) {
			next = s->at[i] >= at && s->at[i] < next ? s->at[i] : next;
		}
		for (unsigned i = 0; i < other->count; i++) {
			next = other->at[i] >= at && other->at[i] < next ? other->at[i] : next;
		}
		if (next == UINT32_MAX) {
			break;
		}
		for (unsigned i = 0; i < s->count; i++) {
			if (s->at[i] == next) {
				sum += s->sharpness[i];
				n++;
			}
		}
		for (unsigned i = 0; i < other->count; i++) {
			if (other->at[i] == next) {
				sum += other->sharpness[i];
				n++;
			}
		}
		both.at[both.count] = next;
		both.sharpness[both.count++] = sum / n;
		at = next + 1;
	}
	for (unsigned i = 0; i < both.count; i++) {
		float before = both.sharpness[i > 0 ? i - 1 : i], after = both.sharpness[i + 1 < both.count ? i + 1 : i];

		even[i] = (before + 2 * both.sharpness[i] + after) / 4;
	}
	for (unsigned i = 0; i < both.count; i++) {
		both.sharpness[i] = even[i];
		both.best = even[i] > even[both.best] ? i : both.best;
	}
	*s = both;
}

/* the sharpest place; false: as sharp here as there, nothing to focus on (a wall, the dark, a light burnt out) */
static inline bool
af_fast_result(const struct af_fast *s, uint32_t *place)
{
	float least = INFINITY;

	if (s->count < 3) {
		return false;
	}
	for (unsigned i = 0; i < s->count; i++) {
		least = fminf(least, s->sharpness[i]);
	}
	if ((!s->past && s->sharpness[s->best] < 1.25f * least) || af_fast_rough(s) > AF_FAST_NO_HILL) {
		return false;
	}
	/* little to see, but a hill all the same (12-30, a laptop's screen: 0.0002 at the ends, 0.0022 where it is sharp) */
	if (s->sharpness[s->best] < AF_FAST_PLAIN && (s->count < AF_FAST_ENOUGH || s->sharpness[s->best] < 0.0005f ||
	    s->sharpness[s->best] < 2.5f * least)) {
		return false;
	}
	*place = s->at[s->best];
	if (s->best == 0 || s->best == s->count - 1) {
		return true;                    /* (at an end of the way: that is as near as it is known) */
	}
	/* a parabola through the logarithms of all places near the top, the sharper the weightier (least squares; x in steps from the best) */
	{
		double m[5] = { 0 }, r[3] = { 0 }, step = (double)s->at[s->best + 1] - (double)s->at[s->best], det, bend, slope;

		for (unsigned i = 0; i < s->count; i++) {
			double x = ((double)s->at[i] - (double)s->at[s->best]) / step, w, y;

			if (s->sharpness[i] < least + 0.4f * (s->sharpness[s->best] - least) && (i + 1 < s->best || i > s->best + 1)) {
				/* (the foot of the curve: what is sharp at every place) */
				continue;
			}
			w = (double)s->sharpness[i] * s->sharpness[i];
			y = log(fmax(s->sharpness[i], 1e-6));
			for (unsigned k = 0; k < 5; k++, w *= x) {
				m[k] += w;
				if (k < 3) {
					r[k] += w * y;
				}
			}
		}
		det = m[0] * (m[2] * m[4] - m[3] * m[3]) - m[1] * (m[1] * m[4] - m[2] * m[3]) + m[2] * (m[1] * m[3] - m[2] * m[2]);
		if (fabs(det) < 1e-30) {
			return true;
		}
		slope = (m[0] * (r[1] * m[4] - r[2] * m[3]) - r[0] * (m[1] * m[4] - m[2] * m[3]) + m[2] * (m[1] * r[2] - m[2] * r[1])) / det;
		bend = (m[0] * (m[2] * r[2] - m[3] * r[1]) - m[1] * (m[1] * r[2] - m[2] * r[1]) + r[0] * (m[1] * m[3] - m[2] * m[2])) / det;
		if (bend < -1e-4) {
			double top = -slope / (2 * bend);

			*place = (uint32_t)lround((double)s->at[s->best] + (top < -1 ? -1 : top > 1 ? 1 : top) * step);
		}
	}
	return true;
}

#endif /* HAKIOS_AF_FAST_H */
