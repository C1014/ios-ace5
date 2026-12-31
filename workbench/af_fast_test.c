/* The quick focus search's arithmetic (components/camera/src/af_fast.h). */
#include <stdio.h>
#include <stdlib.h>

#include "af_fast.h"

static int checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	printf(__VA_ARGS__); printf("\n"); } } while (0)

/* sweeps of the phone of 2026-12-29, 48 apart from 768 down: what was sharp, by the fine search that followed */
static const float real[][14] = {
	{ 0.0358f, 0.0431f, 0.0561f, 0.0769f, 0.1212f, 0.2078f, 0.3232f, 0.3127f, 0.2111f, 0.1230f },
	{ 0.1318f, 0.1291f, 0.1362f, 0.1480f, 0.1634f, 0.1620f, 0.1258f, 0.1188f },
	{ 0.8167f, 0.8153f, 0.7852f, 0.8067f, 0.7517f, 0.7357f, 0.7171f, 0.7004f, 0.6657f, 0.6817f },
};

/* a lens's curve: a bell on a floor, its top at PEAK */
static float
curve(double at, double peak, double width)
{
	return (float)(0.03 + 0.3 * exp(-(at - peak) * (at - peak) / (2 * width * width)));
}

static float
noise(double part)
{
	return (float)(1 + part * (2.0 * rand() / RAND_MAX - 1));
}

