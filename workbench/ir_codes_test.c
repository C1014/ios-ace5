/*
 * The infrared remote app's codes (components/remote/ir_codes.h): the fan's against what was recorded from Android's remote app on the phone,
 * the televisions' lists against the check bits such codes carry, and all of them against what the kernel's sender takes (ir_pattern.h).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static uint64_t ir_now_ns(void) { return 0; }
static void ir_pin(bool lit) { (void)lit; }
static void ir_hold(void) { }
static void ir_release(void) { }
static void ir_wait_ns(uint64_t until) { (void)until; }
#include "ir_pattern.h"
#include "ir_codes.h"

static int checks, failed;
#define CHECK(what) do { checks++; if (!(what)) { failed++; printf("line %d: %s\n", __LINE__, #what); } } while (0)

/* the first of the three frames, and the dark after it: the power key and the swing key, as recorded (39130 Hz, 144 times) */
static const uint32_t power[48] = {
	635, 1876, 635, 1877, 1901, 637, 1901, 637, 634, 1877, 635, 1877, 1901, 637, 1901, 637, 634, 1877, 635, 1877, 1901, 637, 1901, 636,
	1901, 637, 635, 1877, 1901, 637, 634, 1877, 635, 1877, 634, 1878, 1900, 637, 1901, 637, 1901, 637, 634, 1877, 1901, 636, 635, 22959 };
static const uint32_t swing[48] = {
	634, 1878, 634, 1878, 1900, 637, 1900, 637, 634, 1878, 633, 1878, 1900, 637, 1900, 637, 1900, 637, 1900, 637, 633, 1878, 634, 1878,
	634, 1877, 1900, 637, 634, 1878, 1900, 637, 1900, 637, 1900, 637, 634, 1878, 634, 1878, 634, 1878, 1900, 637, 634, 1878, 1900, 21712 };

static void
as_recorded(uint32_t code, const uint32_t frame[48])
{
	uint32_t t[IR_CODE_TIMES];

	CHECK(ir_code_times(IR_FAN24, code, t) == 143);
	for (int i = 0; i < 143; i++) {
		CHECK(abs((int)t[i] - (int)frame[i % 48]) <= (i % 48 == 47 ? 20 : 2));
	}
}

int
main(void)
{
	uint32_t t[IR_CODE_TIMES], sum = 0;

	as_recorded(0x333a3a, power);
	as_recorded(0x33c5c5, swing);
	CHECK(ir_code_carrier(IR_FAN24) == 39130);
	for (int r = 0; r < IR_REMOTES; r++) {
		const struct ir_remote *remote = &ir_remotes[r];

		CHECK(remote->code[IR_POWER] != 0);
		for (int k = 0; k < IR_KEYS; k++) {
			const uint32_t code = remote->code[k];
			uint32_t n;

			if (code == 0) {
				continue;
			}
			n = ir_code_times(remote->kind, code, t);
			CHECK(n % 2 == 1 && n <= IR_CODE_TIMES);
			CHECK(ir_pattern_refused(ir_code_carrier(remote->kind), t, n) == NULL);
			if (remote->kind == IR_NEC || remote->kind == IR_SAMSUNG) {
				CHECK(((code >> 8 ^ code) & 0xff) == 0xff);     /* the key, and the key upside down */
			} else if (remote->kind == IR_FAN24) {
				CHECK((code >> 8 & 0xff) == (code & 0xff));     /* the key twice */
			} else {
				CHECK(code >> 12 == 0);
			}
			for (int other = 0; other < k; other++) {
				CHECK(remote->code[other] != code);
			}
		}
	}
	/* LG's power: the leader, 0010 0000 ..., 67 times; the whole a little under 68 ms */
	CHECK(ir_code_times(IR_NEC, 0x20df10ef, t) == 67);
	CHECK(t[0] == 9000 && t[1] == 4500 && t[3] == 562 && t[7] == 1687 && t[66] == 562);
	for (int i = 0; i < 67; i++) {
		sum += t[i];
	}
	CHECK(sum > 66000 && sum < 69000);
	CHECK(ir_code_times(IR_SAMSUNG, 0xe0e040bf, t) == 67 && t[0] == 4500 && t[3] == 1687);
	/* Sony: three frames of 26 times, each 45 ms from start to start */
	CHECK(ir_code_times(IR_SONY, 0xa90, t) == 77 && t[0] == 2400 && t[2] == 1200 && t[4] == 600);
	sum = 0;
	for (int i = 0; i < 26; i++) {
		sum += t[i];
	}
	CHECK(sum == 45000);
	printf("ir_codes_test: %d checks, %d failed\n", checks, failed);
	return failed != 0;
}
