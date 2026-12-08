/*
 * The devonn's battery as iOS sees it (iokit/Kernel/arm/MiOSPowerSource.cpp), read from the MT6375 charger on I2C5
 * (stock DT i2c@11b20000 mt6375@34). Read only, apart from the ADC's one-shot request: charging stays as LK and the
 * charger's defaults run it.
 *
 * Facts from MediaTek's MT6375 drivers (Motorola's MT6855 kernel, android12-5.10: drivers/mfd/mt6375.c,
 * drivers/iio/adc/mt6375-adc.c, drivers/power/supply/mt6375-charger.c) and the stock DT; written from scratch.
 * Registers are 16 bit, the high byte the bank: 0x1xx is the PMU at I2C address 0x34 (0x0xx TCPC 0x4E, 0x2xx BM
 * 0x1A, 0x3xx HK1 0x4A, 0x4xx HK2 0x64), the low byte the register there.
 *   0x100 DEV_INFO [7:4] vendor 0x7
 *   0x120 CHG_TOP1 bit 0 CHG_EN
 *   0x134 CHG_STAT [3:0] 0 sleep, 1 VBUS ready, 2 trickle, 3 pre, 4 fast, 5 EOC, 6 background, 7 done, 8 fault, 15 OTG
 *   0x1A4 ADC_CFG1 bit 7 ADCEN
 *   0x1A6 ADC_CFG3 [7:4] one-shot channel, clear when done (~2.2 ms)
 *   0x1AA + (ch - 1) * 2: channel ch's result, big endian; VBAT ch 4 (1.25 mV), IBAT ch 6 (2.5 mA, charge current)
 *   0x1E0 CHG_STAT0 bit 0 PWR_RDY (VBUS present)
 *
 * No fuel-gauge algorithm (Android's runs in fuelgauged, GM3.0): the percentage is the 25 C open-circuit voltage
 * curve of the stock DT (battery0_profile_t1, 100 points of 1 %), from VBAT less IBAT x 150 mOhm while charging,
 * then held monotonic (no rise on battery, no fall while charging, at most 1 % a reading). Under load on battery it
 * reads a few percent low.
 *
 * Charging (mios, 7 Dec 2026): LK leaves the input limit (AICR 0x122) and charge current (ICHG 0x126) at 500 mA, which
 * a screen-on phone uses up by itself: on a Mac's USB-C port for hours the battery stayed at 3.5 V. Android's charger
 * service raises them from what the source advertises; here, on every poll with VBUS present, the TCPC's CC status
 * (TCPCI 0x1D on the Type-C bank, I2C 0x4E) picks the input limit: Rp default 500 mA, Rp 1.5 A 1500 mA, Rp 3.0 A
 * 2000 mA, and the charge current 1500 mA (about 0.3 C) when the limit is above 500 mA. Encodings from mt6375-charger.c:
 * AICR = 100 mA + (field - 2) x 25 mA (bits 6:0), CC = 300 mA + (field - 6) x 50 mA (bits 5:0); the charger's watchdog
 * is off (0x12A), so the values hold. Boot-arg mi_bat_chg=0 leaves LK's values.
 *
 * Temperature (8 Dec 2026, mios/research/mt6855-thermal.md 4): with the battery's NTC read (bsd/dev/mt6855_thermal.c,
 * mi_therm55=1) it is reported to iOS and limits charging as Motorola's JEITA/mmi zones do: off below 0 C and from
 * 50 C (on again inside 6..47 C), 1000 mA under 10 C, 500 mA from 45 C; and the board's ap_ntc as stock's charger
 * cooling: 1000 mA from 44 C, 500 mA from 47 C. Without a reading: as before (no limit, no temperature).
 *
 * Boot-arg mi_bat=1 turns it on (and the I2C5 node, device/motorola/devonn/adt.py); 0, the default, leaves the
 * static 100 %.
 */
#if defined(ARM64_BOARD_CONFIG_MT6781)
#include <stdbool.h>
#include <stdint.h>
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/param.h>
#include <sys/systm.h>

