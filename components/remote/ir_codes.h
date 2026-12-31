/*
 * Remote controls' codes, for the infrared remote app (IRRemote.m) and its test (workbench/ir_codes_test.c): how each kind writes its bits in
 * light, and what the keys of the remotes in the app's list send. A code is written as remotes' lists write it: the first bit sent the highest.
 *
 * The fan was recorded on the phone, from what Android's own remote app hands to its driver (2026-12-30). The televisions' codes are the
 * long published ones of their makers' remotes; none of them has been tried here.
 */
#ifndef IR_CODES_H
#define IR_CODES_H

#include <stdint.h>

enum ir_kind {
	IR_FAN24,       /* 24 bits three times, 23 ms apart: a one is long lit, a nought long dark */
	IR_NEC,         /* a leader of 9 ms, 32 bits told by how long it is dark after each */
	IR_SAMSUNG,     /* the same with a leader of 4.5 ms */
	IR_SONY,        /* a leader of 2.4 ms, 12 bits told by how long they are lit, three times, 45 ms from start to start */
};

enum ir_key {
	IR_POWER, IR_MODE, IR_TIMER, IR_SWING,
	IR_SOURCE, IR_MUTE, IR_VOLUME_UP, IR_VOLUME_DOWN, IR_CHANNEL_UP, IR_CHANNEL_DOWN,
	IR_UP, IR_DOWN, IR_LEFT, IR_RIGHT, IR_OK, IR_BACK, IR_HOME, IR_KEYS
};

struct ir_remote {
	const char *name;               /* what the list of remotes keeps, too: never changed */
	enum ir_kind kind;
	int fan;                        /* a fan's keys, else a television's */
	uint32_t code[IR_KEYS];         /* 0: it has no such key */
};

static const struct ir_remote ir_remotes[] = {
	/* (the fan is switched on by the key that changes its speed: one code) */
	{ "Lianchuang", IR_FAN24, 1, { [IR_POWER] = 0x333a3a, [IR_MODE] = 0x335858, [IR_TIMER] = 0x336262, [IR_SWING] = 0x33c5c5 } },
	{ "LG", IR_NEC, 0, {
		[IR_POWER] = 0x20df10ef, [IR_SOURCE] = 0x20dfd02f, [IR_MUTE] = 0x20df906f, [IR_VOLUME_UP] = 0x20df40bf, [IR_VOLUME_DOWN] = 0x20dfc03f,
		[IR_CHANNEL_UP] = 0x20df00ff, [IR_CHANNEL_DOWN] = 0x20df807f, [IR_UP] = 0x20df02fd, [IR_DOWN] = 0x20df827d, [IR_LEFT] = 0x20dfe01f,
		[IR_RIGHT] = 0x20df609f, [IR_OK] = 0x20df22dd, [IR_BACK] = 0x20df14eb, [IR_HOME] = 0x20df3ec1 } },
	{ "Samsung", IR_SAMSUNG, 0, {
		[IR_POWER] = 0xe0e040bf, [IR_SOURCE] = 0xe0e0807f, [IR_MUTE] = 0xe0e0f00f, [IR_VOLUME_UP] = 0xe0e0e01f, [IR_VOLUME_DOWN] = 0xe0e0d02f,
		[IR_CHANNEL_UP] = 0xe0e048b7, [IR_CHANNEL_DOWN] = 0xe0e008f7, [IR_UP] = 0xe0e006f9, [IR_DOWN] = 0xe0e08679, [IR_LEFT] = 0xe0e0a659,
		[IR_RIGHT] = 0xe0e046b9, [IR_OK] = 0xe0e016e9, [IR_BACK] = 0xe0e01ae5, [IR_HOME] = 0xe0e09e61 } },
	{ "Sony", IR_SONY, 0, {
		[IR_POWER] = 0xa90, [IR_SOURCE] = 0xa50, [IR_MUTE] = 0x290, [IR_VOLUME_UP] = 0x490, [IR_VOLUME_DOWN] = 0xc90, [IR_CHANNEL_UP] = 0x090,
		[IR_CHANNEL_DOWN] = 0x890, [IR_UP] = 0x2f0, [IR_DOWN] = 0xaf0, [IR_LEFT] = 0x2d0, [IR_RIGHT] = 0xcd0, [IR_OK] = 0xa70, [IR_HOME] = 0x070 } },
};
#define IR_REMOTES      ((int)(sizeof(ir_remotes) / sizeof(ir_remotes[0])))
#define IR_CODE_TIMES   160             /* the most times a code has here */

static inline uint32_t
ir_code_carrier(enum ir_kind kind)
{
	return kind == IR_FAN24 ? 39130 : kind == IR_SONY ? 40000 : 38000;
}

/* the code's times in microseconds: lit, dark, lit ... and lit at last. How many there are */
static inline uint32_t
ir_code_times(enum ir_kind kind, uint32_t code, uint32_t times[IR_CODE_TIMES])
{
	uint32_t n = 0;

	switch (kind) {
	case IR_FAN24:
		for (int i = 3 * 24 - 1; i >= 0; i--) {
			const int one = code >> i % 24 & 1;

			times[n++] = one ? 1901 : 634;
			times[n++] = i % 24 == 0 ? one ? 21712 : 22952 : one ? 637 : 1877;
		}
		return n - 1;
	case IR_NEC:
	case IR_SAMSUNG:
		times[n++] = kind == IR_NEC ? 9000 : 4500;
		times[n++] = 4500;
		for (int i = 31; i >= 0; i--) {
			times[n++] = 562;
			times[n++] = code >> i & 1 ? 1687 : 562;
		}
		times[n++] = 562;
		return n;
	case IR_SONY:
		for (int again = 0; again < 3; again++) {
			uint32_t dark = 45000 - 2400;

			times[n++] = 2400;
			for (int i = 11; i >= 0; i--) {
				const uint32_t lit = code >> i & 1 ? 1200 : 600;

				times[n++] = 600;
				times[n++] = lit;
				dark -= 600 + lit;
			}
			times[n++] = dark;
		}
		return n - 1;
	}
	return 0;
}

#endif /* IR_CODES_H */
