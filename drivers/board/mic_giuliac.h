/*
 * mic_giuliac.h: the OnePlus Ace 5's microphones (2026-12-29). Two analog ones on the WCD939x: AMIC1 -> ADC1 -> the codec's
 * SoundWire port 1, channel 1 -> the master's port 3 -> SWR_MIC4 -> TX DEC0, and AMIC5 -> ADC4 -> port 2, channel 2 -> port 4 ->
 * SWR_MIC9 -> TX DEC1 (OnePlus's mixer_paths.xml, "handset-mic"). The values: the phone's own registers while Android had the
 * microphone on, beside the same with it off and the codec's reset values (wcd939x-regmap.c); the order: wcd939x.c. Included
 * by sm8850_dsp.c; mic_hw() has brought the clocks, the pins, the codec's reset and the bus up before.
 */
static const struct { uint16_t reg; uint8_t val; } mic_g_macro[] = {
	{ 0x000, 0x01 }, { 0x004, 0x01 }, { 0x008, 0x00 }, { 0x080, 0x00 }, { 0x084, 0x00 }, { 0x088, 0x60 }, { 0x090, 0x00 },
	{ 0x094, 0x00 }, { 0x098, 0x00 }, { 0x0a4, 0x0c }, { 0x0a8, 0x00 }, { 0x0ac, 0x00 }, { 0x0c0, 0x0e }, { 0x0c4, 0x0e },
	{ 0x0c8, 0x0e }, { 0x0cc, 0x0e }, { 0x0d0, 0x0e }, { 0x0d4, 0x0e }, { 0x100, 0x05 }, { 0x104, 0x01 }, { 0x108, 0x0a },
	{ 0x10c, 0x01 }, { 0x110, 0x00 }, { 0x114, 0x00 }, { 0x118, 0x00 }, { 0x11c, 0x00 }, { 0x120, 0x00 }, { 0x124, 0x00 },
	{ 0x128, 0x00 }, { 0x12c, 0x00 }, { 0x130, 0x00 }, { 0x134, 0x00 }, { 0x138, 0x00 }, { 0x13c, 0x00 }, { 0x200, 0x00 },
	{ 0x204, 0x00 }, { 0x208, 0x00 }, { 0x20c, 0x00 }, { 0x210, 0x00 }, { 0x214, 0x00 }, { 0x218, 0x00 }, { 0x21c, 0x00 },
	{ 0x220, 0x00 }, { 0x224, 0x00 }, { 0x228, 0x00 }, { 0x22c, 0x00 }, { 0x230, 0x00 }, { 0x234, 0x00 }, { 0x238, 0x00 },
	{ 0x23c, 0x00 }, { 0x404, 0x10 }, { 0x408, 0x0b }, { 0x40c, 0x00 }, { 0x410, 0x00 }, { 0x414, 0x00 }, { 0x418, 0x01 },
	{ 0x41c, 0x3c }, { 0x420, 0x20 }, { 0x424, 0x00 }, { 0x428, 0x00 }, { 0x42c, 0x0a }, { 0x484, 0x10 }, { 0x488, 0x0b },
	{ 0x48c, 0x00 }, { 0x490, 0x00 }, { 0x494, 0x00 }, { 0x498, 0x01 }, { 0x49c, 0x3c }, { 0x4a0, 0x20 }, { 0x4a4, 0x00 },
	{ 0x4a8, 0x00 },
};

/*
 * How loud each tenth of a second was, both channels: the average distance from the tenth's own middle, and that middle (a
 * constant is not a sound). Numbers only; nothing of the sound is kept.
 */
static struct {
	uint32_t n, tenths;
	int64_t sum[2];
	uint64_t apart[2];
	int32_t middle[2];
	uint16_t level[2][120];
	int16_t mid[2][120];
} mic_levels;

static void
mic_levels_begin(void)
{
	bzero(&mic_levels, sizeof(mic_levels));
}

