/*
 * devonn's (MT6855) cameras, behind the boot-arg mp_cam_steps: steps 0 to N-1 run (default 0, nothing; 0 on a safe
 * boot). mtk_cam.c hands over to this file when the ADT says MT6855 (mt6855_scp_detect). Sensor facts: devonn_cam.h
 * and mapple/research/devonn-camera-sensors.md; SoC facts: mapple/research/mt6855-camera-soc.md.
 *
 * 0  read only, at boot and on the USB link's "cam status": every camera pin (mode, direction, driven and read
 *    level), topckgen's camtg muxes (the MCLKs), the CAM_MAIN and CSI_RX power domains. Nothing of CAMSYS, SENINF
 *    or CAMSV is read: they hang the bus while unpowered.
 * 1  only on the USB link's "cam power SENSOR" (main, front, macro, depth): that sensor powered up in the stock
 *    sequence (rails are GPIO-switched regulators), its 24 MHz MCLK on (camtg sel 1, CMMCLKn = pin function 1), its
 *    chip ID read 2 ms and 12 ms after power-up ended, then everything off again in reverse and the camtg mux and pin
 *    modes put back as they were. Power-up gives up after UP_MS; I2C transfers end within 100 ms (MTKI2C).
 */
#if defined(ARM64_BOARD_CONFIG_MT6781)
#include <stdbool.h>
#include <stdint.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include "devonn_cam.h"

extern kern_return_t thread_terminate(thread_t thread);
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern int mapple_i2c_xfer_bus(uint32_t bus, uint8_t addr, const uint8_t *wbuf, uint32_t wlen, uint8_t *rbuf, uint32_t rlen);
extern int mapple_gpio_set(uint32_t pin, int high);                                     /* iokit/Kernel/arm/MTKIO.cpp */
extern int mapple_gpio_get(uint32_t pin, int *high);
void devonn_cam_start(uint32_t steps);                                                  /* mtk_cam.c */
void devonn_cam_link(const char *args, char *out, size_t outLen);
void devonn_cam_pins_i2c0(void);                                                        /* mtk_torch.c */

#define UP_MS           2000

/* registers (mt6855-camera-soc.md 1.1, 1.3; pinctrl-mt6855.c) */
#define MT6855_GPIO     0x10005000u
#define GPIO_DIR(p)     (0x000u + 0x10u * ((p) / 32))
#define GPIO_DOUT(p)    (0x100u + 0x10u * ((p) / 32))
#define GPIO_DIN(p)     (0x200u + 0x10u * ((p) / 32))
#define GPIO_MODE(p)    (0x300u + 0x10u * ((p) / 8))
#define GPIO_MWR        0xcu            /* a nibble's bit 3 lets its other three bits be written */
#define MT6855_TOPCK    0x10000000u
#define CLK_CFG_UPDATE  0x004u
#define CLK_CFG_2       0x030u          /* camtg [2:0], camtg2 [10:8], camtg3 [18:16], camtg4 [26:24]; pdn 7/15/23/31 */
#define CLK_CFG_3       0x040u          /* camtg5 [2:0], camtg6 [10:8] */
#define CLK_SET         0x4u
#define CLK_CLR         0x8u
#define CAMTG_24MHZ     1u              /* univpll_192m_d8 */
#define MT6855_SPM      0x1c001000u
#define SPM_CAM_MAIN    0xe44u
#define SPM_CSI_RX      0xf48u
#define SPM_STATUS      0xf34u
#define SPM_STATUS_2ND  0xf38u

static LCK_GRP_DECLARE(dcam_grp, "devonn_cam");
static LCK_MTX_DECLARE(dcam_lock, &dcam_grp);
static uint32_t steps;
static char boot_line[2048];
static vm_offset_t gpio, top, spm;

static uint32_t
rd(vm_offset_t b, uint32_t off)
{
	return *(volatile uint32_t *)(b + off);
}

static void
wr(vm_offset_t b, uint32_t off, uint32_t v)
{
	*(volatile uint32_t *)(b + off) = v;
	__builtin_arm_dsb(0xf);
}

static void
map(void)
{
	if (gpio == 0) {
		gpio = ml_io_map(MT6855_GPIO, 0x1000);
		top = ml_io_map(MT6855_TOPCK, 0x1000);
		spm = ml_io_map(MT6855_SPM, 0x1000);
	}
}

#define say(...) do { if (o < len) o += (size_t)snprintf(out + o, len - o, __VA_ARGS__); } while (0)

