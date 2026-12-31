/*
 * vbat_sm8650.c (giuliac, 2026-12-28): the OnePlus Ace 5's battery level from its voltage, boot-arg vbat=1.
 *
 * vbat.c is the Xiaomi 17 Pro Max's: the same kind of converter (qcom,spmi-adc5-gen3, "vadc@9000": slave 0, peripheral 0x90), but beside it
 * that phone's fuel gauge and charge pump, whose registers mean something else here. This file asks the converter for one channel, the
 * battery's sense line on the PM8550B (live tree: pm8550b_vbat_sns_qbg, 0x78f, divided by 3), and reads whether the cable is in.
 * It WRITES only the converter's request registers, only through a channel the arbiter says is this system's; no charger register, ever.
 *
 * The level is what the phone's own gauge says, once the audio DSP tells it (adsp=1); until then, or without it, an estimate: a lithium-ion curve (vbat_core.h) moved by what this phone showed in Android on that day (4246 mV, 92 %).
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/board/input.h>
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "log.h"

HAKIOS_DEFINE_SAY(ml_get_interrupts_enabled())

#include "mmio.h"
#include "spmi.h"
#include "vbat_core.h"

#define ADC_ID                  0x090
#define ADC_HS                  0x45            /* 1: ready for a request */
#define ADC_STATUS1             0x46            /* [7] the last one failed */
#define ADC_EOC_STS             0x4a            /* [0] slot 0 converted */
#define ADC_EOC_CLR             0x4b
#define ADC_CONV_ERR_CLR        0x4e
#define ADC_SID                 0x4f            /* then slot, timer, digital, averaging, channel, settling: to 0x55 */
#define ADC_SLOT                0x50
#define ADC_DATA0               0x5c
#define ADC_CONV_REQ            0xe5
#define BATTERY_SID             0x07            /* the PM8550B */
#define BATTERY_CHANNEL         0x8f
#define USBIN_ID                0x729           /* its USB input: slave 7, peripheral 0x29; read only, if it says it is one */
#define USBIN_RT_STS            0x10
#define USBIN_PLUGIN            0x10
#define LOOK_S                  30
#define CURVE_MV                90              /* added before the curve: 4246 + 90 mV is 92 % on it, and was in Android */

static struct hakios_spmi arb;
static vm_offset_t adc_write;
static uint32_t adc_channel, usbin_channel;
static bool usbin_known;

static const char *
from(uint32_t channel, uint8_t reg, uint8_t *bytes, uint32_t count)
{
	const char *problem = NULL;

	for (int tries = 0; tries < 10; tries++) {
		hakios_spmi_lock();
		problem = hakios_spmi_read(hakios_spmi_observer(&arb, channel), reg, bytes, count);
		hakios_spmi_unlock();
		if (problem == NULL || strcmp(problem, SPMI_SAYS_DROPPED) != 0) {
			break;
		}
		delay_for_interval(1, NSEC_PER_MSEC);
	}
	return problem;
}

static uint8_t
adc(uint8_t reg)
{
	uint8_t b = 0xff;

	(void)from(adc_channel, reg, &b, 1);
	return b;
}

static bool
adc_put(uint8_t reg, uint8_t value)
{
	const char *problem = NULL;

	if (reg != ADC_EOC_CLR && reg != ADC_CONV_ERR_CLR && reg != ADC_CONV_REQ && !(reg >= ADC_SID && reg <= ADC_SID + 6)) {
		return false;                   /* (nothing else is ever written) */
	}
	for (int tries = 0; tries < 10; tries++) {
		hakios_spmi_lock();
		problem = hakios_spmi_write(adc_write, reg, value);
		hakios_spmi_unlock();
		if (problem == NULL || strcmp(problem, SPMI_SAYS_DROPPED) != 0) {
			break;
		}
		delay_for_interval(1, NSEC_PER_MSEC);
	}
	return problem == NULL;
}

/* the battery's voltage in millivolts, or -1 (Linux qcom-spmi-adc5-gen3.c, one immediate conversion on slot 0) */
static int
battery_mv(void)
{
	uint8_t setup[7], code[2] = { 0, 0 };
	bool good = true;
	int i, raw;

	if (adc(ADC_STATUS1) & 0x80) {
		good = adc_put(ADC_CONV_ERR_CLR, 1) && adc_put(ADC_SLOT, 0) && adc_put(ADC_CONV_REQ, 1);
	}
	for (i = 0; i < 50 && !(adc(ADC_HS) == 1 && adc(ADC_CONV_REQ) == 0); i++) {
		delay_for_interval(1, NSEC_PER_MSEC);
	}
	if (!good || i == 50 || from(adc_channel, ADC_SID, setup, 7) != NULL) {
		return -1;
	}
	setup[0] = BATTERY_SID;
	setup[1] = 0x80;                        /* a conversion, slot 0 */
	setup[2] = 1;                           /* now */
	setup[3] = (uint8_t)((setup[3] & ~0x3c) | 2 << 4 | 2 << 2);     /* absolute calibration, decimation 1360 */
	setup[4] = 0x80;                        /* one sample */
	setup[5] = BATTERY_CHANNEL;
	setup[6] = 0;                           /* settling 15 us */
	for (i = 0; i < 7 && good; i++) {
		good = adc_put((uint8_t)(ADC_SID + i), setup[i]);
	}
	good = good && adc_put(ADC_CONV_REQ, 1);
	for (i = 0; good && i < 200 && !(adc(ADC_EOC_STS) & 1); i++) {
		if (adc(ADC_STATUS1) & 0x80) {
			good = false;
		}
		delay_for_interval(1, NSEC_PER_MSEC);
	}
	good = good && i < 200 && from(adc_channel, ADC_DATA0, code, 2) == NULL;
	(void)adc_put(ADC_EOC_CLR, 1);
	(void)adc_put(ADC_SLOT, 0);
	(void)adc_put(ADC_CONV_REQ, 1);
	raw = code[0] | code[1] << 8;
	/* 1.875 V full scale at 0x70e4, a third of the battery's */
	return good && raw <= 0x7fff ? (int)((int64_t)raw * 1875 * 3 / 0x70e4) : -1;
}

