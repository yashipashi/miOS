/* host test of bsd/dev/mt6855_thermal.h: cc -Wall -Wextra tools/mt6855_thermal_test.c && ./a.out */
#include <stdio.h>
#include "../bsd/dev/mt6855_thermal.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int
main(void)
{
	int32_t mc = 0, d = 0;

	/* LVTS: golden 60 (30 C), raw 15729 is about 40 C; invalid without bit 16 or with raw 0 */
	CHECK(lvts_mc(0x10000u | 15729, 60, &mc) && mc > 39900 && mc < 40100);
	CHECK(!lvts_mc(15729, 60, &mc));
	CHECK(!lvts_mc(0x10000u, 60, &mc));
	CHECK(lvts_mc(0x10000u | 15729, 0, &mc) && mc > 39900 && mc < 40100);  /* empty efuse: golden 60 */
	/* hotter = smaller raw */
	int32_t a, b;
	CHECK(lvts_mc(0x10000u | 15000, 60, &a) && lvts_mc(0x10000u | 16000, 60, &b) && a > b);
	/* battery: 25 C is 10 kOhm, 1840 * 10 / 34 = 541 mV of 1840 */
	CHECK(batt_decic(541, 1840, &d) && d >= 245 && d <= 255);
	CHECK(batt_decic(541, 0, &d) && d >= 245 && d <= 255);                  /* VBIF unread: 1840 */
	CHECK(!batt_decic(0, 1840, &d) && !batt_decic(1840, 1840, &d));
	CHECK(batt_decic(300, 1840, &d) && d > 400);                            /* lower voltage = hotter */
	CHECK(batt_decic(1700, 1840, &d) && d == -400);                         /* clamped at -40 C */
	/* 803 counts is 541 mV */
	CHECK(mt6375_adc_mv(803) == 541);
	/* board NTC: v for 100 kOhm behind 100 kOhm is half of 184000: data 16384 -> 25 C */
	CHECK(tia_decic(0x8000u | 16384, &d) && d >= 245 && d <= 255);
	CHECK(!tia_decic(16384, &d));                                           /* not valid */
	CHECK(tia_decic(0x8000u | 0x10000u | 16384, &d) && d > 400);            /* 30k pull-up: 30 kOhm = hot */
	CHECK(!tia_decic(0x8000u | 0x30000u | 16384, &d));                      /* pull-up 3: unknown */
	printf("%s\n", fails ? "mt6855_thermal: FAILED" : "mt6855_thermal: all passed");
	return fails != 0;
}