extern int mios_i2c_xfer_bus(uint32_t bus, uint8_t addr, const uint8_t *wbuf, uint32_t wlen, uint8_t *rbuf, uint32_t rlen);
extern int mt6855_therm_battery_decic(int32_t *out);                    /* bsd/dev/mt6855_thermal.c */
extern int mt6855_therm_ap_ntc_decic(int32_t *out);

bool devonn_battery_init(void);
bool devonn_battery_read(int32_t *percent_hundredths, int32_t *mv, int32_t *ma, bool *external, bool *current,
    int *status, int32_t *temp_decic, bool *temp);

#define BUS             5
#define PMU             0x34
#define DEV_INFO        0x00
#define CHG_TOP1        0x20
#define CHG_STAT        0x34
#define ADC_CFG1        0xa4
#define ADC_CFG3        0xa6
#define ADC_CH1RPT      0xaa
#define CHG_STAT0       0xe0
#define CH_VBAT         4
#define CH_IBAT         6
#define R_CHARGE_MOHM   150
#define TCPC            0x4e
#define TCPC_CC_STATUS  0x1d
#define CHG_AICR        0x22
#define CHG_ICHG        0x26

/* stock DT battery0_profile_t1 (25 C): OCV in mV at 0, 1, .. 99 % depth of discharge */
static const uint16_t ocv[100] = {
	4322, 4305, 4293, 4281, 4270, 4258, 4246, 4234, 4223, 4211, 4200, 4189, 4178, 4168, 4156, 4146, 4135, 4125,
	4114, 4104, 4093, 4083, 4074, 4067, 4060, 4048, 4035, 4021, 4010, 4001, 3994, 3988, 3982, 3976, 3968, 3961,
	3953, 3945, 3935, 3922, 3908, 3896, 3887, 3878, 3870, 3864, 3858, 3853, 3847, 3843, 3838, 3833, 3829, 3825,
	3821, 3816, 3813, 3810, 3807, 3802, 3799, 3797, 3795, 3793, 3790, 3788, 3785, 3783, 3780, 3775, 3771, 3768,
	3765, 3761, 3756, 3752, 3749, 3745, 3743, 3739, 3734, 3728, 3722, 3717, 3711, 3703, 3696, 3693, 3692, 3691,
	3690, 3687, 3682, 3662, 3622, 3569, 3495, 3386, 3167, 2803,
};

static uint32_t enabled;
static int32_t soc = -1;                /* hundredths of a percent, -1 before the first reading */
static int last_stat = -1, last_pct = -1;
static bool last_ext;

static bool
rd(uint8_t reg, uint8_t *v, uint32_t n)
{
	return mios_i2c_xfer_bus(BUS, PMU, &reg, 1, v, n) == 0;
}

static bool
wr(uint8_t reg, uint8_t v)
{
	uint8_t b[2] = { reg, v };

	return mios_i2c_xfer_bus(BUS, PMU, b, 2, NULL, 0) == 0;
}

static uint32_t chg_policy = 1;
static int last_rp = -1;
static bool temp_stop;                  /* charging off for the battery's temperature (hysteresis) */
static int32_t last_cap = -1;

/* the charge current cap (mA) for the temperatures, 0 = no charging; -1 when nothing is known */
static int32_t
temp_cap(int32_t *bt_out, bool *have_bt)
{
	int32_t bt = 0, ap = 0, cap = -1;
	*have_bt = mt6855_therm_battery_decic(&bt) == 0;
	*bt_out = bt;
	if (*have_bt) {
		if (temp_stop ? (bt < 60 || bt > 470) : (bt < 0 || bt >= 500)) {
			temp_stop = true;
			return 0;
		}
		temp_stop = false;
		cap = bt < 100 ? 1000 : bt >= 450 ? 500 : 1500;
	}
	if (mt6855_therm_ap_ntc_decic(&ap) == 0) {
		int32_t c = ap >= 470 ? 500 : ap >= 440 ? 1000 : 1500;
		cap = cap < 0 ? c : MIN(cap, c);
	}
	return cap;
}

