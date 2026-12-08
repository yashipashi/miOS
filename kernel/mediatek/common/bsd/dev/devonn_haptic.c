/*
 * The devonn's vibration motor behind /dev/mapple-haptic (bsd/dev/mapple_audio.c): an Awinic AW8622x LRA driver on
 * I2C3 at 0x58 (DT address 0x5A, aw862xx_i2c_addr 0x58), reset GPIO12, interrupt GPIO21 (unused here).
 *
 * Facts from Motorola's driver (motorola-kernel-modules drivers/misc/awinic/aw862x: haptic_nv.c, aw8622x.c/.h,
 * MMI-U1TOS34.1-157-5-13) and the devonn overlay's haptic_nv node; written from scratch. The motor runs in CONT mode
 * (the chip's own F0-tracking drive), which needs no RAM waveform: Motorola's DT drive levels (DRV1 0x7F, DRV2 0x38),
 * brake, BEMF and sine settings. No F0 calibration is done (the LRA trim keeps its reset value).
 *
 * iOS's haptics (the plug-in's "Actuator" device, mapple/userland/audio) arrive as waveform loudness: the motor runs
 * while it is loud enough (at least 30 ms), at most 2 s at a time, then rests 0.5 s.
 *
 * Boot-arg mp_haptic (default 2): 0 off; 1 one 150 ms buzz 25 s after start, then off; 2 iOS's haptics drive it
 * (after the same buzz if mp_haptic_test=1). (mp_vib_steps is the realme 8i's PMIC motor, bsd/dev/mtk_audio.c.)
 */
#if defined(ARM64_BOARD_CONFIG_MT6781)
#include <stdbool.h>
#include <stdint.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <sys/mapple_audio.h>

extern kern_return_t thread_terminate(thread_t thread);
extern int mapple_gpio_set(uint32_t pin, int high);                                    /* MTKIO.cpp */
extern int mapple_i2c_xfer_bus(uint32_t bus, uint8_t addr, const uint8_t *wbuf, uint32_t wlen, uint8_t *rbuf, uint32_t rlen);
extern uint32_t mt6855_haptic_pins(void);                                             /* MTKDevonnReceiver.inc */
void devonn_haptic_start(void);

#define BUS             3
#define RESET_PIN       12

#define REG_ID          0x00            /* reads 0x00 on the AW8622x; 0xAA written = soft reset */
#define REG_SYSINT      0x02
#define REG_PLAYCFG3    0x08            /* [1:0] play mode: 0 RAM, 2 CONT */
#define REG_PLAYCFG4    0x09            /* bit 0 GO, bit 1 STOP */
#define REG_CONTCFG3    0x1a            /* drive width */
#define REG_CONTCFG5    0x1c            /* [3:0] brake gain */
#define REG_CONTCFG6    0x1d            /* bit 7 F0 tracking, [6:0] DRV1 level */
#define REG_CONTCFG7    0x1e            /* DRV2 level */
#define REG_CONTCFG9    0x20            /* DRV2 time */
#define REG_CONTCFG10   0x21            /* brake time */
#define REG_CONTCFG13   0x24            /* [7:4] TSET, [3:0] BEMF set */
#define REG_TRGCFG8     0x3a            /* [4:3] TRIG1 mode */
#define REG_GLBRD5      0x3f            /* [3:0] global state, 0 = standby */
#define REG_SYSCTRL2    0x44            /* [1:0] PWM rate (2 = 12 kHz), bit 6 standby */
#define REG_SYSCTRL3    0x45            /* SIN_H, SIN_L, COS_H, COS_L at 0x45..0x48 */
#define REG_SYSCTRL7    0x49            /* [2:0] D2S gain */
#define REG_EFRD9       0x64            /* (& 0x41): 0x00 AW86224/5, 0x01 AW86223 */
#define REG_ANACFG8     0x77

static uint32_t steps = 2, test;
static uint8_t ADDR = 0x58;            /* Motorola's driver tries the DT address 0x5A when 0x58 does not answer */
static uint64_t until;                  /* mach time the motor may run to: the haptic sink sets it */

static void
ms(uint32_t n)
{
	delay_for_interval(n, NSEC_PER_MSEC);
}

static bool
wr(uint8_t reg, uint8_t v)
{
	uint8_t b[2] = { reg, v };

	return mapple_i2c_xfer_bus(BUS, ADDR, b, 2, NULL, 0) == 0;
}

static bool
rd(uint8_t reg, uint8_t *v)
{
	return mapple_i2c_xfer_bus(BUS, ADDR, &reg, 1, v, 1) == 0;
}

static bool
bits(uint8_t reg, uint8_t mask, uint8_t v)
{
	uint8_t old;

	return rd(reg, &old) && wr(reg, (uint8_t)((old & ~mask) | v));
}

static bool
standby(void)
{
	uint8_t st = 0xff;

	if (!wr(REG_PLAYCFG4, 0x02)) {
		return false;
	}
	for (int i = 0; i < 40; i++) {
		if (rd(REG_GLBRD5, &st) && (st & 0x0f) == 0) {
			return true;
		}
		ms(2);
	}
	/* forced, as Motorola's driver does */
	return bits(REG_SYSCTRL2, 0x40, 0x40) && bits(REG_SYSCTRL2, 0x40, 0);
}