static uint32_t
pin_mode(uint32_t pin)
{
	return (rd(gpio, GPIO_MODE(pin)) >> (4 * (pin % 8))) & 7;
}

static void
set_mode(uint32_t pin, uint32_t mode)
{
	wr(gpio, GPIO_MODE(pin) + GPIO_MWR, (0x8u | mode) << (4 * (pin % 8)));
}

static size_t
pin_line(uint32_t pin, char *out, size_t len)
{
	uint32_t bit = 1u << (pin % 32);
	size_t o = 0;

	say(" %u:m%u %s%u/%u", pin, pin_mode(pin), (rd(gpio, GPIO_DIR(pin)) & bit) ? "o" : "i",
	    (rd(gpio, GPIO_DOUT(pin)) & bit) != 0, (rd(gpio, GPIO_DIN(pin)) & bit) != 0);
	return o;
}

/* camtg mux n (0 = camtg for CMMCLK0, I) in CLK_CFG_2 */
static uint32_t
camtg_shift(unsigned n)
{
	return 8u * n;
}

/* Step 0. Under dcam_lock. */
static size_t
status(char *out, size_t len)
{
	static const uint16_t rails[] = { DCAM_GPIO_DOVDD, DCAM_GPIO_DVDD_IN, DCAM_GPIO_DVDD_MAIN, DCAM_GPIO_DVDD_FRONT,
		                          DCAM_GPIO_AVDD, DCAM_GPIO_AVDD_MAIN, DCAM_GPIO_AF };
	size_t o = 0;
	unsigned k;

	map();
	say("cam: step 0: rails (pin:mode dir out/in):");
	for (k = 0; k < sizeof(rails) / sizeof(rails[0]); k++) {
		o += pin_line(rails[k], out + (o < len ? o : len), o < len ? len - o : 0);
	}
	say("\ncam: step 0: RST, MCLK:");
	for (k = 0; k < DCAM_N; k++) {
		o += pin_line(dcam_sensors[k].rst_gpio, out + (o < len ? o : len), o < len ? len - o : 0);
		o += pin_line(dcam_sensors[k].mclk_gpio, out + (o < len ? o : len), o < len ? len - o : 0);
	}
	say("\ncam: step 0: I2C0/2/4/8 pins:");
	for (k = 4; k < sizeof(dcam_func1_pins) / sizeof(dcam_func1_pins[0]); k++) {
		o += pin_line(dcam_func1_pins[k], out + (o < len ? o : len), o < len ? len - o : 0);
	}
	uint32_t c2 = rd(top, CLK_CFG_2), c3 = rd(top, CLK_CFG_3);
	say("\ncam: step 0: CLK_CFG_2 %#x (camtg1-4 sel %u %u %u %u, off %u%u%u%u), CLK_CFG_3 %#x\n", c2, c2 & 7,
	    (c2 >> 8) & 7, (c2 >> 16) & 7, (c2 >> 24) & 7, (c2 >> 7) & 1, (c2 >> 15) & 1, (c2 >> 23) & 1, c2 >> 31, c3);
	uint32_t st = rd(spm, SPM_STATUS), st2 = rd(spm, SPM_STATUS_2ND);
	say("cam: step 0: SPM CAM_MAIN %#x (status %u/%u), CSI_RX %#x, MM_INFRA status %u/%u\n", rd(spm, SPM_CAM_MAIN),
	    (st >> 17) & 1, (st2 >> 17) & 1, rd(spm, SPM_CSI_RX), (st >> 27) & 1, (st2 >> 27) & 1);
	return o;
}

static uint64_t
ms_since(uint64_t t0)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	return ns / NSEC_PER_MSEC;
}

static bool
gpio_out(uint16_t pin, int high)
{
	int now = -1;

	set_mode(pin, 0);
	return mapple_gpio_set(pin, high) == 0 && mapple_gpio_get(pin, &now) == 0 && now == (high != 0);
}

static int
chip_id(const struct dcam_sensor_info *si, uint16_t *id)
{
	uint8_t r[2], hi = 0, lo = 0;
	unsigned n;
	int err;

	if (si->page_reg) {
		uint8_t w[2] = { si->page_reg, 0 };
		if ((err = mapple_i2c_xfer_bus(si->bus, si->addr, w, 2, NULL, 0)) != 0) {
			return err;
		}
	}
	n = dcam_id_reg(si, 0, r);
	if ((err = mapple_i2c_xfer_bus(si->bus, si->addr, r, n, &hi, 1)) != 0) {
		return err;
	}
	n = dcam_id_reg(si, 1, r);
	if ((err = mapple_i2c_xfer_bus(si->bus, si->addr, r, n, &lo, 1)) != 0) {
		return err;
	}
	*id = (uint16_t)(hi << 8 | lo);
	return 0;
}

