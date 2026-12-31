/*
 * voice_giuliac.h: a call's audio on the OnePlus Ace 5 (2026-12-29), as voice_graphs() has it for popsicle: the DSP carries the voice
 * between the modem and the codec by itself (VCPM), this side opens its two graphs and switches the wires, the amplifier and the
 * microphones. This phone's own: the graphs (own_adsp_voice.h; usecaseKvManager.xml: VOICE_CALL_RX to the handset, _TX from the
 * handset's two microphones), the secondary I2S for the way out, one SIA9177 (the left one, Android's "Receiver") and mic_giuliac.h.
 *
 * NO SPEAKER PROTECTION: nothing here watches the speaker's heat or travel. Playback is kept 12 dB under full scale for that; a
 * call as well, by its own gain block: voice_vol=N eighths of a dB under full scale, 96 (12 dB) at the least, 144 (18 dB) by default;
 * iOS's loudspeaker button (voice_speaker): both speakers, voice_loud=N, 96 (12 dB) by default and at the least.
 */
#define VOICE_G_SINK    0x4023u         /* the I2S sink */
#define VOICE_G_SOURCE  0x43afu         /* the codec DMA source */
#define VOICE_G_GAIN    0x45bcu         /* the gain block before the sink's mixer: PARAM_ID_GAIN, Q13 */

/*
 * A graph opened in pieces of whole parts (a subgraph, or the links between two), none over 4000 bytes: the way out to the speaker is
 * 4288 in one, and the DSP never answered that (13:27, the first call; 3768 and less it takes). The links come after all the subgraphs,
 * as acdbopen.py writes them. False at the first piece not taken; *opened says whether any was.
 */
static bool
voice_open_g(uint32_t port, const uint32_t *words, const uint32_t (*parts)[4], unsigned count, const char *what, bool *opened)
{
	for (unsigned p = 0; p < count;) {
		uint32_t from = parts[p][2], n = 0;

		while (p < count && (n == 0 || (n + parts[p][3]) * 4 <= 4000)) {
			n += parts[p++][3];
		}
		if (!graph_command(port, APM_CMD_GRAPH_OPEN, what, words + from, n * 4)) {
			return false;
		}
		*opened = true;
	}
	return true;
}

/* voice_rehearse=S: S seconds after the call thread is there, a call's audio for 5 s without a call and without the amplifiers */
static bool voice_rehearsal;

#if __has_include("own_adsp_voice_cal.h")
#include "own_adsp_voice_cal.h"
#define HAVE_VOICE_CAL 1

/*
 * The voice modules' calibration: tables the VCPM keeps and picks from itself, by the call's vocoder, sampling rate, network and
 * volume (vcpm_api.h, VCPM_PARAM_ID_CAL_TABLE). Handed over once in memory of ours behind the speakers' SMMU mapping (which nobody
 * uses while a call has the audio), 128 KB; as GSL: the map in offset mode, then a REGISTER_CFG a subgraph.
 */
#define VCAL_G_BYTES    (2 * PLAY_BYTES)
static vm_offset_t vcal_g_memory;
static uint32_t vcal_g_handle;