/* the input limit from the Type-C source's advertisement (see the top); called with VBUS present */
static void
charge_policy(void)
{
	uint8_t reg = TCPC_CC_STATUS, cc = 0, aicr = 0, ichg = 0;
	if (!chg_policy || mios_i2c_xfer_bus(BUS, TCPC, &reg, 1, &cc, 1) != 0) {
		return;
	}
	/* sink: CC1 state bits 1:0, CC2 bits 3:2 (1 Rp default, 2 Rp 1.5 A, 3 Rp 3.0 A) */
	int rp = MAX(cc & 3, (cc >> 2) & 3);
	uint32_t ma = rp == 3 ? 2000 : rp == 2 ? 1500 : 500;
	int32_t bt, cc_ma = ma > 500 ? 1500 : 500;
	bool have_bt;
	int32_t cap = temp_cap(&bt, &have_bt);
	uint8_t top1 = 0;
	if (cap >= 0 && rd(CHG_TOP1, &top1, 1)) {
		bool en = cap > 0;
		if ((top1 & 1) != en) {
			(void)wr(CHG_TOP1, (uint8_t)((top1 & ~1u) | en));
			printf("battery: charging %s (battery %d.%d C)\n", en ? "on again" : "OFF for the temperature", bt / 10,
			    (bt < 0 ? -bt : bt) % 10);
		}
		if (cap > 0) {
			cc_ma = MIN(cc_ma, cap);
		}
		if (cap != last_cap) {
			printf("battery: temperature cap %d mA (battery %s%d.%d C)\n", cap, have_bt ? "" : "unknown, ", bt / 10,
			    (bt < 0 ? -bt : bt) % 10);
			last_cap = cap;
		}
	}
	uint8_t want_aicr = (uint8_t)((ma - 100) / 25 + 2), want_cc = (uint8_t)((cc_ma - 300) / 50 + 6);
	if (!rd(CHG_AICR, &aicr, 1) || !rd(CHG_ICHG, &ichg, 1)) {
		return;
	}
	if ((aicr & 0x7f) != want_aicr) {
		(void)wr(CHG_AICR, (uint8_t)((aicr & 0x80) | want_aicr));
	}
	if ((ichg & 0x3f) != want_cc) {
		(void)wr(CHG_ICHG, (uint8_t)((ichg & 0xc0) | want_cc));
	}
	if (rp != last_rp) {
		printf("battery: Type-C source Rp %s (CC 0x%02x): input limit %u mA, charge current %d mA\n",
		    rp == 3 ? "3.0 A" : rp == 2 ? "1.5 A" : "default", cc, ma, cc_ma);
		last_rp = rp;
	}
}

/* one ADC conversion, the raw 16-bit result */
static bool
adc(uint8_t ch, uint32_t *raw)
{
	uint8_t v = 0, b[2];

	if (!wr(ADC_CFG3, (uint8_t)(ch << 4))) {
		return false;
	}
	for (int i = 0; i < 10; i++) {
		delay_for_interval(i == 0 ? 3 : 1, NSEC_PER_MSEC);
		if (!rd(ADC_CFG3, &v, 1)) {
			return false;
		}
		if ((v & 0xf0) == 0) {
			break;
		}
	}
	if ((v & 0xf0) != 0 || !rd((uint8_t)(ADC_CH1RPT + (ch - 1) * 2), b, 2)) {
		return false;
	}
	*raw = ((uint32_t)b[0] << 8) | b[1];
	return true;
}

/* percent x 100 from an open-circuit voltage, linear between the curve's points */
static int32_t
ocv_soc(int32_t mv)
{
	if (mv >= ocv[0]) {
		return 10000;
	}
	for (int i = 1; i < 100; i++) {
		if (mv >= ocv[i]) {
			int32_t span = ocv[i - 1] - ocv[i];
			int32_t dod = (i - 1) * 100 + (span > 0 ? (ocv[i - 1] - mv) * 100 / span : 0);
			return MAX(0, 10000 - dod * 100 / 99);
		}
	}
	return 0;
}

