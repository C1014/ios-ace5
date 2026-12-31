/*
 * Why mediaplaybackd ended itself. CoreMedia watches each request a player sends it; one that takes too long ends the whole service on purpose
 * ("Self-terminating due to XPC timeout"), and every application's music and video stops with an error (2026-12-31: YouTube Music's video
 * mode, the App Store's previews). The thread that dies is the watchdog's, so its stack says nothing: this prints CoreMedia's own message, which
 * names the request, and the stack of every thread that is not idle. In libhakios-videodec.dylib, for mediaplaybackd alone; nothing is done
 * until the service is ending anyway. Lines: "hakios: media stuck: ...".
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STRIP(a)        ((a) & 0x0000007fffffffffULL)
#define DEPTH           24

static int console = -1;

static void
say(const char *format, ...)
{
	char line[500];
	int n = snprintf(line, sizeof(line), "hakios: media stuck: ");
	va_list ap;

	va_start(ap, format);
	n += vsnprintf(line + n, sizeof(line) - (size_t)n, format, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 2) {
		n = (int)sizeof(line) - 2;
	}
	line[n++] = '\n';
	(void)write(console, line, (size_t)n);
}

/* what the libraries left for a crash report (struct crashreporter_annotations_t: version, message, ...) */
static void
messages(void)
{
	for (uint32_t i = 0; i < _dyld_image_count(); i++) {
		const struct mach_header_64 *header = (const struct mach_header_64 *)_dyld_get_image_header(i);
		static const char *const segments[] = { "__DATA", "__DATA_DIRTY", "__AUTH" };

		for (int k = 0; k < 3; k++) {
			unsigned long size = 0;
			uint64_t *info = (uint64_t *)getsectiondata(header, segments[k], "__crash_info", &size);

			if (info != NULL && size >= 16 && info[1] != 0) {
				say("%s", (const char *)info[1]);
			}
		}
	}
}

static void
stack(thread_t thread, unsigned number)
{
	pthread_t p = pthread_from_mach_thread_np(thread);
	arm_thread_state64_t state;
	mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
	uint64_t at[DEPTH], low = 0, high = 0;
	char name[64] = "";
	int n = 0;

	if (p == NULL) {
		return;
	}
	pthread_getname_np(p, name, sizeof(name));
	high = (uint64_t)pthread_get_stackaddr_np(p);
	low = high - pthread_get_stacksize_np(p);
	if (thread_suspend(thread) != KERN_SUCCESS) {
		return;
	}
	if (thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&state, &count) == KERN_SUCCESS) {
		uint64_t fp = STRIP(arm_thread_state64_get_fp(state));

		at[n++] = STRIP(arm_thread_state64_get_pc(state));
		at[n++] = STRIP(arm_thread_state64_get_lr(state));
		while (n < DEPTH && (fp & 7) == 0 && fp >= low && fp + 16 <= high) {
			uint64_t next = STRIP(((uint64_t *)fp)[0]), back = STRIP(((uint64_t *)fp)[1]);

			if (back == 0) {
				break;
			}
			at[n++] = back;
			if (next <= fp) {
				break;
			}
			fp = next;
		}
	}
	thread_resume(thread);
	/* names only now, with the thread running again: it may have held dyld's lock */
	for (int i = 0; i < n; i++) {
		Dl_info info;

		if (dladdr((void *)at[i], &info) == 0 || info.dli_fname == NULL) {
			say("%u '%s' #%d 0x%llx", number, name, i, at[i]);
			continue;
		}
		if (i == 0 && info.dli_sname != NULL && strstr(info.dli_sname, "workq_kernreturn") != NULL) {
			return;         /* a worker with nothing to do */
		}
		const char *image = strrchr(info.dli_fname, '/');
		say("%u '%s' #%d 0x%llx %s %s+%llu", number, name, i, at[i], image != NULL ? image + 1 : info.dli_fname,
		    info.dli_sname != NULL ? info.dli_sname : "?", at[i] - (uint64_t)(info.dli_sname != NULL ? info.dli_saddr : info.dli_fbase));
	}
}

static void
ending(int number)
{
	static volatile int once;
	thread_act_array_t threads;
	mach_msg_type_number_t count = 0;
	thread_t self = mach_thread_self();

	signal(number, SIG_DFL);
	if (!__sync_lock_test_and_set(&once, 1) && (console = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK)) >= 0) {
		messages();
		if (task_threads(mach_task_self(), &threads, &count) == KERN_SUCCESS) {
			say("%u threads", count);
			for (mach_msg_type_number_t i = 0; i < count; i++) {
				if (threads[i] != self) {
					stack(threads[i], i);
				}
			}
		}
		say("end");
		close(console);
	}
	/* back to the same instruction, which now ends the process as it would have */
}

__attribute__((constructor))
static void
hakios_media_stuck_init(void)
{
	if (strcmp(getprogname(), "mediaplaybackd") == 0) {
		signal(SIGTRAP, ending);
	}
}
