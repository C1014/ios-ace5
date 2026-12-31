/*
 * fairplay_absent.c (giuliac, 2026-12-29): in every app, "fairplayd is not there" said at once instead of never. In libhakios-edgeback-app.dylib,
 * which every app loads.
 *
 * fairplayd wants a part of Apple's own hardware: here it starts, finds none and leaves, while launchd keeps its Mach service, so a program
 * that asks it anything waits for good. AppleMediaServicesKitInternal asks it (message 1203) for the first screen of the apps that sell
 * something: Freeform's and Podcasts' main threads stood in that for ever, and their screens stayed white. A lookup of the service that is
 * refused is an answer Apple's code knows: it goes on without. Siri and Location had this already; the App Store's programs had it only
 * where a jailbreak's hooking library is ("NO_FAIRPLAYD: no substrate"), so this is in libhakios-store.dylib as well. Nothing protected opens by this: what needs fairplayd goes without it. fairplaydeviceidentityd, which runs, is left alone.
 */
#include <mach/mach.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define UNKNOWN_SERVICE 1102    /* BOOTSTRAP_UNKNOWN_SERVICE */

extern kern_return_t bootstrap_look_up(mach_port_t bp, const char *name, mach_port_t *port);
extern kern_return_t bootstrap_look_up2(mach_port_t bp, const char *name, mach_port_t *port, pid_t pid, uint64_t flags);

static bool
absent(const char *name)
{
	return name != NULL && ((strncmp(name, "com.apple.fairplayd", 19) == 0 && (name[19] == '\0' || name[19] == '.')) ||
	    strcmp(name, "com.apple.unfreed") == 0);
}

/* the answer; and once a program, on the console, that it was given */
static kern_return_t
refused(mach_port_t *port)
{
	static int said;
	char line[128];
	int fd, n;

	if (__sync_bool_compare_and_swap(&said, 0, 1) && (fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC)) >= 0) {
		n = snprintf(line, sizeof(line), "hakios: %.60s[%d] asks for fairplayd: not there\n", getprogname(), getpid());
		(void)!write(fd, line, (size_t)n);
		close(fd);
	}
	*port = MACH_PORT_NULL;
	return UNKNOWN_SERVICE;
}

static kern_return_t
look_up(mach_port_t bp, const char *name, mach_port_t *port)
{
	return absent(name) ? refused(port) : bootstrap_look_up(bp, name, port);
}

static kern_return_t
look_up2(mach_port_t bp, const char *name, mach_port_t *port, pid_t pid, uint64_t flags)
{
	return absent(name) ? refused(port) : bootstrap_look_up2(bp, name, port, pid, flags);
}

__attribute__((used, section("__DATA,__interpose"))) static struct {
	const void *ours, *theirs;
} lookups[] = {
	{ (const void *)look_up, (const void *)bootstrap_look_up },
	{ (const void *)look_up2, (const void *)bootstrap_look_up2 },
};
