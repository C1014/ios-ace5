/*
 * hwdec.c: a stream decoded by the phone's video chip (/dev/hakios-vidc; the kernel's drivers/board/vidc_sm8650.c). The chip wants NAL units behind
 * start codes and the parameter sets in the stream; iOS has lengths, and the sets apart in the avcC or hvcC record. One packet, one picture, in the
 * order of decoding: what VideoToolbox's clients expect (videodec.c, start_session()).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "../../../include/board/vidc.h"
#include "hwdec.h"

void vtpv_say(const char *format, ...) __attribute__((format(printf, 1, 2)));   /* videodec.c's console line */

static const uint8_t start_code[4] = { 0, 0, 0, 1 };

static bool
add_set(struct hwdec *h, const uint8_t *nal, size_t size)
{
	uint8_t *sets = realloc(h->sets, h->sets_size + 4 + size);

	if (sets == NULL) {
		return false;
	}
	memcpy(sets + h->sets_size, start_code, 4);
	memcpy(sets + h->sets_size + 4, nal, size);
	h->sets = sets;
	h->sets_size += 4 + size;
	return true;
}

/* `count' units of a record, each behind 16 bits of length */
static bool
add_sets(struct hwdec *h, const uint8_t **at, const uint8_t *end, unsigned count)
{
	while (count-- > 0) {
		if (end - *at < 2) {
			return false;
		}
		size_t size = (size_t)(*at)[0] << 8 | (*at)[1];

		if (size > (size_t)(end - *at - 2) || !add_set(h, *at + 2, size)) {
			return false;
		}
		*at += 2 + size;
	}
	return true;
}

static bool
read_record(struct hwdec *h, const uint8_t *r, size_t size)
{
	const uint8_t *at, *end = r + size;

	if (!h->hevc) {
		if (size < 7) {
			return false;
		}
		h->length_bytes = (r[4] & 3) + 1;
		at = r + 6;
		return add_sets(h, &at, end, r[5] & 31) && at < end && (at++, add_sets(h, &at, end, at[-1]));
	}
	if (size < 23) {
		return false;
	}
	h->length_bytes = (r[21] & 3) + 1;
	at = r + 23;
	for (unsigned arrays = r[22]; arrays > 0; arrays--) {
		if (end - at < 3) {
			return false;
		}
		unsigned count = (unsigned)at[1] << 8 | at[2];

		at += 3;
		if (!add_sets(h, &at, end, count)) {
			return false;
		}
	}
	return true;
}

static bool
device_open(struct hwdec *h, uint32_t width, uint32_t height)
{
	struct hakios_vidc_open o = { .codec = h->hevc ? HAKIOS_VIDC_HEVC : HAKIOS_VIDC_H264, .width = width, .height = height };

	if (h->fd >= 0) {
		close(h->fd);
	}
	h->sent = false;
	h->fd = open(HAKIOS_VIDC_DEVICE, O_RDWR | O_CLOEXEC);
	return h->fd >= 0 && ioctl(h->fd, HAKIOS_VIDC_OPEN, &o) == 0;
}

struct hwdec *
hwdec_open(bool hevc, uint32_t width, uint32_t height, const uint8_t *record, size_t record_size)
{
	struct hwdec *h;

	if (access("/private/var/tmp/hwdec-off", F_OK) == 0 || (h = calloc(1, sizeof(*h))) == NULL) {
		return NULL;
	}
	h->fd = -1;
	h->hevc = hevc;
	if (!read_record(h, record, record_size) || !device_open(h, width, height)) {
		vtpv_say("hwdec: %s %ux%u: not on the video chip (%s)", hevc ? "HEVC" : "H.264", width, height, h->fd < 0 ? strerror(errno) : "refused");
		hwdec_close(h);
		return NULL;
	}
	vtpv_say("hwdec: %s %ux%u: ON THE VIDEO CHIP", hevc ? "HEVC" : "H.264", width, height);
	return h;
}

/* the sample with start codes, behind the parameter sets when it is a key frame's; its size, 0: not a sample */
static size_t
make_packet(struct hwdec *h, const uint8_t *data, size_t size)
{
	/* (a length of one byte makes the most of it: three more for each unit) */
	const size_t room = h->sets_size + size * (h->length_bytes == 4 ? 1 : 4) + 64;
	size_t out = h->sets_size, in = 0;
	bool key = false;

	if (room > h->packet_room) {
		uint8_t *packet = realloc(h->packet, room);

		if (packet == NULL) {
			return 0;
		}
		h->packet = packet;
		h->packet_room = room;
	}
	while (size - in > h->length_bytes) {
		size_t n = 0;

		for (unsigned i = 0; i < h->length_bytes; i++) {
			n = n << 8 | data[in++];
		}
		if (n == 0) {
			continue;
		}
		if (n > size - in) {
			return 0;
		}
		const unsigned type = h->hevc ? (data[in] >> 1) & 63 : data[in] & 31;

		key = key || (h->hevc ? type >= 16 && type <= 21 : type == 5);
		memcpy(h->packet + out, start_code, 4);
		memcpy(h->packet + out + 4, data + in, n);
		out += 4 + n;
		in += n;
	}
	if (out == h->sets_size) {
		return 0;
	}
	if (key || !h->sent) {
		memcpy(h->packet, h->sets, h->sets_size);
		return out;
	}
	memmove(h->packet, h->packet + h->sets_size, out - h->sets_size);
	return out - h->sets_size;
}

int
hwdec_decode(struct hwdec *h, const uint8_t *data, size_t size, uint64_t tag)
{
	for (int tries = 0; tries < 2; tries++) {
		size_t n = make_packet(h, data, size);
		struct hakios_vidc_decode d = { .data = (uintptr_t)h->packet, .size = (uint32_t)n, .tag = tag };

		if (n == 0) {
			return HWDEC_NOTHING;
		}
		if (ioctl(h->fd, HAKIOS_VIDC_DECODE, &d) != 0) {
			vtpv_say("hwdec: decode: %s", strerror(errno));
			return HWDEC_FAILED;
		}
		h->sent = true;
		switch (d.status) {
		case HAKIOS_VIDC_PICTURE:
			h->picture = d.picture;
			h->width = d.width;
			h->height = d.height;
			h->bits = d.bits;
			h->tag = d.tag;
			return HWDEC_PICTURE;
		case HAKIOS_VIDC_NOTHING:
			return HWDEC_NOTHING;
		case HAKIOS_VIDC_CHANGED:
			vtpv_say("hwdec: the stream is %ux%u now", d.width, d.height);
			if (device_open(h, d.width, d.height)) {
				continue;
			}
			return HWDEC_FAILED;
		default:
			return HWDEC_FAILED;
		}
	}
	return HWDEC_FAILED;
}

bool
hwdec_copy(struct hwdec *h, void *y, size_t y_stride, void *uv, size_t uv_stride, uint32_t width, uint32_t height)
{
	struct hakios_vidc_copy c = { .picture = h->picture, .width = width < h->width ? width : h->width, .height = height < h->height ? height : h->height,
		                      .y = (uintptr_t)y, .uv = (uintptr_t)uv, .y_stride = y_stride, .uv_stride = uv_stride };

	return ioctl(h->fd, HAKIOS_VIDC_COPY, &c) == 0;
}

void
hwdec_close(struct hwdec *h)
{
	if (h != NULL) {
		if (h->fd >= 0) {
			close(h->fd);
		}
		free(h->sets);
		free(h->packet);
		free(h);
	}
}