static bool
chip_init(void)
{
	uint8_t id = 0xff, ef = 0xff, reg = REG_ID;

	/* I2C3's driver may start after this one: -1 is "no such bus yet", anything else is an answer or a NACK */
	for (int i = 0; i < 100 && mapple_i2c_xfer_bus(BUS, ADDR, &reg, 1, &id, 1) == -1; i++) {
		ms(100);
	}
	uint32_t modes = mt6855_haptic_pins();
	printf("haptic: pin modes found: GPIO12 %u, SCL3 %u, SDA3 %u (want 0, 1, 1)\n", modes & 15, (modes >> 8) & 15,
	    (modes >> 16) & 15);
	if (mapple_gpio_set(RESET_PIN, 0) != 0) {
		printf("haptic: reset GPIO%u refused\n", RESET_PIN);
		return false;
	}
	ms(2);
	(void)mapple_gpio_set(RESET_PIN, 1);
	ms(4);
	if (!rd(REG_ID, &id)) {
		ADDR = 0x5a;
		(void)rd(REG_ID, &id);
	}
	if (id != 0x00 || !rd(REG_EFRD9, &ef)) {
		printf("haptic: no AW8622x on I2C%u 0x%02x (id %s 0x%02x)\n", BUS, ADDR, id == 0xff ? "unread" : "read", id);
		(void)mapple_gpio_set(RESET_PIN, 0);
		return false;
	}
	(void)wr(REG_ID, 0xaa);                 /* soft reset */
	ms(3);
	static const uint8_t sine[4] = { 0x05, 0xb2, 0xff, 0xef };
	bool ok = standby() && bits(REG_SYSCTRL2, 0x03, 0x02);
	for (uint8_t i = 0; i < 4 && ok; i++) {
		ok = wr((uint8_t)(REG_SYSCTRL3 + i), sine[i]);
	}
	ok = ok && bits(REG_TRGCFG8, 0x18, 2 << 3) && bits(REG_ANACFG8, 0x40, 0xc0) && bits(REG_SYSCTRL7, 0x07, 0x05) &&
	    bits(REG_CONTCFG13, 0xff, (6 << 4) | 2) && wr(REG_CONTCFG10, 0x08) && wr(REG_CONTCFG3, 0x56) &&
	    bits(REG_CONTCFG5, 0x0f, 0x0a);
	printf("haptic: AW8622%s (efrd9 0x%02x) on I2C%u 0x%02x: %s\n", (ef & 0x41) == 0x01 ? "3" : "4/5", ef, BUS, ADDR,
	    ok ? "ready, CONT mode" : "setup FAILED");
	return ok;
}

static bool
motor(bool on)
{
	if (!on) {
		return wr(REG_PLAYCFG4, 0x02);
	}
	return bits(REG_PLAYCFG3, 0x03, 0x02) && bits(REG_CONTCFG6, 0xff, 0x80 | 0x7f) && wr(REG_CONTCFG7, 0x38) &&
	       wr(REG_CONTCFG9, 0xff) && wr(REG_PLAYCFG4, 0x01);
}

static bool
running(void)
{
	uint8_t st = 0;

	return rd(REG_GLBRD5, &st) && (st & 0x0f) != 0;
}

static void
haptic_sink(uint32_t peak, uint32_t frames)
{
	uint64_t now = mach_absolute_time(), length, least;

	if (peak < 2048) {      /* 24 dB under full scale: too quiet to be felt */
		return;
	}
	nanoseconds_to_absolutetime((uint64_t)frames * NSEC_PER_SEC / 48000, &length);
	nanoseconds_to_absolutetime(30 * NSEC_PER_MSEC, &least);
	length = length > least ? length : least;
	if (now + length > __atomic_load_n(&until, __ATOMIC_RELAXED)) {
		__atomic_store_n(&until, now + length, __ATOMIC_RELAXED);
	}
}

static void
haptic_thread(__unused void *arg, __unused wait_result_t w)
{
	uint64_t second, half, since = 0, rest = 0;
	bool on = false;
	unsigned buzzes = 0, failures = 0;

	if (!chip_init()) {
		thread_terminate(current_thread());
	}
	if (steps == 1 || test) {
		ms(25000);
		bool ok = motor(true);
		ms(150);
		uint8_t st = 0xff;
		(void)rd(REG_GLBRD5, &st);
		printf("haptic: test buzz 150 ms: %s, state 0x%02x during it\n", ok ? "started" : "FAILED", st);
		(void)standby();
		if (steps == 1) {
			(void)mapple_gpio_set(RESET_PIN, 0);
			thread_terminate(current_thread());
		}
	}
	nanoseconds_to_absolutetime(NSEC_PER_SEC, &second);
	half = second / 2;
	mapple_audio_set_haptic(haptic_sink);
	printf("haptic: iOS's haptics run the motor\n");
	for (;; ms(5)) {
		uint64_t now = mach_absolute_time();
		bool want = now < __atomic_load_n(&until, __ATOMIC_RELAXED) && now >= rest;

		if (on && now - since > 2 * second) {   /* at most 2 s at a time, then 0.5 s off */
			want = false;
			rest = now + half;
		}
		if (want != on) {
			bool ok = want ? motor(true) : standby();
			on = ok ? want : false;
			since = now;
			if (on && ++buzzes <= 20) {
				printf("haptic: motor on (%u)\n", buzzes);
			}
			if (!ok && ++failures <= 5) {
				printf("haptic: motor %s FAILED\n", want ? "start" : "stop");
			}
		} else if (on && !running()) {
			(void)motor(true);      /* the CONT drive ended by itself: go on while wanted */
		}
	}
}

void
devonn_haptic_start(void)
{
	static bool started;
	thread_t t;

	if (started) {
		return;
	}
	started = true;
	(void)PE_parse_boot_argn("mp_haptic", &steps, sizeof(steps));
	(void)PE_parse_boot_argn("mp_haptic_test", &test, sizeof(test));
	printf("haptic: mp_haptic=%u%s\n", steps, test ? ", test buzz" : "");
	if (steps == 0) {
		return;
	}
	if (kernel_thread_start(haptic_thread, NULL, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
	}
}
#endif /* ARM64_BOARD_CONFIG_MT6781 */