static void
mic_levels_add(const int16_t *s, uint32_t frames)
{
	for (uint32_t i = 0; i < frames; i++) {
		for (unsigned c = 0; c < 2; c++) {
			int32_t d = s[2 * i + c] - mic_levels.middle[c];

			mic_levels.sum[c] += s[2 * i + c];
			mic_levels.apart[c] += (uint64_t)(d < 0 ? -d : d);
		}
		if (++mic_levels.n == 4800) {
			for (unsigned c = 0; c < 2; c++) {
				mic_levels.middle[c] = (int32_t)(mic_levels.sum[c] / 4800);
				if (mic_levels.tenths < 120) {
					mic_levels.level[c][mic_levels.tenths] = (uint16_t)MIN(mic_levels.apart[c] / 480, 65535u);  /* tenths */
					mic_levels.mid[c][mic_levels.tenths] = (int16_t)mic_levels.middle[c];
				}
				mic_levels.sum[c] = 0;
				mic_levels.apart[c] = 0;
			}
			mic_levels.tenths++;
			mic_levels.n = 0;
		}
	}
}

static void
mic_levels_say(void)
{
	uint32_t count = MIN(mic_levels.tenths, 120u);

	for (unsigned c = 0; c < 2; c++) {
		char line[230];
		size_t n = 0;

		for (uint32_t i = 0; i < count; i++) {
			n += snprintf(line + n, sizeof(line) - n, " %u.%u@%d", mic_levels.level[c][i] / 10, mic_levels.level[c][i] % 10,
			    mic_levels.mid[c][i]);
			if (n > 200 || i + 1 == count) {
				tell("adsp: mic: loudness, channel %u:%s\n", c + 1, line);
				n = 0;
			}
		}
	}
}

static bool mic_g_on;
#define MIC_G_AT(what) tell("adsp: mic: next: %s\n", what)

static unsigned
mic_g_codec(const uint16_t (*w)[2], unsigned n)
{
	unsigned bad = 0;

	for (unsigned i = 0; i < n; i++) {
		if (w[i][0] == 0) {
			sleep_ms(w[i][1]);
		} else {
			bad += !mic_swr_write(1, w[i][0], (uint8_t)w[i][1]);
		}
	}
	return bad;
}

/*
 * The frame counter both macros count with (the tree's qcom,fs-gen-sequence: VA's clock and counter on, the counter reset once,
 * TOP_CFG0's bit 1: broadcast), before the bus starts, which takes its frames from it. (12-29: without it the converters gave
 * nothing at all; after the bus's start, one constant.)
 */
static void
mic_g_frames(void)
{
	wr(mic_va_base + 0x000, 1);
	wr(mic_va_base + 0x004, 3);
	wr(mic_va_base + 0x004, 1);
	wr(mic_va_base + 0x080, 2);
	settle();
	tell("adsp: mic: the frame counter: VA %x %x top %x, TX %x %x\n", rd(mic_va_base), rd(mic_va_base + 4), rd(mic_va_base + 0x80),
	    rd(mic_tx_base), rd(mic_tx_base + 4));
}

/* the microphones: the converters' modes, each with its high-pass filter held meanwhile (0x40 HPF1, 0x20 HPF4) */
static const uint16_t mic_g_codec_on[][2] = {
	{ 0x3408, 0x18 }, { 0x3457, 0x03 }, { 0x3457, 0x02 }, { 0x300f, 0x4c }, { 0x3410, 0x05 }, { 0x300f, 0x0c },
	{ 0x3011, 0x26 }, { 0x3411, 0x50 }, { 0x3011, 0x06 },
};

/*
 * On, in Android's own order (its writes traced on the phone, 12-29 13:01: regmap_reg_write and swr_master_write). The ports' HCTRL
 * (0x1334 ...: from column 0 to 15) can only be written and reads 0: left out at first for that, and the converters heard one
 * constant while the codec's data was on the lines.
 */
