/*
 * ml_on_cpu.c (giuliac, 2026-12-29): libhakios-mlcpu.dylib, in the programs that show videos out of the library (etc/inject.conf).
 *
 * Opening a screen recording ended Photos: it runs a neural network over the video with Espresso, on the GPU, and MetalPerformanceShaders
 * asserts without MPSNeuralNetwork's kernels ("metallib not found: default.metallib for identifier com.apple.MetalPerformanceShaders.
 * MPSNeuralNetwork"), which the system image leaves out with Espresso's own and MPSNDArray's (darwin/tools/mkimage26.py METAL_LEFT_OUT).
 *
 * Espresso has the answer itself: adjust_espresso_engine(engine &, device &), which every way to a context goes through, makes any engine
 * the processor's (0, device -1) in a virtual machine. That function is taken over where it is, for the GPU's engine (5) only: the Neural
 * Engine's stays refused, as it is on this phone. (__DATA,__interpose on espresso_create_context was not reached: the shared cache's own
 * calls do not go through it, as components/video/src/vtparavirt.c found before.) It is found by its distance from
 * espresso_create_context, and left alone unless its code is the one known.
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ADJUST_FROM_CREATE      0x1e4   /* 0x195046848 - 0x195046664 in this cache */
enum { ENGINE_CPU = 0, ENGINE_GPU = 5 };

extern void *espresso_create_context(uint32_t engine, int32_t device);

static void
say(const char *format, ...)
{
	char line[200];
	va_list ap;
	int n = snprintf(line, sizeof(line), "hakios: mlcpu: %s[%d]: ", getprogname(), getpid()), fd;

	va_start(ap, format);
	n += vsnprintf(line + n, sizeof(line) - (size_t)n - 1, format, ap);
	va_end(ap);
	n = n < (int)sizeof(line) - 1 ? n : (int)sizeof(line) - 2;
	line[n++] = '\n';
	if ((fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK)) >= 0) {
		(void)write(fd, line, (size_t)n);
		close(fd);
	}
}

static void
adjust(uint32_t *engine, int32_t *device)
{
	static unsigned told;

	if (told < 8) {
		told++;
		say("a neural network's engine %u%s", *engine, *engine == ENGINE_GPU ? ": on the processor, not the GPU" : ": as asked");
	}
	if (*engine == ENGINE_GPU) {
		*engine = ENGINE_CPU;
		*device = -1;
	}
}

__attribute__((constructor)) static void
begin(void)
{
	/* ldr w8,[x0]; mov w9,#0x2716; cmp w8,w9; b.eq <its ret>; pacibsp */
	static const uint32_t known[] = { 0xb9400008, 0x5284e2c9, 0x6b09011f, 0x54000700, 0xd503237f };
	void *create = dlsym(RTLD_DEFAULT, "espresso_create_context");
	uintptr_t to = (uintptr_t)__builtin_ptrauth_strip((void *)adjust, 0), at, page;
	uint32_t code[4] = { 0x58000050, 0xd61f0200, (uint32_t)to, (uint32_t)(to >> 32) };     /* ldr x16, 8; br x16; .quad ours */
	kern_return_t kr;

	if (create == NULL) {
		create = (void *)espresso_create_context;
	}
	at = (uintptr_t)__builtin_ptrauth_strip(create, 0) + ADJUST_FROM_CREATE;
	page = at & ~(uintptr_t)(vm_page_size - 1);
	if (memcmp((const void *)at, known, sizeof(known)) != 0 || ((at + sizeof(code) - 1) & ~(uintptr_t)(vm_page_size - 1)) != page) {
		say("Espresso's code is not the one known: left alone");
		return;
	}
	kr = vm_protect(mach_task_self(), page, vm_page_size, false, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE | VM_PROT_COPY);
	if (kr != KERN_SUCCESS) {
		kr = vm_protect(mach_task_self(), page, vm_page_size, false, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	}
	if (kr != KERN_SUCCESS) {
		say("Espresso's code cannot be changed (%d)", kr);
		return;
	}
	/* the address first, the branch last */
	((volatile uint32_t *)at)[2] = code[2];
	((volatile uint32_t *)at)[3] = code[3];
	((volatile uint32_t *)at)[1] = code[1];
	((volatile uint32_t *)at)[0] = code[0];
	(void)vm_protect(mach_task_self(), page, vm_page_size, false, VM_PROT_READ | VM_PROT_EXECUTE);
	sys_icache_invalidate((void *)at, sizeof(code));
	say("the GPU's neural networks go to the processor");
}