static size_t
id_line(const struct dcam_sensor_info *si, const char *when, char *out, size_t len)
{
	uint16_t id = 0;
	size_t o = 0;
	int err = chip_id(si, &id);

	if (err) {
		say("cam: step 1: %s %s: %s\n", si->name, when, err == -1 ? "no bus (i2c node / mp_cam_steps)" : "no answer");
	} else {
		say("cam: step 1: %s %s: chip ID %#06x%s\n", si->name, when, id, id == si->chip_id ? " OK" : " (unexpected)");
	}
	return o;
}

/* Step 1. Under dcam_lock. */
static size_t
power(unsigned s, char *out, size_t len)
{
	const struct dcam_sensor_info *si = &dcam_sensors[s];
	uint8_t users[DCAM_RAILS] = { 0 };
	uint16_t g[2];
	uint8_t lv[2];
	uint32_t modes[sizeof(dcam_func1_pins) / sizeof(dcam_func1_pins[0])], c2, sh = camtg_shift(si->mclk), k;
	uint64_t t0;
	size_t o = 0;
	bool ok = true;
	int n, done = 0;

	map();
	for (k = 0; k < DCAM_RAILS; k++) {
		static const uint16_t railpin[DCAM_RAILS] = { DCAM_GPIO_DOVDD, DCAM_GPIO_DVDD_IN, DCAM_GPIO_DVDD_MAIN,
			                                      DCAM_GPIO_DVDD_FRONT, DCAM_GPIO_AVDD, DCAM_GPIO_AVDD_MAIN,
			                                      DCAM_GPIO_AF };
		int level = 0;
		if (mapple_gpio_get(railpin[k], &level) != 0 || (level && (rd(gpio, GPIO_DIR(railpin[k])) &
		    (1u << (railpin[k] % 32))))) {
			say("cam: step 1: rail GPIO%u is driven high or unreadable already: nothing done\n", railpin[k]);
			return o;
		}
	}
	for (k = 0; k < sizeof(dcam_func1_pins) / sizeof(dcam_func1_pins[0]); k++) {
		modes[k] = pin_mode(dcam_func1_pins[k]);
	}
	c2 = rd(top, CLK_CFG_2);
	/* the sensor's bus pins as SCL/SDA (function 1) */
	for (k = 4; k < sizeof(dcam_func1_pins) / sizeof(dcam_func1_pins[0]); k++) {
		set_mode(dcam_func1_pins[k], 1);
	}
	/* its MCLK source: 24 MHz, gated until the sequence's MCLK step; the pin a GPIO driven low until then */
	wr(top, CLK_CFG_2 + CLK_CLR, 7u << sh);
	wr(top, CLK_CFG_2 + CLK_SET, (CAMTG_24MHZ << sh) | (0x80u << sh));
	wr(top, CLK_CFG_UPDATE, 1u << (8 + si->mclk));
	(void)gpio_out(si->mclk_gpio, 0);
	say("cam: step 1: %s (%s): CLK_CFG_2 %#x -> %#x, bus I2C%u 0x%02x\n", si->name, si->role, c2,
	    rd(top, CLK_CFG_2), si->bus, si->addr);

	t0 = mach_absolute_time();
	for (k = 0; si->up[k].op != DCAM_END && ok; k++, done++) {
		const struct dcam_step *q = &si->up[k];
		if (ms_since(t0) > UP_MS) {
			say("cam: step 1: power-up past %u ms\n", UP_MS);
			ok = false;
			break;
		}
		switch (q->op) {
		case DCAM_RAIL:
			n = dcam_rail(users, s, q->gpio, true, g, lv);
			for (int i = 0; i < n && ok; i++) {
				ok = gpio_out(g[i], lv[i]);
			}
			break;
		case DCAM_RST:
			ok = gpio_out(si->rst_gpio, q->level);
			break;
		case DCAM_MCLK:
			wr(top, CLK_CFG_2 + CLK_CLR, 0x80u << sh);
			wr(top, CLK_CFG_UPDATE, 1u << (8 + si->mclk));
			set_mode(si->mclk_gpio, 1);
			ok = pin_mode(si->mclk_gpio) == 1 && !(rd(top, CLK_CFG_2) & (0x80u << sh));
			break;
		}
		if (!ok) {
			say("cam: step 1: step %u (op %u GPIO%u) does not read back as written\n", k, q->op, q->gpio);
		}
		delay_for_interval(q->ms, NSEC_PER_MSEC);
	}
	if (ok) {
		delay_for_interval(2, NSEC_PER_MSEC);
		o += id_line(si, "2 ms after power-up", out + (o < len ? o : len), o < len ? len - o : 0);
		delay_for_interval(10, NSEC_PER_MSEC);
		o += id_line(si, "12 ms after power-up", out + (o < len ? o : len), o < len ? len - o : 0);
	}

	/* off: the steps that ran, in reverse, without delays (as stock); then MCLK gated and the pins as before */
	while (done-- > 0) {
		const struct dcam_step *q = &si->up[done];
		switch (q->op) {
		case DCAM_RAIL:
			n = dcam_rail(users, s, q->gpio, false, g, lv);
			for (int i = 0; i < n; i++) {
				(void)gpio_out(g[i], lv[i]);
			}
			break;
		case DCAM_RST:
			(void)gpio_out(si->rst_gpio, 0);
			break;
		case DCAM_MCLK:
			(void)gpio_out(si->mclk_gpio, 0);
			break;
		}
	}
	wr(top, CLK_CFG_2 + CLK_CLR, 0xffu << sh);
	wr(top, CLK_CFG_2 + CLK_SET, c2 & (0xffu << sh));
	wr(top, CLK_CFG_UPDATE, 1u << (8 + si->mclk));
	for (k = 0; k < sizeof(dcam_func1_pins) / sizeof(dcam_func1_pins[0]); k++) {
		if (dcam_func1_pins[k] != si->mclk_gpio) {
			set_mode(dcam_func1_pins[k], modes[k]);
		}
	}
	say("cam: step 1: off after %llu ms; CLK_CFG_2 %#x (was %#x)\n", ms_since(t0), rd(top, CLK_CFG_2), c2);
	return o;
}

