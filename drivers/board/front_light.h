/*
 * The colour of the light the front sensor sees (giuliac: a tcs3720 under the panel, the sensor hub's "wise_rgb"): the temperature in
 * thousandths of a kelvin, -1000 where it cannot be told. Integers only, nothing of the kernel's: workbench/front_light_test.c compiles it.
 *
 * The hub gives a temperature of its own, but only from some 25 lux on; below that it says 5300 K whatever the light. Its counts of red,
 * green, blue and clear are there in less light too. Made into X, Y and Z by the numbers of the phone's own sensor settings
 * (alsps_hw_tcs3720, matrix_1_cct_coef_Lir and _Hir: for light with little and with much infrared in it) they give the hub's temperature
 * to 7 K in each of the 13 readings of 12-29 in which it had one. Under some 6 lux most of the light is the screen's own: not told.
 */
#ifndef _HAKIOS_FRONT_LIGHT_H
#define _HAKIOS_FRONT_LIGHT_H

#include <stdint.h>

#define FRONT_LIGHT_UNKNOWN     (-1000)
#define FRONT_LIGHT_HUB_NONE    5300000         /* what the hub says when it does not know */
#define FRONT_LIGHT_CLEAR_LEAST 600000          /* thousandths of a count */

/* HUB: the hub's temperature; RED to CLEAR: its counts; all in thousandths */
static inline int64_t
front_light_kelvin(int64_t hub, int64_t red, int64_t green, int64_t blue, int64_t clear)
{
	static const int32_t little_ir[3][4] = {        /* billionths */
		{ -15266890, -10758922, -26650146, 29169947 }, { -15062099, 8373186, -27998458, 22531257 }, { -67129800, -84480878, 53750419, 65583773 } };
	static const int32_t much_ir[3][4] = {
		{ -5249072, 54324543, -42360906, 3664411 }, { -10050300, 55803503, -41587533, 6094215 }, { -33343377, 5815591, 35392699, 16906297 } };
	const int32_t (*m)[4];
	int64_t xyz[3], sum, den, n, n2, n3, kelvin;

	if (hub != FRONT_LIGHT_HUB_NONE && hub >= 1700000 && hub <= 20000000) {
		return hub;
	}
	if (clear < FRONT_LIGHT_CLEAR_LEAST || clear > 100000000 || red < 0 || green < 0 || blue < 0 || red > 100000000 || green > 100000000 ||
	    blue > 100000000) {
		return FRONT_LIGHT_UNKNOWN;
	}
	/* (the infrared's part is in all four: half of what the three have more than the clear one) */
	m = (red + green + blue - clear) / 2 * 10 > clear ? much_ir : little_ir;
	for (unsigned i = 0; i < 3; i++) {
		xyz[i] = (m[i][0] * red + m[i][1] * green + m[i][2] * blue + m[i][3] * clear) / 1000000;
	}
	sum = xyz[0] + xyz[1] + xyz[2];
	if (xyz[0] <= 0 || xyz[1] <= 0 || xyz[2] < 0) {
		return FRONT_LIGHT_UNKNOWN;
	}
	while (sum > 10000000) {                        /* (only their shares count: room for what follows) */
		xyz[0] /= 2, xyz[1] /= 2, xyz[2] /= 2;
		sum = xyz[0] + xyz[1] + xyz[2];
	}
	/* McCamy's formula (1992): n = (x - 0.3320) / (0.1858 - y), here in millionths */
	den = 1858 * sum - 10000 * xyz[1];
	if (den >= 0) {
		return FRONT_LIGHT_UNKNOWN;             /* (y under 0.1858: no lamp's light) */
	}
	n = (10000 * xyz[0] - 3320 * sum) * 1000000 / den;
	if (n < -1500000 || n > 1500000) {
		return FRONT_LIGHT_UNKNOWN;
	}
	n2 = n * n / 1000000;
	n3 = n2 * n / 1000000;
	kelvin = (437 * n3 + 3601 * n2 + 6861 * n) / 1000 + 5517000;
	return kelvin >= 1700000 && kelvin <= 20000000 ? kelvin : FRONT_LIGHT_UNKNOWN;
}

#endif /* _HAKIOS_FRONT_LIGHT_H */
