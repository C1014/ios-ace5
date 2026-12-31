/*
 * A sweep of the main camera's lens, frame by frame (camera_sm8650.c stream_frames(), HAKIOS_CAMERA_SWEEP): when the lens is sent on, and
 * which place a frame shows. What a frame shows is late: from a move on, two more frames still show the place before (OnePlus Ace 5,
 * 2026-12-30: one target found at 526 with the lens going out and at 395 coming back, 64 to either side). So a place lasts two frames, the
 * first of them spoilt by the move before it, and the second is told with the place BEFORE the one the lens was last sent to.
 * Plain C: workbench/lens_sweep_test.c.
 */
#ifndef HAKIOS_LENS_SWEEP_H
#define HAKIOS_LENS_SWEEP_H

#include <stdbool.h>
#include <stdint.h>

#define LENS_SWEEP_FRAMES       90u             /* longer than any search: then it ends by itself */

struct lens_sweep {
	bool            on, over;
	bool            told;           /* the lens has been sent on once: `seen' is what the clean frames show */
	bool            last;           /* the last place is being shown */
	uint32_t        at, to, step;   /* where the lens was sent, where to in the end */
	uint32_t        seen;
	uint32_t        spoilt, frames;
};

static inline void
lens_sweep_start(struct lens_sweep *s, uint32_t from, uint32_t to, uint32_t step)
{
	*s = (struct lens_sweep){ .on = true, .at = from, .to = to, .step = step, .seen = from };
	s->spoilt = 4;          /* (the frame being taken, those before the new exposure comes, and the lens on its way to the start) */
}

/* of the frame just taken: 0 no sweep, 1 not to be measured, 2 it shows `seen' and stood still */
static inline uint32_t
lens_sweep_says(const struct lens_sweep *s)
{
	return !s->on ? 0 : s->spoilt != 0 || !s->told ? 1 : 2;
}

/* after each frame; true: the lens is to go to `at' now */
static inline bool
lens_sweep_next(struct lens_sweep *s)
{
	bool move = false;

	if (!s->on) {
		return false;
	}
	if (s->spoilt != 0) {
		s->spoilt--;
	} else if (s->at != s->to) {
		s->seen = s->at;
		s->at = s->at < s->to ? (s->to - s->at < s->step ? s->to : s->at + s->step) :
		    (s->at - s->to < s->step ? s->to : s->at - s->step);
		s->told = true;
		s->spoilt = 1;
		move = true;
	} else if (!s->last) {
		s->seen = s->at;        /* (the last place: two frames on, as after a move) */
		s->told = s->last = true;
		s->spoilt = 1;
	}
	s->over = ++s->frames >= LENS_SWEEP_FRAMES;
	return move;
}

#endif /* HAKIOS_LENS_SWEEP_H */
