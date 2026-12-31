/*
 * libhakios-signinwatch.dylib (giuliac, 2026-12-29): why an Apple Account sign-in ends, told without anything of the account's. It changes
 * nothing. In the processes etc/inject.conf names (akd, accountsd, appleaccountd, Preferences):
 *  - an NSError made in one of the sign-in's domains: its domain and code, NOT its userInfo (addresses and messages are in there);
 *  - a keychain item that is refused: the status, Apple's own service name (com.apple....), the protection class, whether it has an access
 *    control. NOT the account, the value or any other attribute.
 * Lines: "hakios-signin: NAME[PID]: ...", each kind at most 6 times.
 */
#import <Foundation/Foundation.h>
#import <Security/Security.h>
#import <objc/runtime.h>
#include <fcntl.h>
#include <os/lock.h>
#include <string.h>
#include <unistd.h>

static void
say(const char *what)
{
	static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
	static struct { uint32_t hash, times; } seen[128];
	char line[320];
	uint32_t hash = 2166136261u;
	bool tell = false;
	int n, fd;

	for (const char *c = what; *c != 0; c++) {
		hash = (hash ^ (uint8_t)*c) * 16777619u;
	}
	os_unfair_lock_lock(&lock);
	for (unsigned i = 0; i < 128; i++) {
		if (seen[i].times == 0 || seen[i].hash == hash) {
			seen[i].hash = hash;
			tell = seen[i].times++ < 6;
			break;
		}
	}
	os_unfair_lock_unlock(&lock);
	if (!tell) {
		return;
	}
	n = snprintf(line, sizeof(line), "hakios-signin: %s[%d]: %s\n", getprogname(), getpid(), what);
	if (n > (int)sizeof(line) - 1) {
		n = sizeof(line) - 1;
	}
	if ((fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK)) >= 0) {
		(void)write(fd, line, (size_t)n);
		close(fd);
	}
}

/* ---- the errors ---- */

static id (*original_error)(id, SEL, NSString *, NSInteger, NSDictionary *);

static id
error_made(id self, SEL sel, NSString *domain, NSInteger code, NSDictionary *info)
{
	static const char *const ours[] = { "AK", "com.apple.AuthKit", "com.apple.akd", "AA", "com.apple.appleaccount", "com.apple.accounts",
		"com.apple.cdp", "CDP", "ADI", "com.apple.adi", "Anisette", "com.apple.DeviceIdentity", "com.apple.MobileActivation",
		"com.apple.gs", "NSURLErrorDomain", "NSOSStatusErrorDomain", "com.apple.security" };
	char name[96];

	/* (a domain is a constant of the maker's; the prefixes keep everything else out) */
	if ([domain isKindOfClass:[NSString class]] && [domain getCString:name maxLength:sizeof(name) encoding:NSUTF8StringEncoding]) {
		for (unsigned i = 0; i < sizeof(ours) / sizeof(ours[0]); i++) {
			if (strncmp(name, ours[i], strlen(ours[i])) == 0) {
				char text[160];

				snprintf(text, sizeof(text), "error %s %ld", name, (long)code);
				say(text);
				break;
			}
		}
	}
	return original_error(self, sel, domain, code, info);
}

/* ---- the keychain ---- */

static void
refused(const char *what, CFDictionaryRef item, CFDictionaryRef other, OSStatus status)
{
	char service[96] = "(not Apple's)", class[24] = "(none)", text[256];
	const void *v;

	if (status == errSecSuccess || status == errSecItemNotFound || status == errSecDuplicateItem || item == NULL) {
		return;
	}
	if ((v = CFDictionaryGetValue(item, kSecAttrService)) != NULL && CFGetTypeID(v) == CFStringGetTypeID() &&
	    CFStringHasPrefix(v, CFSTR("com.apple.")) && CFStringFind(v, CFSTR("@"), 0).location == kCFNotFound) {
		(void)CFStringGetCString(v, service, sizeof(service), kCFStringEncodingUTF8);
	}
	if (((v = CFDictionaryGetValue(item, kSecAttrAccessible)) != NULL ||
	    (other != NULL && (v = CFDictionaryGetValue(other, kSecAttrAccessible)) != NULL)) && CFGetTypeID(v) == CFStringGetTypeID()) {
		(void)CFStringGetCString(v, class, sizeof(class), kCFStringEncodingUTF8);
	}
	snprintf(text, sizeof(text), "keychain %s refused: %d, service %s, class %s, access control %s", what, (int)status, service, class,
	    CFDictionaryContainsKey(item, kSecAttrAccessControl) || (other != NULL && CFDictionaryContainsKey(other, kSecAttrAccessControl)) ?
	    "yes" : "no");
	say(text);
}

static OSStatus
add(CFDictionaryRef item, CFTypeRef *result)
{
	OSStatus status = SecItemAdd(item, result);

	refused("add", item, NULL, status);
	return status;
}

static OSStatus
update(CFDictionaryRef query, CFDictionaryRef to)
{
	OSStatus status = SecItemUpdate(query, to);

	refused("update", query, to, status);
	return status;
}

__attribute__((used, section("__DATA,__interpose"))) static struct { const void *ours, *theirs; } interposed[] = {
	{ (const void *)add, (const void *)SecItemAdd },
	{ (const void *)update, (const void *)SecItemUpdate },
};

__attribute__((constructor)) static void
begin(void)
{
	Method m = class_getInstanceMethod([NSError class], @selector(initWithDomain:code:userInfo:));

	if (m != NULL) {
		original_error = (id (*)(id, SEL, NSString *, NSInteger, NSDictionary *))method_getImplementation(m);
		method_setImplementation(m, (IMP)error_made);
	}
	say(m != NULL ? "watching (errors' names and numbers only)" : "watching the keychain only");
}