static int
cable_in(void)
{
	uint8_t status;

	return !usbin_known || from(usbin_channel, USBIN_RT_STS, &status, 1) != NULL ? -1 : (status & USBIN_PLUGIN) != 0;
}

/* what the phone's own gauge says, by the audio DSP (board/sm8850_dsp.c, battmgr_thread()), and when */
static volatile uint32_t gauge_percent;
static volatile uint64_t gauge_at;

void hakios_vbat_sm8650_percent(uint32_t percent);
void
hakios_vbat_sm8650_percent(uint32_t percent)
{
	gauge_percent = percent;
	__asm__ volatile ("dmb ish" ::: "memory");
	gauge_at = mach_absolute_time();
}

/* the gauge's percentage if it was heard in the last two minutes, or -1 */
static int
gauge(void)
{
	uint64_t at = gauge_at, ns;

	if (at == 0) {
		return -1;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - at, &ns);
	return ns < 120 * NSEC_PER_SEC ? (int)gauge_percent : -1;
}

static void
vbat_thread(__unused void *parameter, __unused wait_result_t result)
{
	int smoothed = -1, before = -2;
	unsigned looks = 0, failed = 0;

	for (;; looks++) {
		int mv = battery_mv(), cable = cable_in();
		struct hakios_battery_state s;

		if (mv < 2500 || mv > 4700) {
			if (failed++ < 5) {
				say("vbat: no usable reading (%d mV)\n", mv);
			}
		} else {
			/* (each burst of work makes it dip: a slow average, begun again when the cable comes or goes) */
			smoothed = smoothed < 0 || cable != before ? mv : (smoothed * 3 + mv) / 4;
			before = cable;
			memset(&s, 0, sizeof(s));
			s.size = sizeof(s);
			s.percent_hundredths = gauge() >= 0 ? gauge() * 100 : vbat_tenths_at(smoothed + CURVE_MV) * 10;
			s.voltage_uv = smoothed * 1000;
			s.temperature_hundredths = 2500;        /* not measured */
			s.present = 1;
			s.external = cable != 0;
			s.status = cable == 0 ? 2 : 1;          /* discharging; on the cable, taken for charging */
			hakios_battery_report(&s);
			if (looks < 3 || looks % 20 == 0) {
				say("vbat: %d mV (now %d), %s %d %%, cable %s\n", smoothed, mv, gauge() >= 0 ? "the gauge says" : "about",
				    s.percent_hundredths / 100,
				    cable < 0 ? "not known" : cable ? "in" : "out");
			}
		}
		delay_for_interval(looks < 3 ? 2 : LOOK_S, NSEC_PER_SEC);
	}
}

void hakios_vbat_sm8650_init(void);
void
hakios_vbat_sm8650_init(void)
{
	const struct hakios_board *board = hakios_board();
	uint32_t wanted = 0;
	thread_t thread;

	if (!PE_parse_boot_argn("vbat", &wanted, sizeof(wanted)) || wanted == 0 || board == NULL || strcmp(board->name, "giuliac") != 0) {
		return;
	}
	if (!hakios_spmi_map(&arb) || !hakios_spmi_is_v7(&arb)) {
		say("vbat: the PMIC arbiter is not this phone's (version %#x)\n", arb.version);
		return;
	}
	for (uint32_t n = 0; n < arb.channels; n++) {
		uint32_t map = hakios_spmi_channel_map(&arb, n);
		uint8_t is[2];

		if (map != 0 && SPMI_ID_OF(map) == ADC_ID && hakios_spmi_channel_owner(&arb, n) == arb.system) {
			adc_channel = n;
			adc_write = hakios_spmi_map_write(&arb, n);
		} else if (map != 0 && SPMI_ID_OF(map) == USBIN_ID && !usbin_known && from(n, 0x04, is, 2) == NULL) {
			usbin_known = is[0] == 0x02;    /* (a charger's block) */
			usbin_channel = n;
			say("vbat: the USB input's block says type %#x, subtype %#x%s\n", is[0], is[1], usbin_known ? "" : ": not used");
		}
	}
	if (adc_write == 0) {
		say("vbat: the voltage converter is not this system's to ask: no battery level\n");
		return;
	}
	say("vbat: the voltage converter is channel %u, ours to ask\n", adc_channel);
	if (kernel_thread_start(vbat_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
