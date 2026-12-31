/*
 * audiopd_sm8650.h (giuliac, 2026-12-28): what Android's helper "audioadsprpcd audiopd" does for the audio DSP: the audio protection domain is
 * created over FastRPC and lent memory for its heap, which the hypervisor lets two owners into and takes from us: LPASS (VMID 0x16, the audio
 * hardware: its ports read their samples by themselves) and the DSP's heap (0x25) (the tree: qcom,adsp-remoteheap-vmid).
 *
 * Read for the order and the wire format: Qualcomm's dsp-kernel adsprpc.c (fastrpc_init_create_static_process(); GPL-2.0, nothing copied);
 * seen on this phone (kprobes on fastrpc_transport_send while the helper was restarted): handle 1, method 8, three buffers in, pid 0, the
 * context's domain 1 (a user PD), addresses with session 5 at bit 32 (popsicle: at bit 56).
 *
 * The memory: 3 MB in the 32-bit memory the loader keeps (lowdma=), 64 MB in: the display's buffers end 45 MB in, the brightness packet is its
 * last page. Nobody but the DSP may touch it until it is given back (audiopd_down(), once the DSP is shut down).
 *
 * Included by sm8850_dsp.c, after fastrpc_sm8850.h, whose calls and 2 MB window it uses (the same streams: 0x1005, 0x1045).
 */
#define AUDIOPD_AT              0x04000000u
#define AUDIOPD_BYTES           0x00300000u
#define VMID_HLOS               0x3u
#define VMID_LPASS              0x16u
#define VMID_ADSP_HEAP          0x25u
#define VM_PERM_RWX             7u

static uint64_t audiopd_heap;           /* the memory lent, or 0 */
static bool audiopd_created;

/* the memory from `from' to `to' (VMIDs, each with every right): qcom_scm_assign_mem() */
static bool
audiopd_assign(const char *what, uint64_t address, uint64_t size, const uint32_t *from, uint32_t from_count, const uint32_t *to, uint32_t to_count)
{
	static vm_offset_t page;
	uint64_t answer = ~0ull, base;
	int32_t result;

	if (page == 0 && kmem_alloc(kernel_map, &page, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return false;
	}
	bzero((void *)page, PAGE_SIZE);
	base = kvtophys(page);
	for (uint32_t i = 0; i < from_count; i++) {
		*(uint32_t *)(page + 4 * i) = from[i];
	}
	*(uint64_t *)(page + 64) = address;
	*(uint64_t *)(page + 72) = size;
	for (uint32_t i = 0; i < to_count; i++) {
		*(uint32_t *)(page + 128 + 24 * i) = to[i];             /* {vmid, rights, context, its size, 0}: 24 bytes */
		*(uint32_t *)(page + 132 + 24 * i) = VM_PERM_RWX;
	}
	*(uint64_t *)(page + 192) = 4 * from_count;                     /* the arguments past the fourth */
	*(uint64_t *)(page + 200) = base + 128;
	*(uint64_t *)(page + 208) = 24 * to_count;
	*(uint64_t *)(page + 216) = 0;
	for (vm_offset_t line = page; line < page + PAGE_SIZE; line += 64) {
		__asm__ volatile ("dc civac, %0" : : "r" (line));
	}
	settle();
	scm_x5 = base + 192;
	result = scm(what, SCM_CALL(0x0c, 0x16), 0x1117, base + 64, 16, base, &answer);
	scm_x5 = 0;
	tell("adsp: audiopd: %s: %#llx (%#llx bytes): %s (%d, %#llx)\n", what, address, size, result == 0 && answer == 0 ? "DONE" : "REFUSED", result,
	    answer);
	return result == 0 && answer == 0;
}

/* once the DSP is linked, before anything is played */
static bool
audiopd_up(void)
{
	static const uint32_t ours[1] = { VMID_HLOS }, theirs[2] = { VMID_LPASS, VMID_ADSP_HEAP };
	uint64_t low = 0, at;
	uint32_t mb = 0;
	int32_t retval = -1;
	int error;
	char name[8] = "audiopd";
	struct { int32_t pgid; uint32_t namelen, pageslen; } in = { FRPC_CLIENT, sizeof(name), 1 };
	uint64_t pages[2];
	struct frpc_buf bufs[3] = { { &in, sizeof(in) }, { name, sizeof(name) }, { pages, sizeof(pages) } };

	if (!giuliac || audiopd_created) {
		return audiopd_created;
	}
	if (!PE_parse_boot_argn("lowdma", &low, sizeof(low)) || low == 0 || !PE_parse_boot_argn("lowdma_mb", &mb, sizeof(mb))) {
		tell("adsp: audiopd: no lowdma= from the loader: no memory for the DSP\n");
		return false;
	}
	at = (low + AUDIOPD_AT + 0x3fffff) & ~0x3fffffull;              /* (4 MB aligned, as Android's) */
	if (at + 0x400000 + 0x100000 > low + ((uint64_t)mb << 20) || at + 0x400000 > 1ull << 32) {
		tell("adsp: audiopd: no room in the low memory (%#llx, %u MB)\n", low, mb);
		return false;
	}
	for (unsigned ms = 0; ms < 3000 && !glink.channel[CHANNEL_FASTRPC].open; ms++) {
		sleep_ms(1);
	}
	if (!glink.channel[CHANNEL_FASTRPC].open) {
		tell("adsp: audiopd: the DSP has not opened its FastRPC channel\n");
		return false;
	}
	if (frpc_mem == 0 && !frpc_smmu_on()) {
		return false;
	}
	{
		/* clean, and nothing of it left in a cache of ours: the hypervisor takes it from us */
		volatile uint64_t *mem = (volatile uint64_t *)ml_io_map(at, AUDIOPD_BYTES);

		for (uint32_t i = 0; i < AUDIOPD_BYTES / 8; i++) {
			mem[i] = 0;
		}
		settle();
	}
	if (!audiopd_assign("to lend the DSP memory", at, AUDIOPD_BYTES, ours, 1, theirs, 2)) {
		return false;
	}
	audiopd_heap = at;
	pages[0] = at;
	pages[1] = AUDIOPD_BYTES;
	error = frpc_invoke(1, FRPC_SC(8, 3, 0), bufs, true, 5000, &retval);
	audiopd_created = error == 0 && retval == 0;
	tell("adsp: audiopd: the audio domain %s with %u KB at %#llx (error %d, answer %#x)\n", audiopd_created ? "CREATED" : "NOT CREATED",
	    AUDIOPD_BYTES >> 10, at, error, retval);
	return audiopd_created;
}

/* after the DSP is shut down: the memory back to us */
static void
audiopd_down(void)
{
	static const uint32_t ours[1] = { VMID_HLOS }, theirs[2] = { VMID_LPASS, VMID_ADSP_HEAP };

	if (audiopd_heap != 0 && audiopd_assign("to take the memory back", audiopd_heap, AUDIOPD_BYTES, theirs, 2, ours, 1)) {
		audiopd_heap = 0;
	}
	audiopd_created = false;
}
