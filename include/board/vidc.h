/*
 * /dev/hakios-vidc: the video chip's decoder for Darwin (boot-arg vidc=4; bsd/dev/board/vidc_sm8650.c). Every open() is a decoder of its own:
 *
 *   HAKIOS_VIDC_OPEN     the codec and the pictures' size as the stream's headers give it. ENODEV: not for this decoder (too large, no memory, no chip)
 *   HAKIOS_VIDC_DECODE   one packet (Annex B for H.264 and HEVC, the parameter sets before the first), and the picture that came of it, in the order
 *                        of decoding. `picture' is the caller's until it is copied
 *   HAKIOS_VIDC_COPY     a picture into the caller's two planes (NV12; of ten bits P010, the bits at the top), and back to the chip. y 0: only back
 *   close()              the decoder ended
 */
#ifndef _SYS_HAKIOS_VIDC_H_
#define _SYS_HAKIOS_VIDC_H_

#include <stdint.h>
#include <sys/ioccom.h>

#define HAKIOS_VIDC_DEVICE      "/dev/hakios-vidc"

enum { HAKIOS_VIDC_H264, HAKIOS_VIDC_HEVC, HAKIOS_VIDC_VP9 };
enum {
	HAKIOS_VIDC_PICTURE,            /* there is a picture */
	HAKIOS_VIDC_NOTHING,            /* taken, and no picture of it (parameter sets, a broken one) */
	HAKIOS_VIDC_CHANGED,            /* the stream is another now (width, height: its own): a new decoder is needed, and this packet again */
	HAKIOS_VIDC_FAILED,             /* this decoder is at its end */
};

struct hakios_vidc_open {
	uint32_t codec, width, height, reserved;
};
struct hakios_vidc_decode {
	uint64_t data;                  /* in: the packet, ... */
	uint32_t size, status;          /* ... its size; out: HAKIOS_VIDC_PICTURE ... */
	uint64_t tag;                   /* in: anything; out: that of the packet the picture is of */
	uint32_t picture, width, height, bits;  /* out: which, the visible size, 8 or 10 */
};
struct hakios_vidc_copy {
	uint32_t picture, width, height, reserved;      /* (no more than this is written) */
	uint64_t y, uv;
	uint64_t y_stride, uv_stride;
};

#define HAKIOS_VIDC_OPEN        _IOW('V', 1, struct hakios_vidc_open)
#define HAKIOS_VIDC_DECODE      _IOWR('V', 2, struct hakios_vidc_decode)
#define HAKIOS_VIDC_COPY        _IOW('V', 3, struct hakios_vidc_copy)

#endif
