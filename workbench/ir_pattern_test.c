/* The infrared LED's sender (drivers/board/ir_pattern.h) on a made-up clock and pin: a remote's code comes out as it went in, also with interrupts
 * coming whenever they may, and the LED is never lit for longer than a quarter of a cycle, nor with interrupts on. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static uint64_t now_ns, lit_since, lit_worst, held_since, held_worst;
static uint32_t interrupt_ns, interrupts, wake_late_ns;
static bool lit, held, wrong;
#define EDGES 200000
static uint64_t up[EDGES], down[EDGES];
static uint32_t ups, downs;

static uint64_t
ir_now_ns(void)
{
	now_ns += 52;                   /* (a read of the 19.2 MHz counter) */
	return now_ns;
}

static void
ir_pin(bool on)
{
	now_ns += 120;
	wrong |= !held && on;
	if (on && !lit) {
		lit_since = now_ns;
		up[ups++ % EDGES] = now_ns;
	} else if (!on && lit) {
		lit_worst = now_ns - lit_since > lit_worst ? now_ns - lit_since : lit_worst;
		down[downs++ % EDGES] = now_ns;
	}
	lit = on;
}

static void
ir_hold(void)
{
	held = true;
	held_since = now_ns;
}

/* interrupts on: one that was waiting comes now, and takes its time */
static void
ir_release(void)
{
	wrong |= lit;
	held_worst = now_ns - held_since > held_worst ? now_ns - held_since : held_worst;
	held = false;
	if (interrupt_ns != 0 && rand() % 3 == 0) {
		now_ns += (uint32_t)rand() % interrupt_ns;
		interrupts++;
	}
}

static void
ir_wait_ns(uint64_t until)
{
	wrong |= lit;
	now_ns = until > now_ns ? until : now_ns;
	if (interrupt_ns != 0) {
		now_ns += (uint32_t)rand() % (interrupt_ns / 4);        /* (woken late) */
	}
	now_ns += wake_late_ns;
}

#include "ir_pattern.h"

static int checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	printf(__VA_ARGS__); printf("\n"); } } while (0)

/* NEC: the leader, 32 bits, the last mark */
static uint32_t
nec(uint32_t code, uint32_t *t)
{
	uint32_t n = 0;

	t[n++] = 9000;
	t[n++] = 4500;
	for (int i = 0; i < 32; i++) {
		t[n++] = 562;
		t[n++] = code >> i & 1 ? 1687 : 562;
	}
	t[n++] = 562;
	return n;
}

/* a receiver: dark for more than 10 cycles ends a mark; the code, or 0 */
static uint32_t
receive(uint32_t carrier, double *worst)
{
	const double cycle = 1e6 / carrier;
	double t[80];
	uint32_t n = 0, code = 0;
	uint64_t began = up[0];

	for (uint32_t i = 1; i < ups && n < 78; i++) {
		if ((up[i] - down[i - 1]) / 1000.0 > 10 * cycle) {
			t[n++] = (down[i - 1] - began) / 1000.0 + cycle * 3 / 4;
			t[n++] = (up[i] - down[i - 1]) / 1000.0 - cycle * 3 / 4;
			began = up[i];
		}
	}
	if (n != 66) {
		return 0;
	}
	for (uint32_t i = 0; i < 32; i++) {
		double off = t[2 + 2 * i] - 562, gap = t[3 + 2 * i], want = gap > 1125 ? 1687 : 562;

		*worst = off > *worst ? off : -off > *worst ? -off : *worst;
		*worst = gap - want > *worst ? gap - want : want - gap > *worst ? want - gap : *worst;
		code |= (gap > 1125 ? 1u : 0) << i;
	}
	return code;
}

