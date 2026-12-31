/*
 * libhakios-appwatch.dylib (giuliac, 2026-12-29, DIAGNOSTIC images only; INJECT_MORE names the apps): why an app's screen stays empty.
 * hangwatch.c's watcher, and 5 s and 12 s after the app's start, stuck or not: every thread's place, and what the app has on the
 * screen -- its view controllers and its views, by class, place and hidden or not (no text of theirs). Nothing is changed.
 * With -DDAEMON (libhakios-daemonwatch.dylib): the threads and the services alone, for a program without a screen.
 */
#ifndef DAEMON
#import <UIKit/UIKit.h>
#endif
#import <objc/runtime.h>
#define DEPTH 56         /* (whole stacks: who asked, not only where it waits) */
#include "hangwatch.c"

#ifndef DAEMON
@interface UIViewController (AppWatch)
- (NSString *)_printHierarchy;
@end

static void
tell_views(UIView *view, int depth, int *left)
{
	CGRect f = view.frame;

	if ((*left)-- <= 0) {
		return;
	}
	say("appwatch:   %*s%s (%.0f %.0f %.0f %.0f)%s%s", depth, "", class_getName(object_getClass(view)), f.origin.x, f.origin.y, f.size.width,
	    f.size.height, view.hidden ? " HIDDEN" : "", view.alpha < 0.05 ? " CLEAR" : "");
	for (UIView *sub in view.subviews) {
		tell_views(sub, depth + 1, left);
	}
}

static void
tell_screen(void)
{
	for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
		say("appwatch: %s[%d] scene %s, state %ld", me, getpid(), class_getName(object_getClass(scene)), (long)scene.activationState);
		if (![scene isKindOfClass:[UIWindowScene class]]) {
			continue;
		}
		for (UIWindow *window in ((UIWindowScene *)scene).windows) {
			int left = 60;

			say("appwatch: %s[%d] window %s%s", me, getpid(), class_getName(object_getClass(window)), window.hidden ? " HIDDEN" : "");
			for (NSString *line in [[window.rootViewController _printHierarchy] componentsSeparatedByString:@"\n"]) {
				say("appwatch:   vc %s", line.UTF8String);
			}
			tell_views(window, 0, &left);
		}
	}
}

#endif

/* the services looked up since the start, and what came of it: a wait for an answer is a wait for one of these */
extern kern_return_t bootstrap_look_up2(mach_port_t bp, const char *name, mach_port_t *sp, pid_t pid, uint64_t flags);
extern kern_return_t bootstrap_look_up(mach_port_t bp, const char *name, mach_port_t *sp);
static struct { char name[72]; mach_port_t port; kern_return_t kr; } looked_up[256];
static atomic_int lookups;

static void
noted(const char *name, mach_port_t port, kern_return_t kr)
{
	int i = atomic_fetch_add(&lookups, 1);

	if (i < 256) {
		strlcpy(looked_up[i].name, name != NULL ? name : "?", sizeof(looked_up[i].name));
		looked_up[i].port = port;
		looked_up[i].kr = kr;
	}
}

static kern_return_t
my_look_up2(mach_port_t bp, const char *name, mach_port_t *sp, pid_t pid, uint64_t flags)
{
	kern_return_t kr = bootstrap_look_up2(bp, name, sp, pid, flags);

	noted(name, kr == 0 && sp != NULL ? *sp : 0, kr);
	return kr;
}

static kern_return_t
my_look_up(mach_port_t bp, const char *name, mach_port_t *sp)
{
	kern_return_t kr = bootstrap_look_up(bp, name, sp);

	noted(name, kr == 0 && sp != NULL ? *sp : 0, kr);
	return kr;
}
__attribute__((used, section("__DATA,__interpose"))) static struct { const void *mine, *theirs; } swaps[] = {
	{ (const void *)my_look_up2, (const void *)bootstrap_look_up2 },
	{ (const void *)my_look_up, (const void *)bootstrap_look_up },
};

static void
tell_ports(void)
{
	int n = atomic_load(&lookups);

	for (int i = 0; i < n && i < 256; i++) {
		say("appwatch: %s[%d] looked up %s: port %#x, %d", me, getpid(), looked_up[i].name, looked_up[i].port, looked_up[i].kr);
	}
	/* the main thread's message: where it goes (x0 of mach_msg2_trap is the buffer; x5's low half or the header has the port) */
	arm_thread_state64_t ts;
	mach_msg_type_number_t sc = ARM_THREAD_STATE64_COUNT;

	if (thread_get_state(main_thread, ARM_THREAD_STATE64, (thread_state_t)&ts, &sc) == KERN_SUCCESS) {
		say("appwatch: %s[%d] main: x0 %#llx x1 %#llx x2 %#llx x3 %#llx x4 %#llx x5 %#llx x6 %#llx x7 %#llx x16 %lld", me, getpid(), ts.__x[0],
		    ts.__x[1], ts.__x[2], ts.__x[3], ts.__x[4], ts.__x[5], ts.__x[6], ts.__x[7], (long long)ts.__x[16]);
	}
}

static void *
late_looks(void *arg)
{
	(void)arg;
	for (int look = 0; look < 2; look++) {
		sleep(look == 0 ? 5 : 7);
		say("appwatch: %s[%d] look %d", me, getpid(), look + 1);
		look_all();
		tell_ports();
#ifndef DAEMON
		dispatch_async(dispatch_get_main_queue(), ^{
			tell_screen();
		});
#endif
	}
	return NULL;
}

__attribute__((constructor)) static void
appwatch_start(void)
{
	pthread_t t;

	if (pthread_create(&t, NULL, late_looks, NULL) == 0) {
		pthread_detach(t);
	}
}
