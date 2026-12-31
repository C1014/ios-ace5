/*
 * hakios_adapter.cpp: NativeMetal's calls to its kernel driver (NativeAdrenoABI.h version 2, tunnelled through IOConnectCallStructMethod as
 * { 'NTNL', method, the method's own structure }) carried to HakiosGPU, whose user client speaks Linux's msm requests (selector 0x40 + the
 * request's number). Memory, addresses, submissions, waiting: nothing here looks at a command, a shader or a picture.
 *
 * rust/backend-xnu-adreno/src/transport.rs links against these five names in place of IOKit's own (branch giuliac).
 *   - addresses: the program's own window (drivers/iokit/BoardGPU.cpp, GPU_PARAM_WINDOW_START); BoMap puts a buffer where it says
 *   - told to NativeMetal: host imports, and no more: not the manifests, the status page, coherent memory or UBWC scanout, for which it has
 *     ways of its own when they are not there
 */
#include <IOKit/IOKitLib.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "NativeAdrenoABI.h"

#define TUNNEL_MAGIC    0x4e544e4cu
#define TUNNEL_PROBE    0xffffffffu
#define SEL(nr)         (0x40u + (nr))
enum { MSM_GET_PARAM = 0x00, MSM_GEM_NEW = 0x02, MSM_GEM_INFO = 0x03, MSM_GEM_SUBMIT = 0x06, MSM_WAIT_FENCE = 0x07, GEM_CLOSE = 0x09, HOST_SURFACE = 0x7a, HOST_IMPORT = 0x7c };
enum { PIPE_3D = 0x10, BO_WC = 0x00020000, INFO_SET_IOVA = 4, BO_READ = 1, BO_WRITE = 2, CMD_BUF = 1 };
enum { PARAM_GMEM_SIZE = 2, PARAM_CHIP_ID = 3, PARAM_TIMESTAMP = 5, PARAM_GMEM_BASE = 6, PARAM_FAULTS = 9, PARAM_SUSPENDS = 10, PARAM_BANK_BIT = 0x10,
       PARAM_SWIZZLE = 0x12, PARAM_MACROTILE = 0x13, PARAM_TRAP = 0x14, PARAM_WINDOW_START = 0x4e410001, PARAM_WINDOW_SIZE = 0x4e410002 };
#define GPU_PAGE        16384ull        /* what the kernel makes buffers of */

/* the requests as the kernel has them (Linux's include/uapi/drm/msm_drm.h) */
struct req_param { uint32_t pipe, param; uint64_t value; uint32_t len, pad; };
struct req_new { uint64_t size; uint32_t flags, handle; };
struct req_info { uint32_t handle, info; uint64_t value; uint32_t len, pad; };
struct req_close { uint32_t handle, pad; };
struct req_host { uint64_t address, bytes; uint32_t handle, flags; };
struct req_host_surface { uint32_t handle, surface; };
struct req_bo { uint32_t flags, handle; uint64_t presumed; };
struct req_cmd { uint32_t type, submit_idx, submit_offset, size, pad, nr_relocs; uint64_t relocs; };
struct req_submit { uint32_t flags, fence, nr_bos, nr_cmds; uint64_t bos, cmds; int32_t fence_fd; uint32_t queueid; uint64_t in_syncobjs, out_syncobjs;
	uint32_t nr_in_syncobjs, nr_out_syncobjs, syncobj_stride, pad; };
struct req_wait { uint32_t fence, flags; int64_t sec, nsec; uint32_t queueid, pad; };

struct buffer { uint64_t size, iova; bool live, host; };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static std::vector<buffer> buffers;             /* by the kernel's handle */
static io_connect_t device;

/* The IOSurface whose memory this thread is about to import (0: none's): NativeAdrenoMetalV2.mm says so around its call */
static thread_local uint32_t importing;
extern "C" void
hakios_nm_importing(uint32_t surface)
{
	importing = surface;
}

