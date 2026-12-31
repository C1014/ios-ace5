/*
 * Why an application ended by an exception of its own: one line on /dev/console with its name and reason, then where it was thrown. In
 * libhakios-edgeback-app.dylib, so in every application that was installed (2026-12-31: Messenger, "abort" at every start and no word why).
 *
 * Under the application's own handler, not in its place: NSSetUncaughtExceptionHandler() is what crash reporters set, the last one wins, and
 * they all do. This is the Objective-C runtime's, which calls CoreFoundation's, which calls theirs. What it says stays on the phone: the console
 * is the kernel's log.
 */
#import <Foundation/Foundation.h>
#include <fcntl.h>
#include <objc/objc-exception.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static objc_uncaught_exception_handler before;

static void
console(int fd, const char *text)
{
	char line[700];
	int n = snprintf(line, sizeof(line), "hakios: uncaught: %s[%d]: %s\n", getprogname(), getpid(), text);

	if (n >= (int)sizeof(line)) {
		n = (int)sizeof(line) - 1;
		line[n - 1] = '\n';
	}
	(void)write(fd, line, (size_t)n);
}

static void
uncaught(id thrown)
{
	static volatile int once;
	int fd;

	if (!__sync_lock_test_and_set(&once, 1) && (fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK)) >= 0) {
		@autoreleasepool {
			if ([thrown isKindOfClass:[NSException class]]) {
				NSException *e = thrown;
				unsigned n = 0;

				console(fd, [NSString stringWithFormat:@"%@: %@", e.name, e.reason].UTF8String ?: "?");
				for (NSString *frame in e.callStackSymbols) {
					if (n++ == 14) {
						break;
					}
					console(fd, frame.UTF8String ?: "?");
				}
			} else {
				console(fd, object_getClassName(thrown));
			}
		}
		close(fd);
	}
	if (before != NULL) {
		before(thrown);
	}
}

__attribute__((constructor))
static void
hakios_uncaught_init(void)
{
	before = objc_setUncaughtExceptionHandler(uncaught);
}
