/*
 * What an infrared remote sends, switched by hand on a pin whose high level is the LED (OnePlus Ace 5; board/ir_blaster.c). Plain C, with the
 * clock and the pin the including file's: workbench/ir_pattern_test.c has made-up ones.
 *
 * A cycle of the carrier is lit for a quarter and dark for the rest. The LED is lit with interrupts off alone, for one such quarter (4 to 8 us)
 * at a time, and put out before they are on again: nothing can come between. Lit without a break it takes several times the current it is
 * made for, from a supply that has an over-current guard. Between the cycles of one lit stretch interrupts stay off for up to IR_HELD_US, which
 * is any stretch but a leader; where one comes in, cycles are left out and not made up for: each is placed by the clock, not by the one before
 * it. A stretch that begins late is moved, not cut: a receiver takes a longer dark for the same bit, but a fan took a code with a short or a
 * broken stretch for two presses (2026-12-30, the first code after the app was opened: the sender had been asleep between two bits).
 *
 * Before including it: ir_now_ns(), ir_pin(bool lit), ir_hold() (interrupts off) and ir_release(); ir_wait_ns(until), for the long dark times.
 */
#ifndef HAKIOS_IR_PATTERN_H
#define HAKIOS_IR_PATTERN_H

#define IR_CARRIER_LEAST        30000u          /* what the phone's own remote says it can (ConsumerIr: 30 to 60 kHz) */
#define IR_CARRIER_MOST         60000u
#define IR_TIMES_MOST           1024u           /* on and off times in one sending */
#define IR_LIT_MOST_US          20000u          /* one lit stretch: the longest any remote's code has is some 10 ms */
#define IR_TOTAL_MOST_US        1000000u        /* a sending */
#define IR_HELD_US              2000u           /* interrupts off for no longer than this and a cycle */

/* why the times cannot be sent, or NULL. TIMES: on, off, on ... in microseconds, COUNT of them */
static inline const char *
ir_pattern_refused(uint32_t carrier, const uint32_t *times, uint32_t count)
{
	uint64_t total = 0, lit = 0;

	if (carrier < IR_CARRIER_LEAST || carrier > IR_CARRIER_MOST) {
		return "a carrier outside 30 to 60 kHz";
	}
	if (count == 0 || count > IR_TIMES_MOST) {
		return "no times, or too many";
	}
	for (uint32_t i = 0; i < count; i++) {
		if (times[i] == 0 || times[i] > IR_TOTAL_MOST_US) {
			return "a time of nothing, or of more than a second";
		}
		if (i % 2 == 0) {
			if (times[i] > IR_LIT_MOST_US) {
				return "lit for more than 20 ms at a stretch";
			}
			lit += times[i];
		}
		total += times[i];
	}
	if (total > IR_TOTAL_MOST_US) {
		return "longer than a second";
	}
	/* (half of it dark or more: every remote's code is, and the LED is made for no more) */
	if (total > 2 * IR_LIT_MOST_US && lit * 2 > total + IR_LIT_MOST_US) {
		return "lit for more than half of the time";
	}
	return NULL;
}

struct ir_sent {
	uint32_t        cycles, missed;         /* lit ones; those left out, interrupts having come between */
	uint32_t        longest_ns;             /* the longest the LED was lit at a time */
	uint32_t        hole_us;                /* the longest dark within a lit stretch, beyond its cycles' own */
	uint32_t        late_us;                /* the most a lit stretch was moved */
};

/* the times sent; the pin is dark before, between and after. (Not refused: ir_pattern_refused() first) */
static inline struct ir_sent
ir_pattern_send(uint32_t carrier, const uint32_t *times, uint32_t count)
{
	struct ir_sent sent = { 0 };
	const uint64_t period = (1000000000ull + carrier / 2) / carrier, quarter = period / 4, start = ir_now_ns() + 20000;
	uint64_t edge = start;

	for (uint32_t i = 0; i < count; i++) {
		const uint64_t end = edge + times[i] * 1000ull;

		if (i % 2 != 0) {
			ir_wait_ns(end);
			edge = end;
			continue;
		}
		for (uint64_t n = 0, all = (times[i] * 1000ull + period / 2) / period; n < all;) {
			uint64_t held, now;

			ir_hold();
			held = now = ir_now_ns();
			if (n == 0 && now > edge) {
				if ((now - edge) / 1000 > sent.late_us) {
					sent.late_us = (uint32_t)((now - edge) / 1000);
				}
				edge = now;
			}
			while (n < all && now - held < IR_HELD_US * 1000ull) {
				const uint64_t at = edge + n * period;
				uint64_t lit;

				if (now >= at + quarter) {
					/* too late for this one: the first that is still to come */
					uint64_t next = (now - edge) / period + 1;

					next = next > all ? all : next;
					sent.missed += (uint32_t)(next - n);
					if ((next - n) * period / 1000 > sent.hole_us) {
						sent.hole_us = (uint32_t)((next - n) * period / 1000);
					}
					n = next;
					continue;
				}
				while ((now = ir_now_ns()) < at) {
				}
				ir_pin(true);
				lit = now;
				while ((now = ir_now_ns()) - lit < quarter) {
				}
				ir_pin(false);
				now = ir_now_ns();
				if (now - lit > sent.longest_ns) {
					sent.longest_ns = (uint32_t)(now - lit);
				}
				sent.cycles++;
				n++;
			}
			ir_release();
		}
		edge += times[i] * 1000ull;
	}
	return sent;
}

#endif /* HAKIOS_IR_PATTERN_H */
