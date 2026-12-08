/*
 * MT6855 (devonn) temperatures, behind the boot-arg mi_therm55 (default 0, nothing). Facts: mios/research/mt6855-thermal.md;
 * arithmetic: mt6855_thermal.h. No throttling yet.
 *
 * 1  read only, at boot and on the USB link's "therm": the infra clock gate of LVTS first, and LVTS only while ungated
 *    (each controller's LK magic, ID, MONCTL0, MSR0-3, PROTCTL/PROTTC/MONINT: is the hardware reset armed?), the efuse
 *    golden value, the firmware's temperatures in therm_sram (0x114000), the board NTCs (TIA 0x1c8050d4..dc), and the
 *    battery NTC: one conversion request each for BATON and VREF on the MT6375 auxadc (I2C5 0x64, register 0x38), the
 *    only writes. Each section is logged before the next is read, so a bus hang names its block. A thread then
 *    reads the battery and the hottest valid LVTS sensor every 5 s for mios_battery_temp_decic (the torch) and
 *    mt6855_therm_soc_max_mc.
 *    GPU ceiling (same thread, from the GPU's own LVTS sensors, the "gpu" controller): >= 85 C the middle OPP, >= 95 C
 *    the slowest, below 80 C lifted (GPUFREQ CMD_SET_LIMIT, limiter THERMAL_AP); only on a change.
 */
#if defined(ARM64_BOARD_CONFIG_MT6781)
#include <stdbool.h>
#include <stdint.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include "mt6855_thermal.h"

extern kern_return_t thread_terminate(thread_t thread);
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern int mios_i2c_xfer_bus(uint32_t bus, uint8_t addr, const uint8_t *wbuf, uint32_t wlen, uint8_t *rbuf, uint32_t rlen);
void mt6855_therm_start(void);                                                  /* iokit/Kernel/arm/MTKSpmi.cpp */
void mt6855_therm_link(const char *args, char *out, size_t outLen);             /* bsd/dev/usb_link.c */
int mt6855_therm_battery_decic(int32_t *out);                                   /* bsd/dev/mt6358_gauge.c */
int mt6855_therm_soc_max_mc(int32_t *out);
int mt6855_therm_ap_ntc_decic(int32_t *out);                                    /* bsd/dev/devonn_battery.c */
extern int pvrgpu_thermal_ceiling(int level);                                   /* iokit/Kernel/arm/PVRGPUEB.inc */

#define HK2_BUS         5
#define HK2_ADDR        0x64            /* MT6375 auxadc (HK2) */
#define AUX_RQST0       0x38
#define AUX_BATON       0x08            /* request bit; result at 0x08/0x09, ready = 0x09 bit 7 */
#define AUX_VREF        0x10            /* request bit; result at 0x0a/0x0b */

static LCK_GRP_DECLARE(therm_grp, "mt6855_therm");
static LCK_MTX_DECLARE(therm_lock, &therm_grp);
static uint32_t steps;
static vm_offset_t infra, lvts[2], efuse, tsram, tia;
static int32_t batt_cached = INT32_MIN, soc_max_mc = INT32_MIN, ap_ntc_cached = INT32_MIN;
static char line[1024];

static uint32_t
rd(vm_offset_t b, uint32_t off)
{
	return *(volatile uint32_t *)(b + off);
}

static void
map(void)
{
	if (infra == 0) {
		infra = ml_io_map(INFRA_CG_STA & ~0xfffu, 0x1000);
		lvts[0] = ml_io_map(LVTS_MCU, 0x1000);
		lvts[1] = ml_io_map(LVTS_AP, 0x1000);
		efuse = ml_io_map(EFUSE_LVTS & ~0xfffu, 0x1000);
		tsram = ml_io_map(THERM_SRAM, 0x1000);
		tia = ml_io_map(TIA_NTC(0) & ~0xfffu, 0x1000);
	}
}

static vm_offset_t
ctrl_va(unsigned c)
{
	uint32_t pa = lvts_ctrls[c].base;
	return lvts[pa >= LVTS_MCU ? 0 : 1] + (pa & 0xfffu);
}

#define say(...) do { if (o < len) o += (size_t)snprintf(out + o, len - o, __VA_ARGS__); } while (0)

static bool
lvts_clocked(void)
{
	return !(rd(infra, INFRA_CG_STA & 0xfffu) & INFRA_CG_THERM);
}

static uint32_t
golden(void)
{
	return rd(efuse, EFUSE_LVTS & 0xfffu) >> 24;
}