static void
mic_g_start(void)
{
	/* what wcd939x_init_reg() leaves (a 0: wait so many ms) */
	static const uint16_t init[][2] = {
		{ 0x3001, 0x80 }, { 0x3001, 0xc0 }, { 0, 10 }, { 0x3001, 0x80 }, { 0x3029, 0xa5 }, { 0x345b, 0x06 }, { 0x31e1, 0x14 },
		{ 0x31df, 0x08 }, { 0x306b, 0xfa }, { 0x306e, 0xfa }, { 0x3071, 0xfa }, { 0x3074, 0xfa }, { 0x308f, 0xfa },
		{ 0x3022, 0x22 }, { 0x3023, 0x22 }, { 0x3025, 0x22 }, { 0x3026, 0x22 },
	};
	static const uint16_t inputs[][2] = {
		{ 0x3127, 0x01 }, { 0x3128, 0x20 }, { 0x300e, 0x26 }, { 0x3011, 0x06 }, { 0x3408, 0x10 }, { 0x3417, 0x1f },
		{ 0x306c, 0x01 }, { 0x306f, 0x01 }, { 0x3072, 0x81 }, { 0x3075, 0x81 }, { 0x3022, 0x62 },
	};
	uint32_t bank, a = 0xeee, b = 0xeee, c = 0xeee, d = 0xeee;
	unsigned bad = 0;

	if (mic_swr_base == 0) {
		tell("adsp: mic: the codec's bus is not up: no microphones\n");
		return;
	}
	MIC_G_AT("the codec's first settings");
	bad += mic_g_codec(init, sizeof(init) / sizeof(init[0]));
	MIC_G_AT("the TX macro's table");
	for (unsigned i = 0; i < sizeof(mic_g_macro) / sizeof(mic_g_macro[0]); i++) {
		wr(mic_tx_base + mic_g_macro[i].reg, mic_g_macro[i].val);
	}
	settle();
	MIC_G_AT("the inputs");
	bad += mic_g_codec(inputs, sizeof(inputs) / sizeof(inputs[0]));
	/* the decimators muted, their clocks on, the filter at 150 Hz and its gate pulsed (lpass_cdc_tx_macro_enable_dec()) */
	MIC_G_AT("the decimators");
	for (unsigned dec = 0; dec < 2; dec++) {
		wr(mic_tx_base + 0x400 + 0x80 * dec, 0x14);
	}
	for (unsigned dec = 0; dec < 2; dec++) {
		vm_offset_t r = mic_tx_base + 0x400 + 0x80 * dec;

		wr(r + 0x00, 0x34);
		wr(r + 0x04, 0x50);
		wr(r + 0x18, 0x02);
		wr(r + 0x18, 0x01);
		settle();
		sleep_ms(6);
		wr(r + 0x0c, 0);
		wr(r + 0x08, 0x0b);
	}
	settle();
	MIC_G_AT("the converters");
	bad += mic_g_codec(mic_g_codec_on, sizeof(mic_g_codec_on) / sizeof(mic_g_codec_on[0]));
	/* the ports in the bank not in use, that bank taken from the next frame on, then the same in the other */
	bank = rd(mic_swr_base + 0x104c) & 1;
	for (unsigned pass = 0; pass < 2; pass++) {
		uint32_t to = pass == 0 ? !bank : bank;

		MIC_G_AT(pass == 0 ? "the ports, the bank not in use" : "the ports, the other bank");
		bad += !mic_swr_write(15, 0xe0u + 0x10 * to, 1);        /* the codec's host clock halved, that bank */
		sleep_ms(1);
		for (unsigned port = 0; port < 2; port++) {
			const uint16_t s = (uint16_t)(0x100 * (port + 1) + 0x10 * to), base = (uint16_t)(0x100 * (port + 1));
			const uint32_t m = 0x1324 + 0x100 * port + 0x40 * to, channel = port + 1, lane = port + 1;
			const uint16_t slave[][2] = {
				{ (uint16_t)(s + 0x20), (uint16_t)channel }, { (uint16_t)(s + 0x22), 3 }, { (uint16_t)(s + 0x23), 0 },
				{ (uint16_t)(s + 0x24), 0 }, { (uint16_t)(s + 0x25), 0 }, { (uint16_t)(s + 0x28), (uint16_t)lane },
				{ (uint16_t)(base + 0x02), 0 },
			};

			bad += mic_g_codec(slave, sizeof(slave) / sizeof(slave[0]));
			wr(mic_swr_base + m, channel << 24 | 3);
			wr(mic_swr_base + m + 0x18, 0);
			wr(mic_swr_base + m + 0x04, lane);
			wr(mic_swr_base + m + 0x10, 0xf0);
		}
		wr(mic_swr_base + 0x101c + 0x40 * to, 0x5000f);
		settle();
		if (pass == 0) {
			wr(mic_swr_base + 0x5020, (0x60u + 0x10 * to) | 0xfu << 16 | 15u << 20 | 0x0fu << 24);
			for (unsigned i = 0; i < 100 && (rd(mic_swr_base + 0x104c) & 1) == bank; i++) {
				sleep_ms(1);
			}
		}
	}
	mic_g_on = true;
	MIC_G_AT("the mute off");
	sleep_ms(80);
	for (unsigned dec = 0; dec < 2; dec++) {
		wr(mic_tx_base + 0x400 + 0x80 * dec, 0x24);     /* the mute off */
	}
	settle();
	mic_swr_read(1, 0x3001, &a);
	mic_swr_read(1, 0x3022, &b);
	mic_swr_read(1, 0x3408, &c);
	mic_swr_read(1, 0x3410, &d);
	tell("adsp: mic: THE MICROPHONES ARE ON (%u writes not taken): bias %x (80), micbias 1 %x (62), clocks %x (18), modes %x (5); bus bank "
	    "%u -> %u, frame %x, port 3 %x, port 4 %x, irq %x; DEC0 %x DEC1 %x (24)\n", bad, a, b, c, d, bank, rd(mic_swr_base + 0x104c) & 1,
	    rd(mic_swr_base + 0x101c + 0x40 * (rd(mic_swr_base + 0x104c) & 1)), rd(mic_swr_base + 0x1324), rd(mic_swr_base + 0x1424),
	    rd(mic_swr_base + MIC_SWR_V2_IRQ_STATUS), rd(mic_tx_base + 0x400), rd(mic_tx_base + 0x480));
	/* (the filters at their own 4 Hz and pulsed again 300 ms on, as Android: here at once, the mute being 80 ms behind) */
	for (unsigned dec = 0; dec < 2; dec++) {
		vm_offset_t r = mic_tx_base + 0x400 + 0x80 * dec;

		wr(r + 0x04, 0x10);
		wr(r + 0x18, 0x02);
		wr(r + 0x18, 0x01);
	}
	settle();
}

