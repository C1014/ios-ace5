/*
 * libhakios-sdfwatch.dylib (giuliac, 2026-12-30, DIAGNOSTIC images only; INJECT_MORE names the programs): what the lock screen's clock is
 * drawn from. CoreAnimation makes a distance field of a glyph's picture (CASDFGenerator: a jump flood, the distance, its slope) and hands it
 * to a CASDFElementLayer; the glass in the digits is that field's slope. Said here: what is asked of the generator, what comes back (size,
 * bits, how many different distances a row through it has, how long the longest run of one value is), and what the layers are given.
 * Nothing is changed.
 */
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceRef.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <execinfo.h>
#include <fcntl.h>
#include <stdarg.h>
#include <unistd.h>

static void __attribute__((format(printf, 1, 2)))
say(const char *format, ...)
{
	char line[600];
	va_list list;
	int at = snprintf(line, sizeof(line), "sdfwatch: %s[%d]: ", getprogname(), getpid()), fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);

	va_start(list, format);
	at += vsnprintf(line + at, sizeof(line) - (size_t)at - 1, format, list);
	va_end(list);
	at = at > (int)sizeof(line) - 2 ? (int)sizeof(line) - 2 : at;
	line[at++] = '\n';
	if (fd >= 0) {
		(void)!write(fd, line, (size_t)at);
		close(fd);
	}
}

static double
half(uint16_t h)
{
	int e = h >> 10 & 31;
	double m = h & 1023, v = e == 0 ? ldexp(m, -24) : e == 31 ? (m != 0 ? NAN : INFINITY) : ldexp(1024 + m, e - 25);

	return h & 0x8000 ? -v : v;
}

/* one row and one column of a picture's channels: how many values, the longest run, the least and the most */
static void
tell_picture(const char *what, CGImageRef image)
{
	if (image == NULL) {
		say("%s: NO PICTURE", what);
		return;
	}
	const size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image), row = CGImageGetBytesPerRow(image), bits = CGImageGetBitsPerComponent(image),
	    each = CGImageGetBitsPerPixel(image);
	const CGBitmapInfo info = CGImageGetBitmapInfo(image);

	say("%s: %zux%zu, %zu bits a part, %zu a pixel, info %#x%s", what, w, h, bits, each, info, info & kCGBitmapFloatComponents ? " (float)" : "");
	CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(image));
	if (data != NULL && bits == 10 && each == 32 && (size_t)CFDataGetLength(data) >= row * h) {     /* x2 R10 G10 B10, in a word */
		const uint32_t *words = (const uint32_t *)(const void *)(CFDataGetBytePtr(data) + h / 2 * row);
		char line[500];
		size_t from = 0;

		while (from + 64 < w && (words[from] >> 20 & 1023) == (words[from + 1] >> 20 & 1023)) {
			from++;
		}
		for (int c = 0; c < 3; c++) {
			line[0] = 0;
			for (size_t x = from; x < MIN(w, from + 60); x++) {
				snprintf(line + strlen(line), sizeof(line) - strlen(line), " %u", words[x] >> (20 - 10 * c) & 1023);
			}
			say("%s:   part %d of the middle row from %zu:%s", what, c, from, line);
		}
		CFRelease(data);
		return;
	}
	if (data == NULL || (size_t)CFDataGetLength(data) < row * h || (bits != 8 && bits != 16)) {
		say("%s: its bytes are not given (%ld)", what, data != NULL ? (long)CFDataGetLength(data) : -1l);
	} else {
		const uint8_t *bytes = CFDataGetBytePtr(data);
		const size_t parts = MIN(each / bits, 4), size = bits / 8;

		for (size_t c = 0; c < parts; c++) {
			size_t values = 0, run = 0, longest = 0, bad = 0;
			double least = INFINITY, most = -INFINITY, was = NAN;

			for (size_t x = 0; x < w; x++) {
				const uint8_t *p = bytes + h / 2 * row + x * each / 8 + c * size;
				const uint16_t raw = size == 2 ? *(const uint16_t *)(const void *)p : *p;
				const double v = size == 2 && (info & kCGBitmapFloatComponents) ? half(raw) : raw;

				if (!isfinite(v)) {
					bad++;
					continue;
				}
				run = v == was ? run + 1 : 1;
				values += v != was;
				longest = MAX(longest, run);
				least = MIN(least, v), most = MAX(most, v), was = v;
			}
			say("%s:   part %zu along the middle row: %zu steps, the longest run of one value %zu, from %g to %g, %zu not numbers", what, c, values, longest, least, most, bad);
		}
	}
	if (data != NULL) {
		CFRelease(data);
	}
}

@interface NSObject (SdfWatch)
- (long)outputBitDepth;
- (double)padding;
- (double)maximumDistance;
- (BOOL)includeGradient;
- (double)gradientSmoothing;
- (double)zeroValueDistance;
- (double)oneValueDistance;
- (double)contentsZeroValueDistance;
- (double)contentsOneValueDistance;
@end

static CGImageRef (*was_generate)(id, SEL, id, CGImageRef);
static CGImageRef
generate(id self, SEL sel, NSObject *request, CGImageRef image)
{
	static unsigned times;
	CGImageRef out = was_generate(self, sel, request, image);

	if (__atomic_fetch_add(&times, 1, __ATOMIC_RELAXED) < 12) {
		say("asked: depth %ld, padding %g, furthest %g, slope %d, smoothed %g, distances %g to %g", [request outputBitDepth], [request padding],
		    [request maximumDistance], [request includeGradient], [request gradientSmoothing], [request zeroValueDistance], [request oneValueDistance]);
		tell_picture("  in", image);
		tell_picture("  out", out);
	}
	return out;
}