/* the hottest valid sensor, or false */
static bool
lvts_max(int32_t *max_mc)
{
	uint32_t g = golden();
	bool any = false;

	if (!lvts_clocked()) {
		return false;
	}
	for (unsigned c = 0; c < LVTS_CTRLS; c++) {
		for (unsigned i = 0; i < lvts_ctrls[c].sensors; i++) {
			int32_t mc;
			if (lvts_mc(rd(ctrl_va(c), LVTS_MSR(i)), g, &mc) && (!any || mc > *max_mc)) {
				*max_mc = mc;
				any = true;
			}
		}
	}
	return any;
}

/* one auxadc conversion: request bit, then poll its high byte's bit 7 (up to ~12 ms); mV or -1 */
static int32_t
aux_mv(uint8_t rq, uint8_t lo)
{
	uint8_t w[2] = { AUX_RQST0, rq }, r = (uint8_t)(lo + 1), v[2] = { 0, 0 };

	if (mios_i2c_xfer_bus(HK2_BUS, HK2_ADDR, w, 2, NULL, 0) != 0) {
		return -1;
	}
	delay_for_interval(1, NSEC_PER_MSEC);
	for (int i = 0; i < 12; i++) {
		if (mios_i2c_xfer_bus(HK2_BUS, HK2_ADDR, &r, 1, &v[1], 1) != 0) {
			return -1;
		}
		if (v[1] & 0x80) {
			r = lo;
			if (mios_i2c_xfer_bus(HK2_BUS, HK2_ADDR, &r, 1, v, 2) != 0) {
				return -1;
			}
			return mt6375_adc_mv((uint32_t)v[1] << 8 | v[0]);
		}
		delay_for_interval(1, NSEC_PER_MSEC);
	}
	return -1;
}

static bool
battery(int32_t *decic, int32_t *baton, int32_t *vref)
{
	*baton = aux_mv(AUX_BATON, 0x08);
	*vref = aux_mv(AUX_VREF, 0x0a);
	return *baton > 0 && batt_decic(*baton, *vref > 1500 && *vref < 2200 ? *vref : 0, decic);
}

/* Step 1's report. Under therm_lock. Each part is also printed as it is read (log = true at boot). */
static size_t
status(char *out, size_t len, bool log)
{
	size_t o = 0, mark;
	uint32_t cg;

	map();
	mark = o;
	cg = rd(infra, INFRA_CG_STA & 0xfffu);
	say("therm: infra CG_STA %#x: LVTS clock %s\n", cg, (cg & INFRA_CG_THERM) ? "GATED (LVTS not read)" : "on");
	if (log) printf("%s", out + mark);
	if (!(cg & INFRA_CG_THERM)) {
		uint32_t g = golden();
		mark = o;
		say("therm: efuse golden %u (%u.%u C)\n", g, g / 2, g % 2 * 5);
		for (unsigned c = 0; c < LVTS_CTRLS; c++) {
			vm_offset_t b = ctrl_va(c);
			uint32_t sp = rd(b, LVTS_SPARE0);
			say("therm: %-11s %#x: %s id %#x monctl0 %#x prot %#x/%#x monint %#x:", lvts_ctrls[c].name, lvts_ctrls[c].base,
			    (sp & 0xfff) == LVTS_LK_MAGIC ? "LK-init" : "NOT LK-init", rd(b, LVTS_ID), rd(b, LVTS_MONCTL0),
			    rd(b, LVTS_PROTCTL), rd(b, LVTS_PROTTC), rd(b, LVTS_MONINT));
			for (unsigned i = 0; i < lvts_ctrls[c].sensors; i++) {
				uint32_t m = rd(b, LVTS_MSR(i));
				int32_t mc;
				if (lvts_mc(m, g, &mc)) {
					say(" %d.%d", mc / 1000, (mc < 0 ? -mc : mc) % 1000 / 100);
				} else {
					say(" (%#x)", m);
				}
			}
			say(" C\n");
		}
		if (log) printf("%s", out + mark);
	}
	mark = o;
	say("therm: firmware sram: cpu0-7");
	for (unsigned i = 0; i < 8; i++) {
		say(" %d", (int32_t)rd(tsram, 4 * i));
	}
	say(" mC, gpu %d mC, ttj cpu/gpu %d/%d mC\n", (int32_t)rd(tsram, 0x180), (int32_t)rd(tsram, 0x100),
	    (int32_t)rd(tsram, 0x104));
	if (log) printf("%s", out + mark);
	mark = o;
	say("therm: board ntc (ap, ltepa, nrpa):");
	for (unsigned n = 0; n < 3; n++) {
		uint32_t w = rd(tia, TIA_NTC(n) & 0xfffu);
		int32_t d;
		if (tia_decic(w, &d)) {
			say(" %d.%d C", d / 10, (d < 0 ? -d : d) % 10);
		} else {
			say(" (%#x)", w);
		}
	}
	say("\n");
	if (log) printf("%s", out + mark);
	mark = o;
	int32_t d = 0, baton, vref;
	if (battery(&d, &baton, &vref)) {
		say("therm: battery %d.%d C (BATON %d mV, VREF %d mV)\n", d / 10, (d < 0 ? -d : d) % 10, baton, vref);
	} else {
		say("therm: battery not read (BATON %d mV, VREF %d mV; I2C5 0x64)\n", baton, vref);
	}
	if (log) printf("%s", out + mark);
	return o;
}

