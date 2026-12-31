/* hwdec.c: a stream decoded by the phone's video chip (/dev/hakios-vidc, include/board/vidc.h), for videodec.c and vtparavirt.c */
#ifndef HWDEC_H
#define HWDEC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct hwdec {
	int fd;
	bool hevc, sent;                /* sent: the parameter sets have been */
	unsigned length_bytes;          /* of a NAL unit's length in the samples */
	uint8_t *sets, *packet;         /* the parameter sets, each behind a start code; the packet being made */
	size_t sets_size, packet_room;
	/* the picture that came last */
	uint32_t picture, width, height, bits;
	uint64_t tag;
};
enum { HWDEC_PICTURE, HWDEC_NOTHING, HWDEC_FAILED };

/* record: avcC or hvcC. NULL: not on the chip (none, off by /private/var/tmp/hwdec-off, too large or too small a picture) */
struct hwdec *hwdec_open(bool hevc, uint32_t width, uint32_t height, const uint8_t *record, size_t record_size);
/* one sample (NAL units behind their lengths). HWDEC_PICTURE: hwdec_copy() must follow. HWDEC_FAILED: for another decoder, from the next key frame */
int hwdec_decode(struct hwdec *h, const uint8_t *data, size_t size, uint64_t tag);
/* the picture into two planes (NV12, or ten bits at the top of sixteen), at most width x height; y NULL: not wanted */
bool hwdec_copy(struct hwdec *h, void *y, size_t y_stride, void *uv, size_t uv_stride, uint32_t width, uint32_t height);
void hwdec_close(struct hwdec *h);
#endif
