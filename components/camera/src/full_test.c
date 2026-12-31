/*
 * full_test: photographs of more pixels than the preview has, straight from the kernel (HAKIOS_CAMERA_FULL), for a job list:
 *
 *   full_test [WHICH [TIMES]]    WHICH: 1 (12 million pixels) or 2 (every one); TIMES (default 3)
 *   full_test file 1|2|0          the shutter's test switch (camera_device.c, FULL_TEST): full frames of 12 or 50 million pixels in any light; 0: away
 *
 * Told of each: how long it took, lines that are empty or as the one before the last (missing), and the levels of 16 places across three lines, red,
 * green and blue: with cam65_bars=1 the sensor's own colour bars, eight, the same in each line. No picture is kept or sent anywhere.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../../../userland/userland/src/board/camera.h"

static double
now(void)
{
	return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
}

int
main(int argc, char **argv)
{
	const uint32_t which = argc > 1 ? (uint32_t)atoi(argv[1]) : 1;
	const int times = argc > 2 ? atoi(argv[2]) : 3;
	const size_t most = 64u << 20;
	uint8_t *buffer = malloc(most + 4096), *small = malloc(8u << 20);
	struct hakios_camera_frame head;
	int device, good = 0;

	setvbuf(stderr, NULL, _IOLBF, 0);
	if (argc > 2 && strcmp(argv[1], "file") == 0) {
		const char *path = "/private/var/tmp/camera-full";
		int fd;

		(void)unlink(path);
		if (argv[2][0] == '1' || argv[2][0] == '2') {
			fd = open(path, O_WRONLY | O_CREAT, 0644);
			fprintf(stderr, "full_test: %s: %s\n", path, fd >= 0 && write(fd, argv[2], 1) == 1 ? argv[2] : strerror(errno));
			close(fd);
		}
		return 0;
	}
	device = open(HAKIOS_CAMERA_DEVICE, O_RDWR);
	if (device < 0 || buffer == NULL || small == NULL) {
		fprintf(stderr, "full_test: no camera (%s)\n", strerror(errno));
		return 1;
	}
	for (int i = 0; i < 40; i++) {
		if (read(device, small, 8u << 20) > (ssize_t)sizeof(head) && i > 20) {
			break;
		}
	}
	memcpy(&head, small, sizeof(head));
	fprintf(stderr, "full_test: the preview: %ux%u, %u lines, gain %u, can %#x\n", head.width, head.height, head.exposure_lines, head.gain, head.can);
	for (int t = 0; t < times; t++) {
		const struct hakios_camera_command c = { .command = HAKIOS_CAMERA_FULL, .a = which };
		const struct hakios_camera_frame *f = (const void *)buffer;
		const double began = now();
		double taken, again;
		ssize_t n;
		uint32_t empty = 0, twice = 0;

		if (write(device, &c, sizeof(c)) != (ssize_t)sizeof(c)) {
			fprintf(stderr, "full_test: not asked: %s\n", strerror(errno));
			sleep(1);
			continue;
		}
		n = pread(device, buffer, most, HAKIOS_CAMERA_FULL_AT);
		taken = now();
		if (n < (ssize_t)sizeof(*f)) {
			fprintf(stderr, "full_test: %d: none: %s\n", t, strerror(errno));
			sleep(1);
			continue;
		}
		(void)read(device, small, 8u << 20);
		again = now();
		for (uint32_t y = 0; y < f->height; y++) {
			const uint8_t *l = buffer + f->header_bytes + (size_t)y * f->stride;
			uint32_t any = 0;

			for (uint32_t x = 0; x < f->stride; x += 5) {
				any |= l[x];
			}
			empty += any == 0;
			twice += y >= 2 && memcmp(l, l - 2 * f->stride, f->stride) == 0;
		}
		good += empty == 0;
		fprintf(stderr, "full_test: %d: %ux%u, %zd bytes in %.0f ms, the preview goes on after %.0f; %u lines empty, %u as the one before the last\n", t, f->width,
		    f->height, n, taken - began, again - began, empty, twice);
		/* where the lines stop being as the first two (of colour bars all are), and from which byte */
		if (empty != 0 || twice + 2 < f->height) {
			const uint8_t *p = buffer + f->header_bytes;
			const size_t bytes = (size_t)f->stride * f->height;
			size_t end = bytes;
			uint32_t told = 0, last = ~0u;

			while (end > 0 && p[end - 1] == 0) {
				end--;
			}
			fprintf(stderr, "full_test: the last byte that is not 0: %zu of %zu, line %zu + %zu\n", end, bytes, end / f->stride, end % f->stride);
			for (uint32_t y = 2; y < f->height && told < 24; y++) {
				const uint8_t *l = p + (size_t)y * f->stride, *first = p + (size_t)(y & 1) * f->stride;
				uint32_t at = 0;

				while (at < f->stride && l[at] == first[at]) {
					at++;
				}
				if (at != last) {
					fprintf(stderr, "full_test: from line %u: other from byte %u (%u: as the first)\n", y, at, f->stride);
					told++;
				}
				last = at;
			}
		}
		for (int k = 1; t == 0 && k < 10; k += 4) {
			char line[16 * 12 + 1] = "";
			const uint32_t y = f->height / 10 * (uint32_t)k & ~1u;

			for (uint32_t p = 0; p < 16; p++) {
				uint32_t sum[3] = { 0, 0, 0 };
				const uint32_t x0 = (f->width * (2 * p + 1) / 32) & ~3u;

				for (uint32_t yy = y; yy < y + 8; yy++) {
					for (uint32_t x = x0; x < x0 + 8; x++) {
						sum[(yy & 1) + (x & 1)] += buffer[f->header_bytes + (size_t)yy * f->stride + x / 4 * 5 + x % 4];
					}
				}
				snprintf(line + strlen(line), 13, "%u/%u/%u ", sum[0] / 16, sum[1] / 32, sum[2] / 16);
			}
			fprintf(stderr, "full_test: line %u: %s\n", y, line);
		}
	}
	close(device);
	fprintf(stderr, "full_test: %d of %d whole\n", good, times);
	return good == times ? 0 : 1;
}