int
main(void)
{
	static uint32_t times[IR_TIMES_MOST + 8];
	uint32_t count;
	double worst = 0, calm = 0;

	srand(5);
	for (uint32_t late = 0; late <= 60000; late += 20000) {
		interrupt_ns = late;
		for (uint32_t carrier = 30000; carrier <= 60000; carrier += 500) {
			uint32_t code = (uint32_t)rand() * 2u + (uint32_t)rand();
			struct ir_sent s;

			count = nec(code, times);
			CHECK(ir_pattern_refused(carrier, times, count) == NULL, "%s", ir_pattern_refused(carrier, times, count));
			ups = downs = 0;
			lit_worst = 0;
			s = ir_pattern_send(carrier, times, count);
			CHECK(!lit && ups == downs && ups == s.cycles && !wrong, "left lit, or lit with interrupts on");
			CHECK(receive(carrier, late == 0 ? &calm : &worst) == code, "%#x at %u Hz with interrupts up to %u ns: another code", code, carrier, late);
			CHECK(lit_worst < 250000000ull / carrier + 400 && s.longest_ns < 250000000ull / carrier + 400, "lit for %llu ns", (unsigned long long)lit_worst);
			CHECK(late != 0 || s.missed == 0, "%u cycles left out for nothing", s.missed);
			/* (only the leader is longer than interrupts are held off) */
			CHECK(s.hole_us <= late / 1000 + 2 * 1000000 / carrier && s.late_us <= late / 1000 + 20, "a hole of %u us, moved by %u", s.hole_us, s.late_us);
		}
	}
	CHECK(interrupts > 1000, "%u interrupts", interrupts);
	CHECK(calm < 30 && worst < 110, "times off by %.0f us, with interrupts %.0f", calm, worst);
	CHECK(held_worst < (IR_HELD_US + 60) * 1000ull, "interrupts off for %llu ns", (unsigned long long)held_worst);

	/* woken 3 ms late between any two bits (the fan's two presses): every mark as long as it was asked for all the same */
	interrupt_ns = 0;
	for (uint32_t i = 0; i < 40; i++) {
		times[i] = i % 2 == 0 ? 634 : 1877;
	}
	wake_late_ns = 3000000;
	ups = downs = 0;
	{
		const struct ir_sent s = ir_pattern_send(39130, times, 39);

		CHECK(s.missed == 0 && s.cycles == 20 * 25 && s.late_us > 2900 && s.late_us < 3100, "%u cycles, %u left out, moved by %u us", s.cycles, s.missed, s.late_us);
	}
	wake_late_ns = 0;

	/* what is not to be sent */
	{
		uint32_t bad[4] = { 9000, 4500, 562, 562 };

		CHECK(ir_pattern_refused(38000, bad, 4) == NULL, "a short one");
		CHECK(ir_pattern_refused(29999, bad, 4) != NULL && ir_pattern_refused(60001, bad, 4) != NULL && ir_pattern_refused(0, bad, 4) != NULL, "carriers");
		CHECK(ir_pattern_refused(38000, bad, 0) != NULL && ir_pattern_refused(38000, times, IR_TIMES_MOST + 1) != NULL, "counts");
		bad[0] = IR_LIT_MOST_US + 1;
		CHECK(ir_pattern_refused(38000, bad, 4) != NULL, "lit too long");
		bad[0] = 0xffffffffu;
		CHECK(ir_pattern_refused(38000, bad, 4) != NULL, "a huge time");
		bad[0] = 0;
		CHECK(ir_pattern_refused(38000, bad, 4) != NULL, "a time of nothing");
		bad[0] = 9000;
		bad[1] = IR_TOTAL_MOST_US;
		CHECK(ir_pattern_refused(38000, bad, 4) != NULL, "more than a second");
		for (uint32_t i = 0; i < 40; i++) {
			times[i] = i % 2 == 0 ? 15000 : 500;
		}
		CHECK(ir_pattern_refused(38000, times, 40) != NULL, "nearly always lit");
	}
	printf("ir_pattern_test: %d checks, %d failed (times off by %.0f us at most, %.0f with interrupts; interrupts off for %llu us at most)\n", checks,
	    failures, calm, worst, (unsigned long long)held_worst / 1000);
	return failures != 0;
}