/* (adsp_mic_cmp=1) the TX and VA macros' registers now, those that are not 0 */
static void
mic_g_dump(void)
{
	char line[220];
	size_t n = 0;

	for (uint32_t r = 0; r < 0x9000; r += 4) {
		uint32_t reg = r < 0x500 ? r : r >= 0x3000 && r < 0x3120 ? r : ~0u, v;

		if (reg == ~0u) {
			continue;
		}
		v = rd(reg < 0x500 ? mic_tx_base + reg : mic_va_base + (reg - 0x3000));
		if (v != 0) {
			n += snprintf(line + n, sizeof(line) - n, " %x=%x", reg, v);
		}
		if (n > 190) {
			tell("adsp: macdump%s\n", line);
			n = 0;
		}
	}
	if (n != 0) {
		tell("adsp: macdump%s\n", line);
	}
}

/*
 * adsp_mic_try=1, a test while the graph runs: 3 s in, the codec's ports send SoundWire's own noise (DPn_PortCtrl's data mode 1:
 * PRBS), at 6 s all ones (3), from 8 s on the microphones again. With each, how often the bus's lines were seen high in 2000
 * looks (clock, data 0, 1, 2: LPI pins 0, 1, 2, 14).
 */
static void
mic_g_try(uint64_t ms)
{
	static const struct { uint32_t at; uint8_t mode; const char *what; } steps[] = {
		{ 1000, 0, "the microphones" }, { 3000, 1, "the bus's noise" }, { 6000, 3, "all ones" }, { 8000, 0, "the microphones, switched off and on" },
	};
	static const unsigned pins[] = { 0, 1, 2, 14 };
	static unsigned next;
	static vm_offset_t lpi;
	uint32_t high[4] = { 0 }, a = 0xeee, b = 0xeee;

	if (next >= sizeof(steps) / sizeof(steps[0]) || ms < steps[next].at) {
		return;
	}
	if (lpi == 0) {
		lpi = ml_io_map(MIC_LPI_PHYS, 0x10000);
	}
	if (next == 3) {
		static const uint16_t down[][2] = {
			{ 0x3410, 0 }, { 0x3411, 0 }, { 0x3408, 0 }, { 0x3022, 0x22 }, { 0, 10 },
		};

		mic_g_codec(down, sizeof(down) / sizeof(down[0]));      /* the converters off and on again, the bus running all the while */
		mic_g_codec(mic_g_codec_on, sizeof(mic_g_codec_on) / sizeof(mic_g_codec_on[0]));
	}
	mic_swr_write(1, 0x102, (uint8_t)(steps[next].mode << 2));
	mic_swr_write(1, 0x202, (uint8_t)(steps[next].mode << 2));
	sleep_ms(2);
	mic_swr_read(1, 0x102, &a);
	mic_swr_read(1, 0x202, &b);
	for (unsigned i = 0; i < 2000; i++) {
		for (unsigned p = 0; p < 4; p++) {
			high[p] += rd(lpi + 0x1000UL * pins[p] + 4) & 1;
		}
	}
	tell("adsp: mic: try, %u ms: %s (port control %x %x): lines high of 2000: clock %u, data %u %u %u; pins %x %x %x %x\n", steps[next].at,
	    steps[next].what, a, b, high[0], high[1], high[2], high[3], rd(lpi), rd(lpi + 0x1000), rd(lpi + 0x2000), rd(lpi + 0xe000));
	next++;
}

