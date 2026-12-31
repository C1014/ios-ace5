/* The touch report's layout read out of the chip's own config (drivers/board/synaptics.c touch_layout(), touch_report()), with
 * the configs two panels gave: the Xiaomi 17 Pro Max's and the OnePlus Ace 5's. The driver's own lines are cut out by run.sh. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define hakios_say(...) ((void)0)
enum { HAKIOS_TOUCH_DOWN, HAKIOS_TOUCH_MOVE, HAKIOS_TOUCH_UP };
static struct { int what; uint32_t finger, x, y; } posted[64];
static unsigned posts;
static void hakios_touch_post(int what, uint32_t finger, uint32_t x, uint32_t y)
{ posted[posts].what = what; posted[posts].finger = finger; posted[posts].x = x; posted[posts++].y = y; }
#include "synaptics_layout.inc"

int
main(void)
{
	static const uint8_t popsicle[] = { 0x10, 8, 0x1b, 0x30, 0x18, 8, 1, 6, 4, 7, 4, 8, 0x10, 9, 0x10, 0x0a, 0x10, 0x0b, 8, 0x0c, 8, 3, 0 };
	static const uint8_t ace5[] = { 0x10, 8, 0xc6, 0x30, 0xc7, 0xc0, 1, 6, 4, 7, 4, 8, 0x10, 9, 0x10, 0x0b, 0x0c, 0x0c, 0x0c, 0xcb, 0x20, 3, 0 };
	uint8_t bad[sizeof(ace5)], report[128] = { 0 };
	uint32_t logged = 100;

	assert(touch_layout(ace5, sizeof(ace5)) && touch_count_at == TOUCH_NO_COUNT && touch_objects_at == 31 && touch_object_size == 12);
	/* nothing taken from a config cut short, off byte boundaries or with another order: the last good one stays */
	for (uint32_t n = 0; n < sizeof(ace5) - 2; n++) assert(!touch_layout(ace5, n));
	memcpy(bad, ace5, sizeof(bad)); bad[1] = 7; assert(!touch_layout(bad, sizeof(bad)));
	memcpy(bad, ace5, sizeof(bad)); bad[11] = 9; assert(!touch_layout(bad, sizeof(bad)));
	assert(touch_objects_at == 31 && touch_object_size == 12);

	touch_max_x = 12639; touch_max_y = 27799;
	report[31] = 0 | 1 << 4; report[32] = 0x5e; report[33] = 0x31; report[34] = 0; report[35] = 0;         /* right edge, top */
	report[43] = 1 | 1 << 4; report[44] = 0x50; report[45] = 0x19; report[46] = 0x4b; report[47] = 0x36;   /* about the middle */
	touch_report(report, 31 + 24, &logged);
	assert(posts == 2 && posted[0].what == HAKIOS_TOUCH_DOWN && posted[0].x == 65535 && posted[0].y == 0);
	assert(posted[1].finger == 1 && posted[1].x > 33000 && posted[1].x < 34000 && posted[1].y > 32000 && posted[1].y < 33500);
	posts = 0; touch_report(report, 31 + 12, &logged);              /* the second finger gone */
	assert(posts == 2 && posted[0].what == HAKIOS_TOUCH_MOVE && posted[1].what == HAKIOS_TOUCH_UP && posted[1].finger == 1);
	posts = 0; touch_report(report, 31, &logged);                   /* none left */
	assert(posts == 1 && posted[0].what == HAKIOS_TOUCH_UP && posted[0].finger == 0);
	posts = 0; touch_report(report, 5, &logged); touch_report(report, 31 + 11, &logged); assert(posts == 0);

	assert(touch_layout(popsicle, sizeof(popsicle)) && touch_count_at == 7 && touch_objects_at == 8 && touch_object_size == 9);
	touch_max_x = 1200; touch_max_y = 2608; memset(report, 0, sizeof(report));
	report[7] = 1; report[8] = 2 | 1 << 4; report[9] = 0xaf; report[10] = 4;
	touch_report(report, 8 + 9, &logged);
	assert(posts == 1 && posted[0].finger == 2 && posted[0].x == 65535 && posted[0].y == 0);
	puts("Synaptics layout: both panels' configs, bad ones refused, fingers down, moving and up");
	return 0;
}