bool
devonn_battery_init(void)
{
	(void)PE_parse_boot_argn("mi_bat", &enabled, sizeof(enabled));
	(void)PE_parse_boot_argn("mi_bat_chg", &chg_policy, sizeof(chg_policy));
	printf("battery: mi_bat=%u%s\n", enabled, enabled ? ", MT6375 on I2C5" : "");
	return enabled != 0;
}

bool
devonn_battery_read(int32_t *percent_hundredths, int32_t *mv, int32_t *ma, bool *external, bool *current,
    int *status, int32_t *temp_decic, bool *temp)
{
	static bool checked;
	uint8_t v, top1, stat, stat0;
	uint32_t vraw, iraw = 0;

	if (!enabled) {
		return false;
	}
	if (!checked) {
		if (!rd(DEV_INFO, &v, 1)) {
			return false;           /* I2C5 not up yet: the static source meanwhile, again at the next poll */
		}
		checked = true;
		if ((v & 0xf0) != 0x70) {
			printf("battery: MT6375 not found (DEV_INFO 0x%02x): off\n", v);
			enabled = 0;
			return false;
		}
		uint8_t cfg1 = 0;
		(void)rd(ADC_CFG1, &cfg1, 1);
		printf("battery: MT6375 rev %u, ADC_CFG1 0x%02x\n", v & 0x0f, cfg1);
		if (!(cfg1 & 0x80)) {
			(void)wr(ADC_CFG1, cfg1 | 0x80);     /* ADCEN, as the stock ADC driver's reset leaves it */
		}
	}
	if (!rd(CHG_TOP1, &top1, 1) || !rd(CHG_STAT, &stat, 1) || !rd(CHG_STAT0, &stat0, 1) || !adc(CH_VBAT, &vraw)) {
		printf("battery: MT6375 read failed\n");
		return false;
	}
	bool ext = stat0 & 1, en = top1 & 1;
	if (ext) {
		charge_policy();
	} else {
		last_rp = -1;
	}
	int st = stat & 0x0f;
	bool charging = ext && en && st >= 2 && st <= 6;
	bool done = ext && st == 7;
	if (charging) {
		(void)adc(CH_IBAT, &iraw);
	}
	int32_t vbat = (int32_t)(vraw * 1250 / 1000), ibat = charging ? (int32_t)(iraw * 2500 / 1000) : 0;
	int32_t est = ocv_soc(vbat - (charging ? ibat * R_CHARGE_MOHM / 1000 : 0));
	if (done) {
		est = 10000;
	}
	if (soc < 0) {
		soc = est;
	} else if (charging || done) {
		soc = MIN(MAX(soc, est), soc + 100);         /* no fall while charging, at most 1 % a reading */
	} else if (!ext) {
		soc = MAX(MIN(soc, est), soc - 100);         /* no rise on battery */
	}                                               /* on VBUS, not charging: held */
	int pct = (soc + 50) / 100;
	if (st != last_stat || ext != last_ext || pct != last_pct) {
		printf("battery: %d%% (OCV estimate %d.%02d%%), VBAT %d mV, IBAT %d mA, VBUS %s, CHG_EN %d, state %d%s\n",
		    pct, est / 100, est % 100, vbat, ibat, ext ? "yes" : "no", en, st,
		    charging ? " charging" : done ? " done" : "");
		last_stat = st;
		last_ext = ext;
		last_pct = pct;
	}
	*percent_hundredths = soc;
	*mv = vbat;
	*ma = ibat;
	*external = ext;
	*current = charging;
	*status = charging ? 1 : done ? 4 : 3;          /* as Linux numbers it: 1 charging, 3 not charging, 4 full */
	int32_t t;
	if (mt6855_therm_battery_decic(&t) == 0) {
		*temp_decic = t;
		*temp = true;
	} else {
		*temp_decic = 250;
		*temp = false;
	}
	return true;
}
#endif /* ARM64_BOARD_CONFIG_MT6781 */
