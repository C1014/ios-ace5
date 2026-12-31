/*
 * An add-on's questions for what is not there, answered without an exception (in libhakios-edgeback-app.dylib, every app).
 *
 * (OnePlus Ace 5, 2026-12-30) Facebook with FacebookPlus.dylib kept three CPUs busy while it scrolled, the GPU next to idle. Half of what was
 * left of that (after darwin/tools/objchash.py) was the add-on: for each thing in the feed it asks -valueForKey: for keys the object
 * does not have, and catches the NSUndefinedKeyException. Unwinding each one looks for the image of every frame among dyld's 3500, and the
 * app's threads wait for one another there.
 *
 * So for calls that come from a library in the list below, and only for those: the first time a class has not got a key, the exception goes
 * its way and the pair is remembered; from then on the answer is nil at once, which is what the add-on makes of the exception.
 * A class that answers -valueForUndefinedKey: itself never raised, and is never remembered.
 */
#import <Foundation/Foundation.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <objc/runtime.h>
#include <os/lock.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>

static const char *const add_ons[] = { "FacebookPlus.dylib" };

#define PLACES  32768                   /* a power of two; no more than half of them are used (the feed: 2000 pairs in its first half minute) */

/* read without a lock, ten thousand times a second: a place is written once, the key (an NSString of ours, never let go) before the class */
static struct place { _Atomic uintptr_t cls; const void *key; } places[PLACES];
static unsigned used;
static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
static _Atomic uintptr_t code_from, code_to;                            /* the add-on's __TEXT */
static _Atomic unsigned long long saved, raised;
static id (*old_value_for_key)(id, SEL, NSString *);

static void
say(NSString *text)
{
	const char *line = text.UTF8String;
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);

	if (fd >= 0) {
		(void)write(fd, line, strlen(line));
		close(fd);
	}
}

/* where the pair is, or the free place for it */
static struct place *
place_of(Class cls, NSString *key)
{
	const uintptr_t wanted = (uintptr_t)(__bridge void *)cls;
	size_t at = (wanted >> 4) * 0x9e3779b1u ^ key.hash;

	for (;; at++) {
		struct place *p = &places[at & (PLACES - 1)];
		uintptr_t there = atomic_load_explicit(&p->cls, memory_order_acquire);

		if (there == 0 || (there == wanted && (p->key == (__bridge const void *)key || [(__bridge NSString *)p->key isEqualToString:key]))) {
			return p;
		}
	}
}

static id
new_value_for_key(id self, SEL cmd, NSString *key)
{
	uintptr_t caller = (uintptr_t)__builtin_return_address(0) & 0x7fffffffffull;
	Class cls;
	bool known;

	if (caller < atomic_load_explicit(&code_from, memory_order_relaxed) || caller >= atomic_load_explicit(&code_to, memory_order_relaxed) ||
	    key == nil) {
		return old_value_for_key(self, cmd, key);
	}
	cls = object_getClass(self);
	known = atomic_load_explicit(&place_of(cls, key)->cls, memory_order_relaxed) != 0;
	if (known) {
		atomic_fetch_add_explicit(&saved, 1, memory_order_relaxed);
		return nil;
	}
	@try {
		return old_value_for_key(self, cmd, key);
	} @catch (NSException *e) {
		if ([e.name isEqualToString:NSUndefinedKeyException] && [e.userInfo[@"NSUnknownUserInfoKey"] isEqual:key] &&
		    e.userInfo[@"NSTargetObjectUserInfoKey"] == self) {
			NSString *ours = [key copy];

			atomic_fetch_add_explicit(&raised, 1, memory_order_relaxed);
			os_unfair_lock_lock(&lock);
			struct place *p = place_of(cls, ours);
			if (atomic_load(&p->cls) == 0 && used < PLACES / 2) {
				p->key = CFBridgingRetain(ours);
				atomic_store_explicit(&p->cls, (uintptr_t)(__bridge void *)cls, memory_order_release);
				used++;
			}
			os_unfair_lock_unlock(&lock);
		}
		@throw;
	}
}

static void
tell_later(unsigned times)
{
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
		static unsigned long long before;
		unsigned long long now = atomic_load(&saved);

		if (now != before) {
			say([NSString stringWithFormat:@"hakios: undefined keys: %s[%d]: %llu exceptions saved in 30 s, %llu raised so far, %u pairs known\n",
			    getprogname(), getpid(), now - before, atomic_load(&raised), used]);
			before = now;
		}
		if (times > 1) {
			tell_later(times - 1);
		}
	});
}

static void
image_added(const struct mach_header *header, __unused intptr_t slide)
{
	const char *path = NULL, *name;
	unsigned long size = 0;
	Method method;

	if (code_to != 0) {
		return;
	}
	for (uint32_t i = _dyld_image_count(); i-- > 0 && path == NULL;) {
		path = _dyld_get_image_header(i) == header ? _dyld_get_image_name(i) : NULL;
	}
	name = path != NULL ? strrchr(path, '/') : NULL;
	for (size_t i = 0; name != NULL && i < sizeof(add_ons) / sizeof(add_ons[0]); i++) {
		if (strcmp(name + 1, add_ons[i]) != 0 || getsegmentdata((const struct mach_header_64 *)header, "__TEXT", &size) == NULL) {
			continue;
		}
		method = class_getInstanceMethod([NSObject class], @selector(valueForKey:));
		if (method == NULL) {
			return;
		}
		old_value_for_key = (id (*)(id, SEL, NSString *))method_getImplementation(method);
		atomic_store(&code_from, (uintptr_t)header & 0x7fffffffffull);
		atomic_store(&code_to, ((uintptr_t)header & 0x7fffffffffull) + size);
		method_setImplementation(method, (IMP)new_value_for_key);
		say([NSString stringWithFormat:@"hakios: undefined keys: %s[%d]: %s is here: watched\n", getprogname(), getpid(), add_ons[i]]);
		tell_later(20);
		return;
	}
}

__attribute__((constructor)) static void
undefined_keys_start(void)
{
	/* (looked for by file first: walking the images for each one added is for the app that has it alone) */
	NSString *folder = NSBundle.mainBundle.privateFrameworksPath;

	for (size_t i = 0; i < sizeof(add_ons) / sizeof(add_ons[0]); i++) {
		if (folder != nil && access([folder stringByAppendingPathComponent:@(add_ons[i])].fileSystemRepresentation, F_OK) == 0) {
			_dyld_register_func_for_add_image(image_added);
			return;
		}
	}
}
