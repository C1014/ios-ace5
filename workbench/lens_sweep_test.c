/* The lens's sweep in the kernel (drivers/board/lens_sweep.h) with the library's search (components/camera/src/af_fast.h) on a camera whose
 * frames show the lens late, as the phone's do. */
#include <stdio.h>
#include <stdlib.h>

#include "af_fast.h"
#include "lens_sweep.h"

static int checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	printf(__VA_ARGS__); printf("\n"); } } while (0)

/* one search as camera_device.c's af_fast_frame() makes it; LATE: how many frames after a move the first one shows it. The places measured */
static unsigned
search(uint32_t was, uint32_t from, uint32_t to, double peak, unsigned late, uint32_t *place, unsigned *wrong)
{
	struct lens_sweep w = { 0 };
	struct af_fast s = { 0 };
	uint32_t lens[LENS_SWEEP_FRAMES + 8] = { 0 };           /* lens[i]: where it was sent by the end of frame i */
	unsigned i = 0;

	*wrong = 0;
	for (; i < 4; i++) {
		lens[i] = was;
	}
	lens_sweep_start(&w, from, to, AF_FAST_STEP);
	lens[i - 1] = from;
	for (; i < LENS_SWEEP_FRAMES; i++) {
		uint32_t shown = lens[i - late];

		lens[i] = lens[i - 1];
		if (lens_sweep_says(&w) == 2) {
			if (s.count > 0 && s.at[s.count - 1] == w.seen) {
				break;                                  /* (the library: the lens is at the end of its way) */
			}
			*wrong += shown != w.seen;
			if (af_fast_add(&s, w.seen, (float)(0.03 + 0.3 * exp(-(shown - peak) * (shown - peak) / (2 * 70 * 70))))) {
				break;
			}
		}
		if (lens_sweep_next(&w)) {
			lens[i] = w.at;
		}
	}
	CHECK(i < LENS_SWEEP_FRAMES - 8, "a search of %u frames", i);
	if (!af_fast_result(&s, place)) {
		*place = 0;
	}
	return s.count;
}

int
main(void)
{
	uint32_t out, back;
	unsigned wrong, n;

	for (double peak = 100; peak <= 690; peak += 10) {
		n = search(400, 32, 736, peak, 3, &out, &wrong);
		CHECK(n >= 3 && wrong == 0, "out, peak %g: %u places, %u told wrong", peak, n, wrong);
		n = search(400, 736, 32, peak, 3, &back, &wrong);
		CHECK(n >= 3 && wrong == 0, "back, peak %g: %u places, %u told wrong", peak, n, wrong);
		CHECK(fabs((double)out - peak) < 25 && fabs((double)back - peak) < 25, "peak %g: %u going out, %u coming back", peak, out, back);
	}
	/* nothing to see: every place is looked at once, both ends too, and the search ends */
	{
		struct lens_sweep w;
		uint32_t seen[32];

		n = 0;
		lens_sweep_start(&w, 736, 32, 64);
		for (unsigned i = 0; i < LENS_SWEEP_FRAMES && n < 32; i++) {
			if (lens_sweep_says(&w) == 2 && (n == 0 || seen[n - 1] != w.seen)) {
				seen[n++] = w.seen;
			}
			(void)lens_sweep_next(&w);
		}
		CHECK(n == 12 && seen[0] == 736 && seen[11] == 32 && w.over, "%u places, %u to %u", n, seen[0], n ? seen[n - 1] : 0);
	}
	printf("lens_sweep_test: %d checks, %d failed\n", checks, failures);
	return failures != 0;
}