/* the flash chip's bus pins (GPIO137/138) as SCL0/SDA0: bsd/dev/mtk_torch.c, before its first transfer */
void
devonn_cam_pins_i2c0(void)
{
	map();
	set_mode(137, 1);
	set_mode(138, 1);
	printf("torch: I2C0 pins: GPIO137 mode %u, GPIO138 mode %u\n", pin_mode(137), pin_mode(138));
}

void
devonn_cam_link(const char *args, char *out, size_t outLen)
{
	bool pwr;
	unsigned s = DCAM_N;

	while (*args == ' ') {
		args++;
	}
	pwr = strncmp(args, "power", 5) == 0;
	if (pwr) {
		args += 5;
		while (*args == ' ') {
			args++;
		}
		for (s = 0; s < DCAM_N && strcmp(args, dcam_sensors[s].role) != 0; s++) {
		}
		if (s == DCAM_N) {
			snprintf(out, outLen, "cam: power main|front|macro|depth\n");
			return;
		}
	}
	if (steps < (pwr ? 2u : 1u)) {
		snprintf(out, outLen, "cam: mp_cam_steps=%u: nothing %s\n", steps, pwr ? "powered" : "read");
		return;
	}
	lck_mtx_lock(&dcam_lock);
	if (pwr) {
		power(s, out, outLen);
	} else {
		status(out, outLen);
	}
	lck_mtx_unlock(&dcam_lock);
}

static void
boot_status(__unused void *arg, __unused wait_result_t w)
{
	int level;

	for (int i = 0; i < 40 && mapple_gpio_get(DCAM_GPIO_DOVDD, &level) != 0; i++) {
		delay_for_interval(250, NSEC_PER_MSEC);
	}
	lck_mtx_lock(&dcam_lock);
	status(boot_line, sizeof(boot_line));
	printf("%s", boot_line);
	lck_mtx_unlock(&dcam_lock);
	thread_terminate(current_thread());
}

void
devonn_cam_start(uint32_t s)
{
	thread_t t;

	steps = s > 2 ? 2 : s;
	printf("cam: devonn, mp_cam_steps=%u%s\n", s, s > 2 ? " (only steps 0 and 1 are there)" : "");
	if (steps >= 1 && kernel_thread_start(boot_status, NULL, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
	}
}
#endif /* ARM64_BOARD_CONFIG_MT6781 */
