/*
 * vt_test: videos decoded as an application has them decoded, by VideoToolbox (VTDecompressionSession), for a job list:
 *
 *   vt_test CLIP [TIMES]    CLIP: a test clip of tools/giuliac/vidc-clips.py (H.264 or HEVC), TIMES over (default 1)
 *
 * Every picture's CRC against FFmpeg's in the clip, and how long it took. Nothing is shown and nothing is kept. Which decoder it was is in the
 * log ("hakios: video: ...": hwdec, or FFmpeg).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <mach/mach_time.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct clip { uint32_t magic, codec, width, height, packets, pictures, depth, unused; };

static const struct clip *clip;
static const uint32_t *crcs;
static unsigned came, same, failed, dropped;
static uint32_t table[256];

static uint32_t
crc(uint32_t c, const uint8_t *p, size_t n)
{
	c = ~c;
	while (n-- > 0) {
		c = table[(c ^ *p++) & 255] ^ c >> 8;
	}
	return ~c;
}

static void
picture(void *a, void *b, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime time, CMTime duration)
{
	uint32_t c = 0;

	(void)a, (void)b, (void)time, (void)duration;
	if (status != noErr || image == NULL) {
		failed += status != noErr;
		dropped += status == noErr;
		if (failed + dropped <= 3) {
			fprintf(stderr, "vt_test: no picture: %d, flags %#x\n", (int)status, (unsigned)flags);
		}
		return;
	}
	CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
	for (size_t plane = 0; plane < 2; plane++) {
		const uint8_t *base = CVPixelBufferGetBaseAddressOfPlane(image, plane);
		const size_t stride = CVPixelBufferGetBytesPerRowOfPlane(image, plane);

		for (uint32_t y = 0; y < clip->height >> plane; y++) {
			c = crc(c, base + y * stride, clip->width * (clip->depth == 10 ? 2 : 1));
		}
	}
	CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
	came++;
	for (uint32_t i = 0; i < clip->pictures; i++) {
		if (crcs[i] == c) {
			same++;
			break;
		}
	}
}

/* the packet's units behind their lengths instead of start codes; the parameter sets into sets[] */
static size_t
convert(const uint8_t *in, size_t size, uint8_t *out, const uint8_t *sets[3], size_t set_sizes[3])
{
	size_t at = 0, n = 0;

	while (at + 3 < size) {
		size_t start, end;

		while (at + 3 < size && !(in[at] == 0 && in[at + 1] == 0 && in[at + 2] == 1)) {
			at++;
		}
		start = at + 3;
		for (end = start; end + 2 < size && !(in[end] == 0 && in[end + 1] == 0 && in[end + 2] <= 1); end++) {
		}
		if (end + 2 >= size) {
			end = size;
		}
		at = end;
		if (start >= end) {
			break;
		}
		const unsigned type = clip->codec == 1 ? (in[start] >> 1) & 63 : in[start] & 31;
		const int set = clip->codec == 1 ? (type >= 32 && type <= 34 ? (int)type - 32 : -1) : type == 7 ? 0 : type == 8 ? 1 : -1;

		if (set >= 0) {
			sets[set] = in + start;
			set_sizes[set] = end - start;
			continue;
		}
		out[n] = (uint8_t)((end - start) >> 24);
		out[n + 1] = (uint8_t)((end - start) >> 16);
		out[n + 2] = (uint8_t)((end - start) >> 8);
		out[n + 3] = (uint8_t)(end - start);
		memcpy(out + n + 4, in + start, end - start);
		n += 4 + end - start;
	}
	return n;
}

int
main(int argc, char **argv)
{
	FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
	const int times = argc > 2 ? atoi(argv[2]) : 1;
	static uint8_t file[8 << 20];
	const uint32_t *sizes;
	const uint8_t *data, *sets[3] = { NULL };
	size_t set_sizes[3] = { 0 };
	CMVideoFormatDescriptionRef format = NULL;
	VTDecompressionSessionRef session = NULL;
	OSStatus status;
	uint64_t began;

	setvbuf(stderr, NULL, _IOLBF, 0);
	for (uint32_t i = 0; i < 256; i++) {
		uint32_t c = i;

		for (int k = 0; k < 8; k++) {
			c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0);
		}
		table[i] = c;
	}
	clip = (const struct clip *)file;
	if (f == NULL || fread(file, 1, sizeof(file), f) < sizeof(*clip) || clip->magic != 0x43444956 || clip->codec > 1) {
		fprintf(stderr, "vt_test: no clip\n");
		return 1;
	}
	crcs = (const uint32_t *)(clip + 1);
	sizes = crcs + clip->pictures;
	data = (const uint8_t *)(sizes + clip->packets);
	(void)convert(data, sizes[0], malloc(sizes[0] + 256), sets, set_sizes);
	status = clip->codec == 1 ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, 3, sets, set_sizes, 4, NULL, &format) :
	    CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, 2, sets, set_sizes, 4, &format);
	if (status != noErr) {
		fprintf(stderr, "vt_test: format: %d\n", (int)status);
		return 1;
	}
	{
		int32_t nv12 = clip->depth == 10 ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
		CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt32Type, &nv12);
		const void *key = kCVPixelBufferPixelFormatTypeKey, *value = number;
		CFDictionaryRef attributes = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		const VTDecompressionOutputCallbackRecord callback = { picture, NULL };

		status = VTDecompressionSessionCreate(NULL, format, NULL, attributes, &callback, &session);
	}
	if (status != noErr) {
		fprintf(stderr, "vt_test: session: %d\n", (int)status);
		return 1;
	}
	began = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	for (int t = 0; t < times; t++) {
		const uint8_t *p = data;

		for (uint32_t i = 0; i < clip->packets; p += sizes[i++]) {
			uint8_t *unit = malloc(sizes[i] + 256);
			const size_t n = convert(p, sizes[i], unit, sets, set_sizes);
			CMBlockBufferRef block = NULL;
			CMSampleBufferRef sample = NULL;
			const CMSampleTimingInfo timing = { CMTimeMake(1, 24), CMTimeMake(t * (int)clip->packets + (int)i, 24), kCMTimeInvalid };

			CMBlockBufferCreateWithMemoryBlock(NULL, unit, n, kCFAllocatorMalloc, NULL, 0, n, 0, &block);
			CMSampleBufferCreateReady(NULL, block, format, 1, 1, &timing, 1, &n, &sample);
			status = VTDecompressionSessionDecodeFrame(session, sample, 0, NULL, NULL);
			if (status != noErr && i < 3) {
				fprintf(stderr, "vt_test: decode: %d\n", (int)status);
			}
			CFRelease(sample);
			CFRelease(block);
		}
	}
	VTDecompressionSessionWaitForAsynchronousFrames(session);
	fprintf(stderr, "vt_test: %s %ux%u, %d x %u packets: %u pictures, %u THE SAME AS FFMPEG'S, %u failed, %u dropped, %.2f ms each\n",
	    clip->codec == 1 ? "HEVC" : "H.264", clip->width, clip->height, times, clip->packets, came, same, failed, dropped,
	    (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - began) / 1e6 / (times * clip->packets));
	VTDecompressionSessionInvalidate(session);
	return same == came && came == (unsigned)times * clip->packets ? 0 : 1;
}