static void (*was_contents)(id, SEL, id);
static void
contents(CALayer *self, SEL sel, id what)
{
	static unsigned times;

	was_contents(self, sel, what);
	if (what != nil && [self isKindOfClass:objc_getClass("CASDFElementLayer")] && __atomic_fetch_add(&times, 1, __ATOMIC_RELAXED) < 16) {
		const CFTypeID type = CFGetTypeID((__bridge CFTypeRef)what);

		say("a %s is given a %s, %gx%g points at %g, distances %g to %g", object_getClassName(self), object_getClassName(what), self.bounds.size.width,
		    self.bounds.size.height, self.contentsScale, [(NSObject *)self contentsZeroValueDistance], [(NSObject *)self contentsOneValueDistance]);
		void *frames[24];
		int depth = times <= 3 ? backtrace(frames, 24) : 0;
		char **names = depth > 0 ? backtrace_symbols(frames, depth) : NULL;
		for (int i = 1; names != NULL && i < depth; i++) {
			say("    by %s", names[i]);
		}
		free(names);
		if (type == CGImageGetTypeID()) {
			tell_picture("  given", (__bridge CGImageRef)what);
		}
	}
}

static void *
take(const char *class, SEL sel, void *mine)
{
	Method m = class_getInstanceMethod(objc_getClass(class), sel);

	say("%s %s: %s", class, sel_getName(sel), m != NULL ? "watched" : "NOT THERE");
	return m != NULL ? (void *)method_setImplementation(m, (IMP)mine) : NULL;
}

/* (the window server) the textures made of the digits' pictures: of what surface, read as what */
static bool
digits(MTLTextureDescriptor *d)
{
	return d.width >= 480 && d.width <= 760 && d.height >= 180 && d.height <= 800;
}

static const char *
four(uint32_t f, char into[5])
{
	for (int i = 0; i < 4; i++) {
		into[i] = (char)(f >> (24 - 8 * i));
	}
	into[4] = 0;
	return into;
}

static id (*was_of_surface)(id, SEL, MTLTextureDescriptor *, IOSurfaceRef, NSUInteger);
static id
of_surface(id self, SEL sel, MTLTextureDescriptor *d, IOSurfaceRef surface, NSUInteger plane)
{
	static unsigned times;
	id made = was_of_surface(self, sel, d, surface, plane);
	char name[5];

	if (digits(d) && __atomic_fetch_add(&times, 1, __ATOMIC_RELAXED) < 60) {
		say("texture %zux%zu of surface %u '%s' (%zu bytes a place), read as format %lu, usage %#lx: made as %lu", (size_t)d.width, (size_t)d.height, IOSurfaceGetID(surface),
		    four(IOSurfaceGetPixelFormat(surface), name), IOSurfaceGetBytesPerElement(surface), (unsigned long)d.pixelFormat, (unsigned long)d.usage,
		    (unsigned long)[(id<MTLTexture>)made pixelFormat]);
	}
	return made;
}

static id (*was_plain)(id, SEL, MTLTextureDescriptor *);
static id
plain(id self, SEL sel, MTLTextureDescriptor *d)
{
	static unsigned times;

	if (digits(d) && __atomic_fetch_add(&times, 1, __ATOMIC_RELAXED) < 60) {
		say("texture %zux%zu of its own, format %lu, usage %#lx, storage %lu", (size_t)d.width, (size_t)d.height, (unsigned long)d.pixelFormat, (unsigned long)d.usage,
		    (unsigned long)d.storageMode);
	}
	return was_plain(self, sel, d);
}

static id (*was_view)(id, SEL, MTLPixelFormat) __attribute__((unused));
static id __attribute__((unused))
view(id<MTLTexture> self, SEL sel, MTLPixelFormat format)
{
	static unsigned times;

	if (self.width >= 480 && self.width <= 760 && self.height >= 180 && self.height <= 800 && __atomic_fetch_add(&times, 1, __ATOMIC_RELAXED) < 60) {
		say("a view of a %lux%lu texture of format %lu as %lu", (unsigned long)self.width, (unsigned long)self.height, (unsigned long)self.pixelFormat, (unsigned long)format);
	}
	return was_view(self, sel, format);
}

static void *take(const char *class, SEL sel, void *mine);
static void
watch_device(int tries)
{
	if (objc_getClass("NativeAdrenoMetalDevice") == Nil) {
		if (tries > 0) {
			dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 4), dispatch_get_global_queue(0, 0), ^{ watch_device(tries - 1); });
		}
		return;
	}
	was_of_surface = take("NativeAdrenoMetalDevice", @selector(newTextureWithDescriptor:iosurface:plane:), (void *)of_surface);
	was_plain = take("NativeAdrenoMetalDevice", @selector(newTextureWithDescriptor:), (void *)plain);
}

__attribute__((constructor)) static void
begin(void)
{
	if (strcmp(getprogname(), "backboardd") == 0) {
		watch_device(400);
		return;
	}
	was_generate = take("CASDFGenerator", sel_registerName("generateSDFWithRequest:forImage:"), (void *)generate);
	was_contents = take("CALayer", @selector(setContents:), (void *)contents);
}