/* on the console, the first 60 in a process and then every 500th */
static void __attribute__((format(printf, 1, 2)))
say(const char *format, ...)
{
	static unsigned count;
	unsigned n = __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED);
	char line[320];
	va_list list;
	int at, fd;

	if (n >= 60 && n % 500 != 0) {
		return;
	}
	at = snprintf(line, sizeof(line), "nm-adapter[%s %d]: ", getprogname(), getpid());
	va_start(list, format);
	at += vsnprintf(line + at, sizeof(line) - (size_t)at - 1, format, list);
	va_end(list);
	at = at > (int)sizeof(line) - 2 ? (int)sizeof(line) - 2 : at;
	line[at++] = '\n';
	if ((fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC)) < 0) {
		fd = dup(2);
	}
	if (fd >= 0) {
		(void)write(fd, line, (size_t)at);
		close(fd);
	}
}

static kern_return_t
request(uint32_t selector, void *data, size_t size)
{
	size_t back = size;

	return IOConnectCallStructMethod(device, selector, data, size, data, &back);
}

static uint64_t
param(uint32_t which, uint64_t otherwise)
{
	req_param p = { PIPE_3D, which, 0, 0, 0 };

	return request(SEL(MSM_GET_PARAM), &p, sizeof(p)) == KERN_SUCCESS ? p.value : otherwise;
}

static void
note(uint32_t handle, uint64_t size, bool host)
{
	pthread_mutex_lock(&lock);
	if (handle >= buffers.size()) {
		buffers.resize(handle + 256);
	}
	buffers[handle] = buffer{ size, 0, true, host };
	pthread_mutex_unlock(&lock);
}

static bool
look(uint64_t handle, buffer *out)
{
	bool there;

	pthread_mutex_lock(&lock);
	there = handle < buffers.size() && buffers[handle].live;
	if (there) {
		*out = buffers[handle];
	}
	pthread_mutex_unlock(&lock);
	return there;
}

static kern_return_t
wait_fence(uint64_t fence, uint64_t timeout)
{
	uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), until = timeout > (uint64_t)INT64_MAX - now ? (uint64_t)INT64_MAX : now + timeout;
	req_wait w = { (uint32_t)fence, 0, (int64_t)(until / 1000000000ull), (int64_t)(until % 1000000000ull), 0, 0 };

	return fence == 0 ? KERN_SUCCESS : request(SEL(MSM_WAIT_FENCE), &w, sizeof(w));
}

