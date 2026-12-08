/*
 * MT6855 temperatures as pure arithmetic (bsd/dev/mt6855_thermal.c; host test tools/mt6855_thermal_test.c).
 * Facts and sources: mios/research/mt6855-thermal.md (Motorola's soc_temp_lvts.c, mtk_battery.c, board_temp.c and the
 * stock device tree). No kernel headers.
 */
#ifndef _MT6855_THERMAL_H_
#define _MT6855_THERMAL_H_

#include <stdbool.h>
#include <stdint.h>

/* LVTS: 6 controllers, MCU domain 0x10316000 (big, little 1-4, little 5-8), AP domain 0x10315000 (GPU, SoC, modem) */
#define LVTS_MCU                0x10316000u
#define LVTS_AP                 0x10315000u
#define LVTS_CTRLS              6
#define LVTS_MONCTL0            0x000u
#define LVTS_MONINT             0x00cu
#define LVTS_ID                 0x04cu
#define LVTS_EDATA(i)           (0x054u + 4u * (i))
#define LVTS_MSR(i)             (0x090u + 4u * (i))     /* [15:0] raw, bit 16 valid */
#define LVTS_PROTCTL            0x0c0u
#define LVTS_PROTTC             0x0ccu
#define LVTS_SPARE0             0x0f0u                  /* [11:0] 0x555: LK set LVTS up */
#define LVTS_LK_MAGIC           0x555u
#define LVTS_COEFF_A            (-250460)
#define INFRA_CG_STA            0x10001090u             /* bit 10 set: the LVTS clock is gated */
#define INFRA_CG_THERM          (1u << 10)
#define EFUSE_LVTS              0x11c101d0u             /* word 0 [31:24]: golden, in 0.5 C */
#define THERM_SRAM              0x00114000u             /* firmware: +0 CPU n (s32 mC), +0x100 TTJ, +0x180 GPU */
#define TIA_NTC(n)              (0x1c8050d4u + 4u * (n))/* ap_ntc, ltepa, nrpa */

struct lvts_ctrl {
	uint32_t base;
	uint8_t sensors;
	const char *name;
};

static const struct lvts_ctrl lvts_ctrls[LVTS_CTRLS] = {
	{ LVTS_MCU + 0x000, 4, "cpu-big" }, { LVTS_MCU + 0x100, 4, "cpu-little1" }, { LVTS_MCU + 0x200, 4, "cpu-little2" },
	{ LVTS_AP + 0x000, 2, "gpu" }, { LVTS_AP + 0x100, 4, "soc" }, { LVTS_AP + 0x200, 3, "modem" },
};

/* an MSR word to milli-Celsius; false when not valid (bit 16 clear or raw 0) */
static inline bool
lvts_mc(uint32_t msr, uint32_t golden, int32_t *mc)
{
	uint32_t raw = msr & 0xffffu;

	if (!(msr & 0x10000u) || raw == 0) {
		return false;
	}
	if (golden == 0) {
		golden = 60;            /* stock's fallback for an empty efuse */
	}
	*mc = (int32_t)(((int64_t)LVTS_COEFF_A * raw) >> 14) + (int32_t)golden * 500 - LVTS_COEFF_A;
	return true;
}

struct ntc_point {
	int16_t c;
	int32_t ohm;
};

/* linear interpolation in a falling R(T) table; result in deci-Celsius, clamped to the table */
static inline int32_t
ntc_decic(const struct ntc_point *t, unsigned n, int64_t ohm)
{
	if (ohm >= t[0].ohm) {
		return t[0].c * 10;
	}
	for (unsigned i = 1; i < n; i++) {
		if (ohm >= t[i].ohm) {
			int64_t span = t[i - 1].ohm - t[i].ohm;
			return (int32_t)(t[i].c * 10 - (ohm - t[i].ohm) * (t[i].c - t[i - 1].c) * 10 / span);
		}
	}
	return t[n - 1].c * 10;
}

/* the battery's 10 kOhm NTC (Motorola's generic fg_temp_table), behind 24 kOhm to VBIF (MT6375 BATON) */
static const struct ntc_point batt_ntc[] = {
	{ -40, 195652 }, { -35, 148171 }, { -30, 113347 }, { -25, 87559 }, { -20, 68237 }, { -15, 53650 }, { -10, 42506 },
	{ -5, 33892 }, { 0, 27219 }, { 5, 22021 }, { 10, 17926 }, { 15, 14674 }, { 20, 12081 }, { 25, 10000 }, { 30, 8315 },
	{ 35, 6948 }, { 40, 5834 }, { 45, 4917 }, { 50, 4161 }, { 55, 3535 }, { 60, 3014 }, { 65, 2588 }, { 70, 2227 },
};
#define BATT_PULLUP_OHM         24000
#define BATT_VBIF_MV_DEFAULT    1840

/* MT6375 auxadc counts (12 bits) to mV */
static inline int32_t
mt6375_adc_mv(uint32_t raw)
{
	return (int32_t)((raw & 0xfffu) * 2760u / 4096u);
}

/* battery temperature from BATON and VBIF (mV); false when out of range (no battery, open, shorted) */
static inline bool
batt_decic(int32_t baton_mv, int32_t vbif_mv, int32_t *decic)
{
	if (vbif_mv <= 0) {
		vbif_mv = BATT_VBIF_MV_DEFAULT;
	}
	if (baton_mv <= 0 || baton_mv >= vbif_mv) {
		return false;
	}
	int64_t ohm = (int64_t)BATT_PULLUP_OHM * baton_mv / (vbif_mv - baton_mv);
	*decic = ntc_decic(batt_ntc, sizeof(batt_ntc) / sizeof(batt_ntc[0]), ohm);
	return true;
}

/* the board's 100 kOhm NTCs (stock DT thermal-ntc1 table, every 5 C) */
static const struct ntc_point board_ntc[] = {
	{ -40, 4397119 }, { -35, 3088599 }, { -30, 2197225 }, { -25, 1581881 }, { -20, 1151037 }, { -15, 846579 },
	{ -10, 628988 }, { -5, 471632 }, { 0, 357012 }, { 5, 272500 }, { 10, 209710 }, { 15, 162651 }, { 20, 127080 },
	{ 25, 100000 }, { 30, 79222 }, { 35, 63167 }, { 40, 50677 }, { 45, 40904 }, { 50, 33195 }, { 55, 27091 },
	{ 60, 22224 }, { 65, 18322 }, { 70, 15184 }, { 75, 12635 }, { 80, 10565 }, { 85, 8872 }, { 90, 7481 },
	{ 95, 6337 }, { 100, 5384 }, { 105, 4594 }, { 110, 3934 }, { 115, 3380 }, { 120, 2916 }, { 125, 2522 },
};

/* a TIA word (bit 15 valid, [17:16] pull-up 100k/30k/400k, [14:0] data) to deci-Celsius; false when not valid */
static inline bool
tia_decic(uint32_t w, int32_t *decic)
{
	static const int64_t pullup[4] = { 100000, 30000, 400000, 0 };
	int64_t rpu = pullup[(w >> 16) & 3], v = (int64_t)(w & 0x7fffu) * 184000 >> 15;

	if (!(w & 0x8000u) || rpu == 0 || v <= 0 || v >= 184000) {
		return false;
	}
	*decic = ntc_decic(board_ntc, sizeof(board_ntc) / sizeof(board_ntc[0]), v * rpu / (184000 - v));
	return true;
}

#endif /* _MT6855_THERMAL_H_ */