int
main(void)
{
	struct af_fast s = { 0 };
	uint32_t place = 0;
	unsigned worst = 0, places = 0, runs = 0, wide = 0;

	for (unsigned i = 0; i < 10 && !af_fast_add(&s, 768 - 48 * i, real[0][i]); i++) {
	}
	CHECK(af_fast_result(&s, &place) && place >= 440 && place <= 480, "the fine search said 468, here %u", place);
	s = (struct af_fast){ 0 };
	for (unsigned i = 0; i < 8 && !af_fast_add(&s, 768 - 48 * i, real[1][i]); i++) {
	}
	CHECK(af_fast_result(&s, &place) && place >= 530 && place <= 590, "the fine search said 576, here %u", place);
	s = (struct af_fast){ 0 };
	for (unsigned i = 0; i < 10 && !af_fast_add(&s, 768 - 48 * i, real[2][i]); i++) {
	}
	CHECK(!af_fast_result(&s, &place), "noise alone, taken for %u", place);

	/* (2026-12-30, on the phone) falling at first, by noise, far from the sharpest: not the end of it; and a whole search of the same minute */
	s = (struct af_fast){ 0 };
	CHECK(!af_fast_add(&s, 736, 0.0019f) && !af_fast_add(&s, 672, 0.0013f) && !af_fast_add(&s, 608, 0.0010f), "given up after three places");
	{
		static const float seen[] = { 0.0342f, 0.0307f, 0.0270f, 0.0339f, 0.0545f, 0.0943f, 0.0926f, 0.0573f, 0.0375f };

		s = (struct af_fast){ 0 };
		for (unsigned i = 0; i < 9 && !af_fast_add(&s, 736 - 64 * i, seen[i]); i++) {
		}
		CHECK(af_fast_result(&s, &place) && place > 370 && place < 400, "at %u", place);
	}

	/* (2026-12-30) the user's taps on a laptop's screen, from 736 down, that found nothing or the wrong place */
	{
		static const struct { float seen[9]; unsigned n; uint32_t from, to; bool doubtful; } laptop[] = {
			{ { 0.0002f, 0.0002f, 0.0003f, 0.0005f, 0.0012f, 0.0022f, 0.0013f, 0.0005f }, 8, 400, 432, false },
			{ { 0.0002f, 0.0002f, 0.0002f, 0.0003f, 0.0007f, 0.0008f, 0.0005f, 0.0003f }, 8, 416, 470, false },
			{ { 0.0002f, 0.0003f, 0.0007f, 0.0022f, 0.0057f, 0.0055f, 0.0016f, 0.0002f }, 8, 430, 470, false },
			{ { 0.0002f, 0.0002f, 0.0002f, 0.0005f, 0.0022f, 0.0007f, 0.0015f }, 7, 352, 500, true },
			{ { 0.0417f, 0.0458f, 0.0418f, 0.0642f, 0.0477f, 0.0604f, 0.0535f, 0.0560f, 0.0359f }, 9, 288, 544, true },
			{ { 0.1409f, 0.2445f, 0.2494f, 0.2159f, 0.3086f, 0.1756f, 0.1411f }, 7, 416, 640, true },
			/* a plain wall: nothing, and at once */
			{ { 0.0004f, 0.0004f, 0.0004f, 0.0004f, 0.0005f, 0.0004f, 0.0004f, 0.0004f, 0.0004f }, 9, 0, 0, false },
		};

		for (unsigned k = 0; k < sizeof(laptop) / sizeof(laptop[0]); k++) {
			struct af_fast first;
			bool found;

			s = (struct af_fast){ 0 };
			for (unsigned i = 0; i < laptop[k].n && !af_fast_add(&s, 736 - 64 * i, laptop[k].seen[i]); i++) {
			}
			CHECK(af_fast_doubtful(&s) == laptop[k].doubtful, "%u: rough %.2f", k, af_fast_rough(&s));
			if (laptop[k].doubtful) {
				first = s;                      /* (the same once more, for want of another) */
				af_fast_join(&s, &first);
				CHECK(s.count == first.count && s.at[0] < s.at[1], "%u: joined to %u places", k, s.count);
			}
			found = af_fast_result(&s, &place);
			CHECK(found == (laptop[k].to != 0) && (!found || (place >= laptop[k].from && place <= laptop[k].to)), "%u: %s %u", k, found ? "at" : "nothing,", place);
		}
	}
	/* (2026-12-30, 18:49) a dark ceiling, nothing but the sensor's noise at a high gain: both sweeps, and nothing to focus on */
	{
		static const struct { unsigned n, m; float down[12], up[12]; } ceiling[] = {
			{ 12, 12, { .1491f, .2206f, .1686f, .2109f, .1740f, .1719f, .2035f, .1808f, .1281f, .1743f, .1794f, .1583f },
			    { .2134f, .2016f, .1557f, .1300f, .1303f, .1229f, .1710f, .2123f, .2197f, .2475f, .2513f, .1795f } },
			{ 11, 5, { .2226f, .2127f, .1598f, .1593f, .1109f, .1792f, .1295f, .2372f, .1021f, .1901f, .1807f },
			    { .1441f, .1459f, .2245f, .1238f, .1711f } },
			{ 12, 12, { .1694f, .2042f, .1969f, .1655f, .2063f, .1460f, .1811f, .1266f, .1254f, .1928f, .1132f, .1688f },
			    { .1324f, .1500f, .1182f, .1497f, .0722f, .1458f, .1418f, .1600f, .1535f, .1849f, .2172f, .1520f } },
			{ 12, 0, { .1697f, .1552f, .2043f, .2038f, .1976f, .1712f, .2026f, .1744f, .1677f, .2100f, .2042f, .1658f }, { 0 } },
			{ 12, 9, { .1753f, .1896f, .2557f, .1803f, .1673f, .1655f, .1644f, .0921f, .2153f, .1008f, .1527f, .2223f },
			    { .1369f, .1476f, .1091f, .1501f, .1148f, .1326f, .2296f, .1660f, .1322f } },
		};

		for (unsigned k = 0; k < sizeof(ceiling) / sizeof(ceiling[0]); k++) {
			struct af_fast a = { 0 }, b = { 0 };

			for (unsigned i = 0; i < ceiling[k].n; i++) {
				(void)af_fast_add(&a, 736 - 64 * i, ceiling[k].down[i]);
			}
			for (unsigned i = 0; i < ceiling[k].m; i++) {
				(void)af_fast_add(&b, 32 + 64 * i, ceiling[k].up[i]);
			}
			if (ceiling[k].m != 0) {
				CHECK(af_fast_doubtful(&a), "%u: rough %.2f", k, af_fast_rough(&a));
				af_fast_join(&a, &b);
			}
			CHECK(!af_fast_result(&a, &place), "%u: the ceiling taken for %u (rough %.2f)", k, place, af_fast_rough(&a));
		}
	}
	/* the dark: noise alone, small and wild, is seldom taken for a hill; and flicker over a real one is evened out by the second sweep */
	{
		unsigned taken = 0, once = 0, twice = 0;

		srand(11);
		for (unsigned k = 0; k < 2000; k++) {
			struct af_fast a = { 0 }, b = { 0 };

			for (unsigned i = 0; i < 12 && !af_fast_add(&a, 736 - 64 * i, 0.002f * rand() / RAND_MAX); i++) {
			}
			for (unsigned i = 0; i < 12 && !af_fast_add(&b, 32 + 64 * i, 0.002f * rand() / RAND_MAX); i++) {
			}
			if (af_fast_doubtful(&a)) {
				af_fast_join(&a, &b);
			}
			taken += af_fast_result(&a, &place);
			a = b = (struct af_fast){ 0 };
			for (unsigned i = 0; i < 12 && !af_fast_add(&a, 736 - 64 * i, curve(736 - 64 * i, 420, 70) * noise(0.4)); i++) {
			}
			for (unsigned i = 0; i < 12 && !af_fast_add(&b, 32 + 64 * i, curve(32 + 64 * i, 420, 70) * noise(0.4)); i++) {
			}
			once += !af_fast_result(&a, &place) || fabs(place - 420.0) > 50;
			if (af_fast_doubtful(&a)) {
				af_fast_join(&a, &b);
			}
			twice += !af_fast_result(&a, &place) || fabs(place - 420.0) > 50;
		}
		printf("af_fast_test: of 2000: noise taken for a hill %u; flicker, over 50 off: %u with one sweep, %u with the second where doubtful\n", taken, once, twice);
		CHECK(taken < 400, "noise taken for a hill %u times of 2000", taken);
		CHECK(twice <= once && twice < 200, "%u, %u", once, twice);
	}

	/* wherever the sharpest is, from either end, the measurements a twentieth off: within a sixth of a step or two */
	srand(7);
	for (int way = -1; way <= 1; way += 2) {
		for (double peak = 90; peak <= 700; peak += 7) {
			for (unsigned again = 0; again < 20; again++, runs++) {
				int at = way > 0 ? 32 : 736;
				bool enough = false;
				double off;

				s = (struct af_fast){ 0 };
				for (; at >= 32 && at <= 736 && !enough; at += way * AF_FAST_STEP) {
					enough = af_fast_add(&s, (uint32_t)at, curve(at, peak, 70) * noise(0.05));
				}
				places += s.count;
				if (!af_fast_result(&s, &place)) {
					CHECK(false, "nothing found for %g", peak);
					continue;
				}
				off = fabs(place - peak);
				worst = off > worst ? (unsigned)off : worst;
				wide += off > 15;
			}
		}
	}
	CHECK(worst <= 40 && wide * 50 < runs, "the furthest off: %u; over 15 off: %u of %u", worst, wide, runs);
	CHECK(places < runs * 9, "%u places in %u searches", places, runs);
	/* nothing seen, one place, a black picture */
	s = (struct af_fast){ 0 };
	CHECK(!af_fast_result(&s, &place), "nothing");
	for (unsigned i = 0; i < AF_FAST_MOST + 3; i++) {
		(void)af_fast_add(&s, 32 + 40 * i, 0);
	}
	CHECK(s.count == AF_FAST_MOST && !af_fast_result(&s, &place), "black");
	printf("af_fast_test: %d checks, %d failed (the furthest off %u of 1023, %.1f places a search)\n", checks, failures, worst, (double)places / runs);
	return failures != 0;
}