static kern_return_t
submit(const NativeAdrenoAbiSubmitScoped *s, size_t size, NativeAdrenoAbiSubmitReply *reply)
{
	std::vector<req_bo> bos;
	std::vector<req_cmd> cmds;
	const size_t head = offsetof(NativeAdrenoAbiSubmitScoped, buffers);
	bool scoped;
	uint32_t named;
	kern_return_t kr;

	/* The scoped form names, after the commands, the program's own pages this work touches, and how (`bytes`: 1 read, 2 and 3 written too) */
	if (size < head) {
		return kIOReturnBadArgument;
	}
	scoped = (s->reserved & NativeAdrenoSubmitScopedImports) != 0;
	named = scoped ? s->reserved & NativeAdrenoSubmitScopedImportMask : 0;
	if (s->buffer_count == 0 || s->buffer_count > NativeAdrenoAbiMaxBuffers || (!scoped && s->reserved != 0) ||
	    s->buffer_count + named > NativeAdrenoAbiScopedMaxBuffers || size < head + (s->buffer_count + named) * sizeof(s->buffers[0])) {
		return kIOReturnBadArgument;    /* (at which NativeMetal goes back to the plain form) */
	}
	pthread_mutex_lock(&lock);
	for (uint32_t i = 0; i < s->buffer_count; i++) {
		const NativeAdrenoAbiSubmitBuffer *b = &s->buffers[i];
		uint32_t at = 0;

		if (b->handle >= buffers.size() || !buffers[b->handle].live || buffers[b->handle].iova == 0 || b->iova < buffers[b->handle].iova ||
		    b->iova - buffers[b->handle].iova > buffers[b->handle].size || b->bytes > buffers[b->handle].size - (b->iova - buffers[b->handle].iova)) {
			pthread_mutex_unlock(&lock);
			say("submit: commands of %llu bytes at %#llx are not in buffer %llu", b->bytes, b->iova, b->handle);
			return kIOReturnBadArgument;
		}
		while (at < bos.size() && bos[at].handle != (uint32_t)b->handle) {
			at++;
		}
		if (at == bos.size()) {
			bos.push_back(req_bo{ BO_READ, (uint32_t)b->handle, buffers[b->handle].iova });
		}
		cmds.push_back(req_cmd{ CMD_BUF, at, (uint32_t)(b->iova - buffers[b->handle].iova), (uint32_t)b->bytes, 0, 0, 0 });
	}
	/* the kernel pushes the program's own pages out of the processors' caches for the GPU: those named, or without names every one */
	for (uint32_t i = 0; i < named; i++) {
		const NativeAdrenoAbiSubmitBuffer *b = &s->buffers[s->buffer_count + i];

		if (b->handle >= buffers.size() || !buffers[b->handle].live) {
			pthread_mutex_unlock(&lock);
			return kIOReturnBadArgument;
		}
		bos.push_back(req_bo{ (uint32_t)(b->bytes & 2 ? BO_READ | BO_WRITE : BO_READ), (uint32_t)b->handle, buffers[b->handle].iova });
	}
	for (uint32_t h = 0; !scoped && h < buffers.size(); h++) {
		if (buffers[h].live && buffers[h].host && buffers[h].iova != 0) {
			bos.push_back(req_bo{ BO_READ | BO_WRITE, h, buffers[h].iova });
		}
	}
	pthread_mutex_unlock(&lock);
	if ((kr = wait_fence(s->wait_fence, s->wait_timeout_ns)) != KERN_SUCCESS) {
		return kr;
	}
	req_submit r = {};
	r.flags = PIPE_3D << 0;
	r.nr_bos = (uint32_t)bos.size();
	r.nr_cmds = (uint32_t)cmds.size();
	r.bos = (uint64_t)(uintptr_t)bos.data();
	r.cmds = (uint64_t)(uintptr_t)cmds.data();
	kr = request(SEL(MSM_GEM_SUBMIT), &r, sizeof(r));
	if (kr == KERN_SUCCESS) {
		reply->fence = r.fence;
	}
	return kr;
}

template <typename T> static bool
fits(const void *p, size_t size)
{
	return p != NULL && size >= sizeof(T);
}
#define IN(T, name)     const T *name = (const T *)in; if (!fits<T>(in, in_size)) return kIOReturnBadArgument
#define OUT(T, name)    T *name = (T *)out; if (!fits<T>(out, *out_size)) return kIOReturnBadArgument; *out_size = sizeof(T)