/* the GPU controller's hottest valid sensor, or false */
static bool
gpu_max(int32_t *max_mc)
{
	uint32_t g = golden();
	bool any = false;

	if (!lvts_clocked()) {
		return false;
	}
	for (unsigned i = 0; i < lvts_ctrls[3].sensors; i++) {
		int32_t mc;
		if (lvts_mc(rd(ctrl_va(3), LVTS_MSR(i)), g, &mc) && (!any || mc > *max_mc)) {
			*max_mc = mc;
			any = true;
		}
	}
	return any;
}

static void
gpu_policy(void)
{
	static int level, failures;
	int32_t mc;
	if (failures > 3 || !gpu_max(&mc)) {
		return;
	}
	int want = mc >= 95000 ? 2 : mc >= 85000 ? (level == 2 ? 2 : 1) : mc < 80000 ? 0 : level;
	if (want == 2 && mc < 90000) {
		want = 1;               /* out of the floor below 90 C */
	}
	if (want != level) {
		if (pvrgpu_thermal_ceiling(want) == -1) {
			failures++;
			return;
		}
		printf("therm: GPU %d.%d C: ceiling level %d -> %d\n", mc / 1000, mc % 1000 / 100, level, want);
		level = want;
	}
}

static void
poll_thread(__unused void *arg, __unused wait_result_t w)
{
	for (int i = 0; i < 40 && mios_i2c_xfer_bus(HK2_BUS, HK2_ADDR, NULL, 0, NULL, 0) == -1; i++) {
		delay_for_interval(250, NSEC_PER_MSEC);         /* I2C5's driver registers after this starts */
	}
	lck_mtx_lock(&therm_lock);
	(void)status(line, sizeof(line), true);
	lck_mtx_unlock(&therm_lock);
	for (;;) {
		int32_t d, b, v, mc;
		lck_mtx_lock(&therm_lock);
		batt_cached = battery(&d, &b, &v) ? d : INT32_MIN;
		soc_max_mc = lvts_max(&mc) ? mc : INT32_MIN;
		ap_ntc_cached = tia_decic(rd(tia, TIA_NTC(0) & 0xfffu), &d) ? d : INT32_MIN;
		lck_mtx_unlock(&therm_lock);
		gpu_policy();
		delay_for_interval(5, NSEC_PER_SEC);
	}
}

int
mt6855_therm_battery_decic(int32_t *out)
{
	int32_t v;

	lck_mtx_lock(&therm_lock);
	v = batt_cached;
	lck_mtx_unlock(&therm_lock);
	if (v == INT32_MIN) {
		return -1;
	}
	*out = v;
	return 0;
}

int
mt6855_therm_ap_ntc_decic(int32_t *out)
{
	int32_t v;

	lck_mtx_lock(&therm_lock);
	v = ap_ntc_cached;
	lck_mtx_unlock(&therm_lock);
	if (v == INT32_MIN) {
		return -1;
	}
	*out = v;
	return 0;
}

int
mt6855_therm_soc_max_mc(int32_t *out)
{
	int32_t v;

	lck_mtx_lock(&therm_lock);
	v = soc_max_mc;
	lck_mtx_unlock(&therm_lock);
	if (v == INT32_MIN) {
		return -1;
	}
	*out = v;
	return 0;
}

void
mt6855_therm_link(__unused const char *args, char *out, size_t outLen)
{
	if (steps < 1) {
		snprintf(out, outLen, "therm: mi_therm55=0: nothing read\n");
		return;
	}
	lck_mtx_lock(&therm_lock);
	(void)status(out, outLen, false);
	lck_mtx_unlock(&therm_lock);
}

void
mt6855_therm_start(void)
{
	thread_t t;

	(void)PE_parse_boot_argn("mi_therm55", &steps, sizeof(steps));
	printf("therm: MT6855, mi_therm55=%u\n", steps);
	if (steps >= 1 && kernel_thread_start(poll_thread, NULL, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
	}
}
#endif /* ARM64_BOARD_CONFIG_MT6781 */