static bool
vcal_g_map(uint32_t port)
{
	uint32_t on = 1;

	PE_parse_boot_argn("voice_cal", &on, sizeof(on));
	if (on == 0) {
		return false;
	}
	if (vcal_g_memory == 0) {
		if (kmem_alloc(kernel_map, &vcal_g_memory, VCAL_G_BYTES, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			vcal_g_memory = 0;
			tell("adsp: voice: cal: no memory\n");
			return false;
		}
		memcpy((void *)vcal_g_memory, vcal_g_words, sizeof(vcal_g_words));
		flush_dcache64((addr64_t)vcal_g_memory, VCAL_G_BYTES, FALSE);
	}
	if (!play_smmu_on(vcal_g_memory)) {
		tell("adsp: voice: cal: the SMMU does not take it\n");
		return false;
	}
	if (!play_smmu_add(vcal_g_memory + PLAY_BYTES, PLAY_BYTES)) {
		tell("adsp: voice: cal: the SMMU does not take its second half\n");
		play_smmu_off();
		return false;
	}
	{
		uint32_t map[5] = { 3u | 1u << 16, 4u, (uint32_t)PLAY_DSP_ADDRESS, (uint32_t)(PLAY_DSP_ADDRESS >> 32), VCAL_G_BYTES };

		if (!gpr_ask(port, GPR_APM_IID, APM_CMD_SHARED_MEM_MAP_REGIONS, map, sizeof(map), 2000) ||
		    gpr.opcode != APM_CMD_RSP_SHARED_MEM_MAP_REGIONS || gpr.length < 4) {
			tell("adsp: voice: cal: NOT MAPPED on the APM (answer %#x)\n", gpr.opcode);
			play_smmu_off();
			return false;
		}
		vcal_g_handle = gpr.words[0];
	}
	return true;
}

static void
vcal_g_register(uint32_t port, uint32_t graph, uint32_t opcode)
{
	for (unsigned i = 0; i < sizeof(vcal_g_entries) / sizeof(vcal_g_entries[0]); i++) {
		/* (the 8 bytes {subgraph, size} before each table are GSL's own) */
		uint32_t p[4] = { vcal_g_entries[i].offset + 8, 0, vcal_g_handle, vcal_g_entries[i].size - 8 };
		bool answered;

		if (vcal_g_entries[i].graph != graph) {
			continue;
		}
		answered = gpr_ask(port, GPR_APM_IID, opcode, p, sizeof(p), 3000) && gpr.opcode == GPR_BASIC_RSP_RESULT && gpr.length >= 8;
		tell("adsp: voice: cal: %s %s %#x (%#x bytes): %s (status %#x)\n", opcode == APM_CMD_REGISTER_CFG ? "registered" : "let go",
		    graph ? "TX" : "RX", vcal_g_entries[i].sg, p[3], !answered ? "NO ANSWER" : gpr.words[1] == 0 ? "DONE" : "REFUSED",
		    answered ? gpr.words[1] : 0);
	}
}

static void
vcal_g_unmap(uint32_t port)
{
	uint32_t h = vcal_g_handle;

	(void)gpr_ask(port, GPR_APM_IID, APM_CMD_SHARED_MEM_UNMAP_REGIONS, &h, sizeof(h), 2000);
	vcal_g_handle = 0;
	play_smmu_off();
}
#else
#define HAVE_VOICE_CAL 0
static bool vcal_g_map(__unused uint32_t port) { return false; }
static void vcal_g_register(__unused uint32_t port, __unused uint32_t graph, __unused uint32_t opcode) { }
static void vcal_g_unmap(__unused uint32_t port) { }
#endif

/* what goes to the amplifier: how often each data wire of the port changed in 20000 looks (0: silence, all zeroes) */
static void
voice_wires_g(vm_offset_t tlmm, uint32_t ms)
{
	uint32_t changes[2] = { 0 }, high[2] = { 0 }, a = 0, b = 0;

	for (unsigned w = 0; w < 2; w++) {
		vm_offset_t io = tlmm + 0x1000UL * play_pins[2 + w] + 4;
		uint32_t last = rd(io) & 1;

		for (unsigned n = 0; n < 20000; n++) {
			uint32_t now = rd(io) & 1;

			high[w] += now;
			changes[w] += now != last;
			last = now;
		}
	}
	a = rd(mic_tx_base + 0x400);
	b = rd(mic_tx_base + 0x480);
	tell("adsp: voice: %u ms in: GPIO %u: %u high, %u changes; GPIO %u: %u high, %u changes; the microphones' DEC0 %x DEC1 %x\n", ms,
	    play_pins[2], high[0], changes[0], play_pins[3], high[1], changes[1], a, b);
}

/* the call's level, `below' eighths of a dB under full scale: the gain block's Q13 number, never more than asked, never over -12 dB */
static bool
voice_level_g(uint32_t port, uint32_t below, const char *what)
{
	uint32_t gain = 8192;

	below = MIN(MAX(below, 96u), 800u);
	for (uint32_t i = 0; i < below && gain >= 40; i++) {
		gain = (gain * 64602u + 32768u) >> 16;          /* (an eighth of a dB down: 0.98571) */
	}
	gain = MIN(gain, 8192u >> (below / 48));
	{
		const uint32_t p[6] = { VOICE_G_GAIN, 0x08001006u, 4, 0, gain, 0 };

		return graph_command(port, APM_CMD_SET_CFG, what, p, sizeof(p));
	}
}

static void
voice_graphs_g(uint32_t src_port)
{
	uint32_t rx_list[5 + 16 + 1], tx_list[5 + 16 + 1], rx_size, tx_size, rx = src_port, tx = src_port + 1, old_pins[4];
	uint32_t below = 144, loud = 96, both = 0;
	bool on_speaker = false;
	bool clocked = false, rx_open = false, tx_open = false, rx_started = false, tx_started = false, amps = false, cal = false;
	static vm_offset_t tlmm;
	uint64_t began = now_us();

	PE_parse_boot_argn("voice_vol", &below, sizeof(below));
	PE_parse_boot_argn("voice_both", &both, sizeof(both));  /* (a test: 1: both amplifiers) */
	PE_parse_boot_argn("voice_loud", &loud, sizeof(loud));
	VOICE_LIST(rx_list, adsp_vrx_graph_parts);
	VOICE_LIST(tx_list, adsp_vtx_graph_parts);
	voice_active_vsid = voice_wanted_vsid;
	rx_size = (16 + rx_list[2] + 7) & ~7u;
	tx_size = (16 + tx_list[2] + 7) & ~7u;
	play_giuliac();
	tell("adsp: voice: A CALL: its graphs up (VSID %#x, RX %u subgraphs, TX %u); %u/8 dB under full scale\n",
	    voice_active_vsid, rx_list[4], tx_list[4], below);
	if (tlmm == 0) {
		tlmm = ml_io_map(PLAY_TLMM_PHYS, 0x100000);
	}
	for (unsigned i = 0; i < 4; i++) {
		old_pins[i] = rd(tlmm + 0x1000UL * play_pins[i]);
		wr(tlmm + 0x1000UL * play_pins[i], 1u << 2 | 1u << 6);          /* function 1, 4 mA, no pull (as play_up()) */
	}
	{
		uint32_t words[5] = { 1, play_clock, SEC_MI2S_BIT_CLOCK, 1, 0 };

		clocked = prm_command(PRM_CMD_REQUEST_HW_RSC, PARAM_ID_RSC_AUDIO_HW_CLK, words, 5, "voice: the secondary I2S bit clock");
	}
	amps = !voice_rehearsal && hakios_sia9177_prepare();

	_Static_assert(sizeof(adsp_vrx_graph_parts[0]) == 16 && sizeof(adsp_vtx_graph_parts[0]) == 16, "{subgraph, to, at, words}");
	if (!voice_open_g(rx, adsp_vrx_graph_open, (const uint32_t (*)[4])(const void *)adsp_vrx_graph_parts,
	    sizeof(adsp_vrx_graph_parts) / sizeof(adsp_vrx_graph_parts[0]), "voice: RX open (a piece)", &rx_open)) {
		goto down;
	}
	voice_cfg(rx, adsp_vrx_graph_cfg, sizeof(adsp_vrx_graph_cfg) / 4, "voice: RX calibration and tags");
	if ((cal = vcal_g_map(rx))) {
		vcal_g_register(rx, 0, APM_CMD_REGISTER_CFG);
	}
	if (!voice_level_g(rx, below, "voice: the level, before anything is heard")) {
		tell("adsp: voice: THE LEVEL IS NOT TAKEN: the amplifiers stay off\n");
		amps = false;
	}
	if (!voice_open_g(tx, adsp_vtx_graph_open, (const uint32_t (*)[4])(const void *)adsp_vtx_graph_parts,
	    sizeof(adsp_vtx_graph_parts) / sizeof(adsp_vtx_graph_parts[0]), "voice: TX open (a piece)", &tx_open)) {
		goto down;
	}
	voice_cfg(tx, adsp_vtx_graph_cfg, sizeof(adsp_vtx_graph_cfg) / 4, "voice: TX calibration and tags");
	if (cal) {
		vcal_g_register(tx, 1, APM_CMD_REGISTER_CFG);
	}
	{
		const uint32_t p[] = { VCPM_IID, 0x080011bcu, 4, 0, voice_active_vsid, 0 };

		voice_set(rx, VCPM_IID, p, sizeof(p), "VCPM 0x80011bc (VSID) from RX");
	}
	{
		const uint32_t p[] = { VCPM_IID, 0x08001310u, 8, 0, voice_active_vsid, 2 };     /* (popsicle: 3, its microphones) */

		voice_set(tx, VCPM_IID, p, sizeof(p), "VCPM 0x8001310 from TX");
	}
	{
		/* the two converters' way out: 48 kHz, 24 bits (the port sends 16 as zeroes: play_up()), 2 channels */
		const uint32_t p[] = { VCPM_IID, 0x080011bcu, 4, 0, voice_active_vsid, 0,
			0x465b, 0x08001024u, 12, 0, 48000, 24u | 2u << 16, 1u | 2u << 16, 0,
			0x41dd, 0x08001024u, 12, 0, 48000, 24u | 2u << 16, 1u | 2u << 16, 0 };

		voice_set(rx, GPR_APM_IID, p, sizeof(p), "VCPM + the RX MFCs' output (through the APM)");
	}
	voice_session(rx, 0);
	{
		/* (which data line: the calibration says it, as for playback: the secondary port, line 2, the clocks ours) */
		const uint32_t mf[] = { VOICE_G_SINK, 0x08001017u, 12, 0, 48000, 24u | 2u << 16, 1, 0 };
		const uint32_t width[] = { 0x4612, 0x08001016u, 4, 0, 24, 0 };          /* the mixer before it (playback's is 0x4012) */

		graph_command(rx, APM_CMD_SET_CFG, "voice: the port at 48 kHz, 24 bits, 2 channels", mf, sizeof(mf));
		graph_command(rx, APM_CMD_SET_CFG, "voice: 24 bits from the mixer", width, sizeof(width));
	}
	if (!graph_command(rx, APM_CMD_GRAPH_PREPARE, "voice: RX prepare", rx_list, rx_size) ||
	    !(rx_started = graph_command(rx, APM_CMD_GRAPH_START, "voice: RX start", rx_list, rx_size))) {
		goto down;
	}
	{
		const uint32_t mf[] = { VOICE_G_SOURCE, 0x08001017u, 12, 0, 48000, 24u | 2u << 16, 1, 0 };
		const uint32_t intf[] = { VOICE_G_SOURCE, 0x08001063u, 12, 0, 1, 4, 0x3, 0 };

		graph_command(tx, APM_CMD_SET_CFG, "voice: the microphones at 48 kHz, 24 bits, 2 channels", mf, sizeof(mf));
		graph_command(tx, APM_CMD_SET_CFG, "voice: the microphones' interface (RXTX TX3, DEC0 and DEC1)", intf, sizeof(intf));
	}
	if (!graph_command(tx, APM_CMD_GRAPH_PREPARE, "voice: TX prepare", tx_list, tx_size) ||
	    !(tx_started = graph_command(tx, APM_CMD_GRAPH_START, "voice: TX start", tx_list, tx_size))) {
		goto down;
	}
	voice_session(rx, 0);
	voice_session(rx, 0);
	voice_session(rx, 4);
	if (amps) {
		amps = both ? hakios_sia9177_start() : hakios_sia9177_start_one(0);
	}
	tell("adsp: voice: THE CALL'S AUDIO IS UP after %llu ms: %s, two microphones\n", (now_us() - began) / 1000,
	    !amps ? "THE AMPLIFIER IS NOT ON" : both ? "both speakers" : "the top speaker");
	for (uint32_t ms = 0; voice_wanted && voice_wanted_vsid == voice_active_vsid && !rec_ios_stopping && !voice_stopping; ms += 20) {
		if (voice_rehearsal && ms >= 5000) {
			break;
		}
		if (amps && !both && voice_speaker != on_speaker) {
			/* louder only once the second speaker shares it, quieter before the first is alone again */
			on_speaker = voice_speaker;
			if (on_speaker) {
				bool second = hakios_sia9177_start_one(1);

				tell("adsp: voice: the LOUDSPEAKER: %s, level %s\n", second ? "both speakers" : "THE SECOND DOES NOT START",
				    voice_level_g(rx, loud, "voice: the loudspeaker's level") ? "taken" : "NOT TAKEN");
			} else {
				bool quiet = voice_level_g(rx, below, "voice: the earpiece's level");

				hakios_sia9177_stop_one(1);
				tell("adsp: voice: the earpiece again: level %s\n", quiet ? "taken" : "NOT TAKEN");
			}
		}
		if (ms == 1000 || ms == 4000 || ms == 8000 || ms == 12000 || ms == 16000) {
			voice_wires_g(tlmm, ms);
		}
		sleep_ms(20);
	}
down:
	hakios_sia9177_stop();
	if (tx_started) {
		graph_command(tx, APM_CMD_GRAPH_STOP, "voice: TX stop", tx_list, tx_size);
	}
	if (tx_open && cal) {
		vcal_g_register(tx, 1, APM_CMD_DEREGISTER_CFG);
	}
	if (tx_open) {
		graph_command(tx, APM_CMD_GRAPH_CLOSE, "voice: TX close", tx_list, tx_size);
	}
	if (rx_started) {
		graph_command(rx, APM_CMD_GRAPH_STOP, "voice: RX stop", rx_list, rx_size);
	}
	if (rx_open && cal) {
		vcal_g_register(rx, 0, APM_CMD_DEREGISTER_CFG);
	}
	if (rx_open) {
		graph_command(rx, APM_CMD_GRAPH_CLOSE, "voice: RX close", rx_list, rx_size);
	}
	if (cal) {
		vcal_g_unmap(rx);
	}
	if (clocked) {
		prm_command(PRM_CMD_RELEASE_HW_RSC, PARAM_ID_RSC_AUDIO_HW_CLK, (const uint32_t[2]){ 1, play_clock }, 2,
		    "voice: the I2S bit clock let go");
	}
	for (unsigned i = 0; i < 4; i++) {
		wr(tlmm + 0x1000UL * play_pins[i], old_pins[i]);
	}
	tell("adsp: voice: the call's graphs are down (%llu ms after they began)\n", (now_us() - began) / 1000);
}