static kern_return_t
call(uint32_t method, const void *in, size_t in_size, void *out, size_t *out_size)
{
	buffer b;

	switch (method) {
	case NativeAdrenoMethodQuery: {
		OUT(NativeAdrenoAbiParams, p);
		*p = NativeAdrenoAbiParams{};
		p->abi_version = NativeAdrenoAbiVersion;
		p->input_bits = 39;
		p->output_bits = 48;
		p->flags = NativeAdrenoParamsHostImport;
		p->max_bo_bytes = 1ull << 28;
		return KERN_SUCCESS;
	}
	case NativeAdrenoMethodGetDeviceInfo: {
		OUT(NativeAdrenoAbiDeviceInfo, d);
		*d = NativeAdrenoAbiDeviceInfo{};
		d->va_start = param(PARAM_WINDOW_START, 0);
		d->va_size = param(PARAM_WINDOW_SIZE, 0);
		if (d->va_start == 0 || d->va_size == 0) {
			say("no window of the GPU's addresses for this program");
			return kIOReturnNoResources;
		}
		d->chip_id = (uint32_t)param(PARAM_CHIP_ID, 0);
		d->gmem_bytes = (uint32_t)param(PARAM_GMEM_SIZE, 0);
		d->gmem_base = param(PARAM_GMEM_BASE, 0);
		d->uche_trap_base = param(PARAM_TRAP, 0x1fffffffff000ull);
		d->highest_bank_bit = (uint32_t)param(PARAM_BANK_BIT, 16);
		d->ubwc_swizzle = (uint32_t)param(PARAM_SWIZZLE, 6);
		d->macrotile_mode = (uint32_t)param(PARAM_MACROTILE, 1);
		d->flags = NativeAdrenoDeviceClientIova;
		say("chip %#x, %u KB of GMEM, addresses from %#llx, %llu MB of them", d->chip_id, d->gmem_bytes >> 10, d->va_start, d->va_size >> 20);
		return KERN_SUCCESS;
	}
	case NativeAdrenoMethodBoAlloc: {
		IN(NativeAdrenoAbiBoAlloc, a);
		OUT(NativeAdrenoAbiBoAllocReply, r);
		req_new n = { (a->bytes + GPU_PAGE - 1) & ~(GPU_PAGE - 1), BO_WC, 0 };
		kern_return_t kr = request(SEL(MSM_GEM_NEW), &n, sizeof(n));

		if (kr == KERN_SUCCESS) {
			note(n.handle, n.size, false);
			r->handle = n.handle;
		} else {
			say("no buffer of %llu bytes: %#x", a->bytes, kr);
		}
		return kr;
	}
	case NativeAdrenoMethodBoImport: {
		IN(NativeAdrenoAbiBoImport, a);
		OUT(NativeAdrenoAbiBoAllocReply, r);
		req_host h = { a->address, a->bytes, 0, 0 };
		kern_return_t kr = request(HOST_IMPORT, &h, sizeof(h));

		if (kr == KERN_SUCCESS) {
			note(h.handle, (a->bytes + GPU_PAGE - 1) & ~(GPU_PAGE - 1), true);
			if (importing != 0) {
				req_host_surface t = { h.handle, importing };
				kern_return_t told = request(HOST_SURFACE, &t, sizeof(t));
				static unsigned taken, refused;
				unsigned n = __atomic_add_fetch(told == KERN_SUCCESS ? &taken : &refused, 1, __ATOMIC_RELAXED);

				if (n <= 3) {
					say("surface %u (%llu bytes) %s: %#x", importing, a->bytes, told == KERN_SUCCESS ? "known to the kernel" : "NOT known as one", told);
				}
			}
			r->handle = h.handle;
		} else {
			say("the pages at %#llx (%llu bytes) not taken: %#x", a->address, a->bytes, kr);
		}
		return kr;
	}
	case NativeAdrenoMethodBoMap: {
		IN(NativeAdrenoAbiBoMap, m);
		OUT(NativeAdrenoAbiBoMapReply, r);
		req_info i = { (uint32_t)m->handle, INFO_SET_IOVA, m->iova, 0, 0 };
		kern_return_t kr;

		if (m->reserved & NativeAdrenoMapFlagRequireUncached) {
			return kIOReturnUnsupported;
		}
		if (!look(m->handle, &b)) {
			return kIOReturnBadArgument;
		}
		kr = request(SEL(MSM_GEM_INFO), &i, sizeof(i));
		if (kr != KERN_SUCCESS) {
			say("buffer %llu (%llu bytes) not placed at %#llx: %#x", m->handle, b.size, m->iova, kr);
			return kr;
		}
		pthread_mutex_lock(&lock);
		buffers[m->handle].iova = m->iova;
		pthread_mutex_unlock(&lock);
		r->iova = m->iova;
		return KERN_SUCCESS;
	}
	case NativeAdrenoMethodBoFree: {
		IN(NativeAdrenoAbiBoFree, f);
		req_close c = { (uint32_t)f->handle, 0 };

		if (!look(f->handle, &b)) {
			return kIOReturnBadArgument;
		}
		pthread_mutex_lock(&lock);
		buffers[f->handle].live = false;        /* (before the kernel may give the handle to another thread) */
		pthread_mutex_unlock(&lock);
		return request(GEM_CLOSE, &c, sizeof(c));
	}
	case NativeAdrenoMethodBoCpuMap: {
		IN(NativeAdrenoAbiBoCpuMap, m);
		OUT(NativeAdrenoAbiBoCpuMapReply, r);

		if (!look(m->handle, &b)) {
			return kIOReturnBadArgument;
		}
		*r = NativeAdrenoAbiBoCpuMapReply{ (uint32_t)m->handle, 0, b.size };
		return KERN_SUCCESS;
	}
	case NativeAdrenoMethodSubmit: {
		OUT(NativeAdrenoAbiSubmitReply, r);
		return in == NULL ? kIOReturnBadArgument : submit((const NativeAdrenoAbiSubmitScoped *)in, in_size, r);
	}
	case NativeAdrenoMethodWaitFence: {
		IN(NativeAdrenoAbiWaitFence, w);
		return wait_fence(w->fence, w->timeout_ns);
	}
	case NativeAdrenoMethodGetTimestamp: {
		OUT(NativeAdrenoAbiTimestamp, t);
		t->ticks = param(PARAM_TIMESTAMP, 0);
		return KERN_SUCCESS;
	}
	case NativeAdrenoMethodGetStatus: {
		OUT(NativeAdrenoAbiStatus, st);
		/* (the kernel's count is of every program's faults, not of this one's: a fault of another's is no loss of this device) */
		st->faults = 0;
		st->suspends = param(PARAM_SUSPENDS, 0);
		return KERN_SUCCESS;
	}
	case NativeAdrenoMethodCreateQueue: {
		OUT(NativeAdrenoAbiQueueReply, r);
		r->queue = 1;
		return KERN_SUCCESS;
	}
	case NativeAdrenoMethodBoCpuUnmap:      /* (IOConnectUnmapMemory64 undoes the mapping) */
	case NativeAdrenoMethodCloseQueue:
	case NativeAdrenoMethodSetPriority:
	case NativeAdrenoMethodNote:
		return KERN_SUCCESS;
	default:
		return kIOReturnUnsupported;
	}
}

