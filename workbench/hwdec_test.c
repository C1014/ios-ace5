/*
 * What VideoToolbox's samples become for the video chip (components/video/src/hwdec.c, unchanged): lengths into start codes, the parameter sets of
 * an avcC or hvcC record in front of the first packet and of each key frame; and what is done with the device's answers. The device is this file.
 *
 *   cc -I../include -o hwdec_test hwdec_test.c && ./hwdec_test
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <fcntl.h>

static int fake_open(const char *path, int flags);
static int fake_ioctl(int fd, unsigned long what, void *data);
static int fake_access(const char *path, int mode) { (void)path, (void)mode; return -1; }
static int fake_close(int fd) { (void)fd; return 0; }
#define open fake_open
#define ioctl(fd, what, data) fake_ioctl(fd, what, data)
#define access fake_access
#define close fake_close
#include "../components/video/src/hwdec.c"

void vtpv_say(const char *format, ...) { (void)format; }

static uint8_t got[4096];
static size_t got_size;
static uint32_t answer, answer2, opened, width_opened;
static int fail_open;

static int
fake_open(const char *path, int flags)
{
	(void)flags;
	return strcmp(path, HAKIOS_VIDC_DEVICE) == 0 && !fail_open ? 7 : -1;
}

static int
fake_ioctl(int fd, unsigned long what, void *data)
{
	(void)fd;
	if (what == HAKIOS_VIDC_OPEN) {
		opened++;
		width_opened = ((struct hakios_vidc_open *)data)->width;
	} else if (what == HAKIOS_VIDC_DECODE) {
		struct hakios_vidc_decode *d = data;

		got_size = d->size;
		memcpy(got, (const void *)(uintptr_t)d->data, d->size);
		d->status = answer;
		d->width = 640;
		d->height = 360;
		answer = answer2;
	}
	return 0;
}

static int failed;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failed = 1; } } while (0)
#define IS(...) do { static const uint8_t want[] = { __VA_ARGS__ }; CHECK(got_size == sizeof(want) && memcmp(got, want, sizeof(want)) == 0); } while (0)

int
main(void)
{
	/* one SPS (67 aa), one PPS (68 bb cc), lengths of four bytes */
	static const uint8_t avcc[] = { 1, 100, 0, 31, 0xff, 0xe1, 0, 2, 0x67, 0xaa, 1, 0, 3, 0x68, 0xbb, 0xcc };
	static const uint8_t key[] = { 0, 0, 0, 2, 0x65, 1 }, two[] = { 0, 0, 0, 2, 0x41, 2, 0, 0, 0, 1, 0x41 };
	/* VPS, SPS, PPS of one byte each; lengths of two bytes */
	static const uint8_t hvcc[] = { 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xfd, 3, 0x20, 0, 1, 0, 1, 0x40, 0x21, 0, 1, 0, 1, 0x42,
		                        0x22, 0, 1, 0, 1, 0x44 };
	static const uint8_t idr[] = { 0, 2, 0x26, 9 }, trail[] = { 0, 2, 0x02, 8 };
	struct hwdec *h;

	h = hwdec_open(false, 1280, 720, avcc, sizeof(avcc));
	CHECK(h != NULL && opened == 1 && width_opened == 1280);
	/* the first packet has the sets in front, key frame or not */
	CHECK(hwdec_decode(h, two, sizeof(two), 5) == HWDEC_PICTURE);
	IS(0, 0, 0, 1, 0x67, 0xaa, 0, 0, 0, 1, 0x68, 0xbb, 0xcc, 0, 0, 0, 1, 0x41, 2, 0, 0, 0, 1, 0x41);
	CHECK(hwdec_decode(h, two, sizeof(two), 6) == HWDEC_PICTURE);
	IS(0, 0, 0, 1, 0x41, 2, 0, 0, 0, 1, 0x41);
	CHECK(hwdec_decode(h, key, sizeof(key), 7) == HWDEC_PICTURE);
	IS(0, 0, 0, 1, 0x67, 0xaa, 0, 0, 0, 1, 0x68, 0xbb, 0xcc, 0, 0, 0, 1, 0x65, 1);
	/* a length past the end: not a sample; nothing is sent */
	got_size = 0;
	CHECK(hwdec_decode(h, (const uint8_t[]){ 0, 0, 0, 9, 0x41 }, 5, 8) == HWDEC_NOTHING && got_size == 0);
	/* the stream is another: opened anew with its size, the same packet again, the sets in front of it */
	answer = HAKIOS_VIDC_CHANGED;
	answer2 = HAKIOS_VIDC_PICTURE;
	CHECK(hwdec_decode(h, two, sizeof(two), 9) == HWDEC_PICTURE && opened == 2 && width_opened == 640);
	CHECK(got_size == 24);
	/* changed again and again: given up, not for ever */
	answer = answer2 = HAKIOS_VIDC_CHANGED;
	CHECK(hwdec_decode(h, key, sizeof(key), 10) == HWDEC_FAILED);
	answer = answer2 = HAKIOS_VIDC_FAILED;
	CHECK(hwdec_decode(h, key, sizeof(key), 11) == HWDEC_FAILED);
	answer = answer2 = HAKIOS_VIDC_NOTHING;
	CHECK(hwdec_decode(h, key, sizeof(key), 12) == HWDEC_NOTHING);
	hwdec_close(h);

	answer = answer2 = HAKIOS_VIDC_PICTURE;
	h = hwdec_open(true, 3840, 2160, hvcc, sizeof(hvcc));
	CHECK(h != NULL);
	CHECK(hwdec_decode(h, idr, sizeof(idr), 1) == HWDEC_PICTURE);
	IS(0, 0, 0, 1, 0x40, 0, 0, 0, 1, 0x42, 0, 0, 0, 1, 0x44, 0, 0, 0, 1, 0x26, 9);
	CHECK(hwdec_decode(h, trail, sizeof(trail), 2) == HWDEC_PICTURE);
	IS(0, 0, 0, 1, 0x02, 8);
	hwdec_close(h);

	/* a record that is cut off, and no device: another decoder's */
	for (size_t n = 0; n < sizeof(avcc) - 1; n++) {
		uint8_t *cut = malloc(n + 1);

		memcpy(cut, avcc, n);
		CHECK(hwdec_open(false, 1280, 720, cut, n) == NULL);
		free(cut);
	}
	fail_open = 1;
	CHECK(hwdec_open(false, 1280, 720, avcc, sizeof(avcc)) == NULL);
	printf(failed ? "hwdec_test: FAILED\n" : "hwdec_test: ok\n");
	return failed;
}
