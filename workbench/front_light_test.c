/* The front light sensor's colour (drivers/board/front_light.h). */
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>

#include "board/front_light.h"

static int checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	printf(__VA_ARGS__); printf("\n"); } } while (0)

int
main(void)
{
	/* the phone's readings of 2026-12-29 that came with a temperature of the hub's: kelvin, red, green, blue, clear */
	static const int seen[][5] = {
		{ 4264, 1720, 961, 584, 2904 }, { 4278, 1715, 961, 578, 2910 }, { 4445, 1709, 961, 595, 2910 }, { 4153, 1821, 1014, 617, 3041 },
		{ 3947, 2953, 1612, 977, 4837 }, { 4017, 2936, 1606, 977, 4837 }, { 3990, 2959, 1617, 993, 4843 }, { 3837, 3049, 1629, 1010, 4896 },
		{ 3861, 3144, 1688, 1043, 5068 }, { 3926, 3278, 1776, 1070, 5370 }, { 3882, 3301, 1752, 1059, 5376 }, { 3930, 3295, 1752, 1059, 5394 },
		{ 3814, 3559, 1905, 1157, 5744 },
	};

	for (unsigned i = 0; i < sizeof(seen) / sizeof(seen[0]); i++) {
		const int *s = seen[i];
		long long k = front_light_kelvin(FRONT_LIGHT_HUB_NONE, s[1] * 1000ll, s[2] * 1000ll, s[3] * 1000ll, s[4] * 1000ll);

		/* (the counts were kept without their fractions: some kelvin more than the 7) */
		CHECK(llabs(k / 1000 - s[0]) <= 20, "%d K by the hub, %lld by its counts", s[0], k / 1000);
		CHECK(front_light_kelvin(s[0] * 1000ll, s[1] * 1000ll, s[2] * 1000ll, s[3] * 1000ll, s[4] * 1000ll) == s[0] * 1000ll, "the hub's own is taken");
		/* a hundred times the light is the same colour: nothing runs over */
		if (s[4] * 20 <= 100000) {
			long long bright = front_light_kelvin(FRONT_LIGHT_HUB_NONE, s[1] * 20000ll, s[2] * 20000ll, s[3] * 20000ll, s[4] * 20000ll);

			CHECK(llabs(bright - k) < 5000, "%lld, twenty times brighter %lld", k, bright);
		}
	}
	/* less light than the hub needs, as in a room in the evening: told */
	CHECK(front_light_kelvin(FRONT_LIGHT_HUB_NONE, 661000, 492000, 283000, 1410000) > 3000000, "a dim room");
	/* the dark, and what is no light at all: not told */
	CHECK(front_light_kelvin(FRONT_LIGHT_HUB_NONE, 106000, 70000, 43000, 225000) == FRONT_LIGHT_UNKNOWN, "the screen's own light");
	CHECK(front_light_kelvin(FRONT_LIGHT_HUB_NONE, 0, 0, 0, 0) == FRONT_LIGHT_UNKNOWN, "dark");
	CHECK(front_light_kelvin(FRONT_LIGHT_HUB_NONE, 0, 0, 0, 5000000) != 0, "clear alone");
	CHECK(front_light_kelvin(0, -5, 1, 1, 5000000) == FRONT_LIGHT_UNKNOWN, "a count below nothing");
	CHECK(front_light_kelvin(FRONT_LIGHT_HUB_NONE, INT64_MAX, 1, 1, 5000000) == FRONT_LIGHT_UNKNOWN, "a count past all");
	/* whatever the counts, an answer in its range or none */
	srand(1);
	for (unsigned i = 0; i < 200000; i++) {
		long long c[4], k;

		for (unsigned j = 0; j < 4; j++) {
			c[j] = (long long)rand() % 100000001;
		}
		k = front_light_kelvin(FRONT_LIGHT_HUB_NONE, c[0], c[1], c[2], c[3]);
		if (k != FRONT_LIGHT_UNKNOWN && (k < 1700000 || k > 20000000)) {
			CHECK(false, "%lld of %lld %lld %lld %lld", k, c[0], c[1], c[2], c[3]);
			break;
		}
	}
	printf("front_light_test: %d checks, %d failed\n", checks, failures);
	return failures != 0;
}