extern "C" kern_return_t
hakios_nm_open(io_service_t, task_port_t task, uint32_t, io_connect_t *connect)
{
	io_service_t service = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching("HakiosGPU"));
	kern_return_t kr = service != IO_OBJECT_NULL ? IOServiceOpen(service, task, 0, connect) : kIOReturnNoDevice;

	if (service != IO_OBJECT_NULL) {
		IOObjectRelease(service);
	}
	if (kr == KERN_SUCCESS) {
		device = *connect;
	} else {
		say("the kernel's HakiosGPU is not opened: %#x", kr);
	}
	return kr;
}

extern "C" kern_return_t
hakios_nm_close(io_connect_t connect)
{
	return IOServiceClose(connect);
}

extern "C" kern_return_t
hakios_nm_call(io_connect_t, uint32_t, const void *in, size_t in_size, void *out, size_t *out_size)
{
	uint32_t head[2];
	size_t none = 0;
	kern_return_t kr;

	if (in == NULL || in_size < sizeof(head)) {
		return kIOReturnBadArgument;
	}
	memcpy(head, in, sizeof(head));
	if (head[0] != TUNNEL_MAGIC) {
		return kIOReturnUnsupported;
	}
	if (head[1] == TUNNEL_PROBE) {
		return KERN_SUCCESS;            /* "through this selector": any will do */
	}
	kr = call(head[1], in_size > sizeof(head) ? (const uint8_t *)in + sizeof(head) : NULL, in_size - sizeof(head), out, out_size ? out_size : &none);
	if (kr != KERN_SUCCESS && kr != kIOReturnUnsupported && head[1] != NativeAdrenoMethodWaitFence) {
		say("method %u: %#x", head[1], kr);
	}
	return kr;
}

extern "C" kern_return_t
hakios_nm_map(io_connect_t connect, uint32_t type, task_port_t task, mach_vm_address_t *at, mach_vm_size_t *size, uint32_t options)
{
	return IOConnectMapMemory64(connect, type, task, at, size, options);
}

extern "C" kern_return_t
hakios_nm_unmap(io_connect_t connect, uint32_t type, task_port_t task, mach_vm_address_t at)
{
	return IOConnectUnmapMemory64(connect, type, task, at);
}
