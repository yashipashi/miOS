/* host test of bsd/dev/devonn_cam.h: cc -Wall -Wextra tools/devonn_cam_test.c && ./a.out */
#include <stdio.h>
#include "../bsd/dev/devonn_cam.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int
main(void)
{
	uint8_t users[DCAM_RAILS] = { 0 }, lv[2];
	uint16_t g[2], r16;
	uint8_t r[2];

	/* the main sensor's DVDD switches the 1.1 V input on first, and off after it */
	CHECK(dcam_rail(users, DCAM_MAIN, DCAM_GPIO_DVDD_MAIN, true, g, lv) == 2 && g[0] == 9 && g[1] == 194 && lv[0] && lv[1]);
	/* the front sensor's DVDD finds the input on */
	CHECK(dcam_rail(users, DCAM_FRONT, DCAM_GPIO_DVDD_FRONT, true, g, lv) == 1 && g[0] == 198);
	CHECK(dcam_rail(users, DCAM_MAIN, DCAM_GPIO_DVDD_MAIN, false, g, lv) == 1 && g[0] == 194 && !lv[0]);
	CHECK(dcam_rail(users, DCAM_FRONT, DCAM_GPIO_DVDD_FRONT, false, g, lv) == 2 && g[0] == 198 && g[1] == 9 && !lv[1]);
	/* a shared rail stays on while another sensor uses it; switching off twice does nothing */
	CHECK(dcam_rail(users, DCAM_MACRO, DCAM_GPIO_AVDD, true, g, lv) == 1);
	CHECK(dcam_rail(users, DCAM_DEPTH, DCAM_GPIO_AVDD, true, g, lv) == 0);
	CHECK(dcam_rail(users, DCAM_MACRO, DCAM_GPIO_AVDD, false, g, lv) == 0);
	CHECK(dcam_rail(users, DCAM_MACRO, DCAM_GPIO_AVDD, false, g, lv) == 0);
	CHECK(dcam_rail(users, DCAM_DEPTH, DCAM_GPIO_AVDD, false, g, lv) == 1 && !lv[0]);
	for (int i = 0; i < DCAM_RAILS; i++) {
		CHECK(users[i] == 0);
	}
	CHECK(dcam_rail(users, DCAM_MAIN, 123, true, g, lv) == 0);
	/* every sequence: RST low before RST high, every rail known, MCLK once, ends */
	for (unsigned s = 0; s < DCAM_N; s++) {
		const struct dcam_sensor_info *si = &dcam_sensors[s];
		int low = -1, high = -1, mclk = 0, k;
		for (k = 0; si->up[k].op != DCAM_END && k < DCAM_SEQ_MAX; k++) {
			const struct dcam_step *q = &si->up[k];
			if (q->op == DCAM_RST && !q->level) low = k;
			if (q->op == DCAM_RST && q->level) high = k;
			if (q->op == DCAM_MCLK) mclk++;
			if (q->op == DCAM_RAIL) CHECK(dcam_rail_index(q->gpio) >= 0);
		}
		CHECK(k < DCAM_SEQ_MAX && low >= 0 && high > low && mclk == 1);
		CHECK(si->mclk_gpio == 97 + (si->mclk == 3 ? 3 : si->mclk));
	}
	/* chip ID registers */
	CHECK(dcam_id_reg(&dcam_sensors[DCAM_FRONT], 1, r) == 2 && r[0] == 0x07 && r[1] == 0x17);
	CHECK(dcam_id_reg(&dcam_sensors[DCAM_MACRO], 0, r) == 1 && r[0] == 0xF0);
	r16 = dcam_sensors[DCAM_MAIN].chip_id;
	CHECK(r16 == 0x38E1);
	printf("%s\n", fails ? "devonn_cam: FAILED" : "devonn_cam: all passed");
	return fails != 0;
}