/* the reverse: nothing listens, and the microphones have no supply, from here on */
static void
mic_g_stop(void)
{
	static const uint16_t off[][2] = {
		{ 0x120, 0 }, { 0x130, 0 }, { 0x220, 0 }, { 0x230, 0 }, { 0x300e, 0x26 }, { 0x3011, 0x06 }, { 0x3410, 0 }, { 0x3411, 0 },
		{ 0x3408, 0 }, { 0x3127, 0 }, { 0x3128, 0 }, { 0x3022, 0x22 },
	};
	unsigned bad;
	uint32_t b = 0xeee;

	if (!mic_g_on) {
		return;
	}
	mic_g_on = false;
	for (unsigned dec = 0; dec < 2; dec++) {
		wr(mic_tx_base + 0x400 + 0x80 * dec, 0x14);
		wr(mic_tx_base + 0x400 + 0x80 * dec, 0x54);
		wr(mic_tx_base + 0x400 + 0x80 * dec, 0x04);
	}
	bad = mic_g_codec(off, sizeof(off) / sizeof(off[0]));
	wr(mic_swr_base + 0x1324, 0);
	wr(mic_swr_base + 0x1364, 0);
	wr(mic_swr_base + 0x1424, 0);
	wr(mic_swr_base + 0x1464, 0);
	settle();
	mic_swr_read(1, 0x3022, &b);
	tell("adsp: mic: the microphones are OFF (%u writes not taken): micbias 1 %x (22)\n", bad, b);
}
