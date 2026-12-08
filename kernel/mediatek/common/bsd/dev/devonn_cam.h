/*
 * devonn's four camera sensors as data (bsd/dev/devonn_cam.c; host test tools/devonn_cam_test.c). Facts and their
 * sources: mapple/research/devonn-camera-sensors.md (Motorola's camera overlay and the stock imgsensor_isp6s.ko's
 * sensor_power_sequence, .data+0xa58). Every rail is a fixed regulator behind a GPIO (no LDO chip, no PMIC LDO).
 * Pure C: no kernel headers.
 */
#ifndef _DEVONN_CAM_H_
#define _DEVONN_CAM_H_

#include <stdbool.h>
#include <stdint.h>

/* rails (GPIO high = on) */
#define DCAM_GPIO_DOVDD         10      /* 1.8 V IO, all four */
#define DCAM_GPIO_DVDD_IN       9       /* 1.1 V, the input of both DVDD switches below */
#define DCAM_GPIO_DVDD_MAIN     194     /* S5KJN1 1.1 V core */
#define DCAM_GPIO_DVDD_FRONT    198     /* HI1634Q 1.1 V core */
#define DCAM_GPIO_AVDD          195     /* 2.8 V analog: HI1634Q, GC02M1, OV02B10 */
#define DCAM_GPIO_AVDD_MAIN     205     /* S5KJN1 analog */
#define DCAM_GPIO_AF            199     /* DW9800V VCM supply */

enum dcam_sensor { DCAM_MAIN, DCAM_FRONT, DCAM_MACRO, DCAM_DEPTH, DCAM_N };

enum dcam_op { DCAM_RAIL, DCAM_RST, DCAM_MCLK, DCAM_END };

struct dcam_step {
	uint8_t op;             /* enum dcam_op */
	uint16_t gpio;          /* DCAM_RAIL: the rail's GPIO (DVDD rails have DCAM_GPIO_DVDD_IN switched first) */
	uint8_t level;          /* DCAM_RST: 0 in reset, 1 out of it; DCAM_RAIL/MCLK: on */
	uint8_t ms;             /* the delay after it */
};

struct dcam_sensor_info {
	const char *name, *role;
	uint8_t bus, addr;              /* I2C bus number, 7-bit address */
	uint8_t reg16;                  /* register addresses: 16 bits (else 8) */
	uint16_t id_hi, id_lo;          /* the chip ID's registers, high byte first */
	uint16_t chip_id;
	uint8_t page_reg;               /* != 0: written 0 before the ID read (OV02B10's page register 0xFD) */
	uint16_t rst_gpio, mclk_gpio;   /* MCLK pin: CMMCLKn = function 1 */
	uint8_t mclk;                   /* CMMCLK index */
	uint8_t lanes;
	const struct dcam_step *up;     /* power-up, ending in DCAM_END; power-down is the reverse, without delays */
};

#define S(o, g, l, m) { (o), (g), (l), (m) }
#define DCAM_SEQ_MAX 8

static const struct dcam_step dcam_up_main[] = {
	S(DCAM_RST, 0, 0, 1), S(DCAM_RAIL, DCAM_GPIO_DOVDD, 1, 1), S(DCAM_RAIL, DCAM_GPIO_DVDD_MAIN, 1, 0),
	S(DCAM_RAIL, DCAM_GPIO_AVDD_MAIN, 1, 1), S(DCAM_RST, 0, 1, 1), S(DCAM_MCLK, 0, 1, 9), S(DCAM_END, 0, 0, 0),
};
static const struct dcam_step dcam_up_front[] = {
	S(DCAM_MCLK, 0, 1, 1), S(DCAM_RST, 0, 0, 1), S(DCAM_RAIL, DCAM_GPIO_DOVDD, 1, 0),
	S(DCAM_RAIL, DCAM_GPIO_AVDD, 1, 0), S(DCAM_RAIL, DCAM_GPIO_DVDD_FRONT, 1, 1), S(DCAM_RST, 0, 1, 5),
	S(DCAM_END, 0, 0, 0),
};
static const struct dcam_step dcam_up_macro[] = {
	S(DCAM_RST, 0, 0, 1), S(DCAM_MCLK, 0, 1, 2), S(DCAM_RAIL, DCAM_GPIO_DOVDD, 1, 1),
	S(DCAM_RAIL, DCAM_GPIO_AVDD, 1, 1), S(DCAM_RST, 0, 1, 2), S(DCAM_END, 0, 0, 0),
};
static const struct dcam_step dcam_up_depth[] = {
	S(DCAM_RST, 0, 0, 1), S(DCAM_RAIL, DCAM_GPIO_DOVDD, 1, 1), S(DCAM_RAIL, DCAM_GPIO_AVDD, 1, 9),
	S(DCAM_RST, 0, 1, 2), S(DCAM_MCLK, 0, 1, 0), S(DCAM_END, 0, 0, 0),
};
#undef S

static const struct dcam_sensor_info dcam_sensors[DCAM_N] = {
	[DCAM_MAIN] = { "S5KJN1", "main", 2, 0x56, 1, 0x0000, 0x0001, 0x38E1, 0, 29, 97, 0, 4, dcam_up_main },
	[DCAM_FRONT] = { "HI1634Q", "front", 4, 0x21, 1, 0x0716, 0x0717, 0x1634, 0, 30, 100, 3, 4, dcam_up_front },
	[DCAM_MACRO] = { "GC02M1", "macro", 8, 0x37, 0, 0xF0, 0xF1, 0x02E0, 0, 31, 98, 1, 1, dcam_up_macro },
	[DCAM_DEPTH] = { "OV02B10", "depth", 8, 0x3C, 0, 0x02, 0x03, 0x002B, 0xFD, 32, 99, 2, 1, dcam_up_depth },
};

/* the pins of every camera function (mode 1) the driver muxes: MCLK0-3 and I2C0/2/4/8 SCL, SDA */
static const uint16_t dcam_func1_pins[] = { 97, 98, 99, 100, 137, 138, 141, 142, 145, 146, 153, 154 };

/*
 * Rail bookkeeping: shared rails (DOVDD, AVDD, the DVDD input) stay on while any sensor that switched them on is
 * powered. dcam_rail_users[] holds a bit per sensor for each rail index of dcam_rail_index().
 */
#define DCAM_RAILS 7
static inline int
dcam_rail_index(uint16_t gpio)
{
	switch (gpio) {
	case DCAM_GPIO_DOVDD: return 0;
	case DCAM_GPIO_DVDD_IN: return 1;
	case DCAM_GPIO_DVDD_MAIN: return 2;
	case DCAM_GPIO_DVDD_FRONT: return 3;
	case DCAM_GPIO_AVDD: return 4;
	case DCAM_GPIO_AVDD_MAIN: return 5;
	case DCAM_GPIO_AF: return 6;
	default: return -1;
	}
}

static inline bool
dcam_is_dvdd(uint16_t gpio)
{
	return gpio == DCAM_GPIO_DVDD_MAIN || gpio == DCAM_GPIO_DVDD_FRONT;
}

/*
 * One rail change for sensor s; returns the GPIO writes to make, in order, into g[]/lv[] (at most 2) and updates
 * users[]. On: DVDD switches turn their input (GPIO9) on first. Off: a rail goes low only when no other sensor uses
 * it, and the DVDD input after its last switch.
 */
static inline int
dcam_rail(uint8_t users[DCAM_RAILS], unsigned s, uint16_t gpio, bool on, uint16_t g[2], uint8_t lv[2])
{
	int n = 0, r = dcam_rail_index(gpio), in = dcam_rail_index(DCAM_GPIO_DVDD_IN);
	uint8_t bit = (uint8_t)(1u << s);

	if (r < 0) {
		return 0;
	}
	if (on) {
		if (dcam_is_dvdd(gpio)) {
			if (users[in] == 0) {
				g[n] = DCAM_GPIO_DVDD_IN; lv[n++] = 1;
			}
			users[in] |= bit;
		}
		if (users[r] == 0) {
			g[n] = gpio; lv[n++] = 1;
		}
		users[r] |= bit;
	} else {
		if (!(users[r] & bit)) {
			return 0;
		}
		users[r] &= (uint8_t)~bit;
		if (users[r] == 0) {
			g[n] = gpio; lv[n++] = 0;
		}
		if (dcam_is_dvdd(gpio) && (users[in] & bit)) {
			users[in] &= (uint8_t)~bit;
			if (users[in] == 0) {
				g[n] = DCAM_GPIO_DVDD_IN; lv[n++] = 0;
			}
		}
	}
	return n;
}

/* the chip ID read's register bytes for sensor s: hi (which = 0) or lo (1); returns the byte count */
static inline unsigned
dcam_id_reg(const struct dcam_sensor_info *si, int which, uint8_t r[2])
{
	uint16_t reg = which ? si->id_lo : si->id_hi;

	if (si->reg16) {
		r[0] = (uint8_t)(reg >> 8);
		r[1] = (uint8_t)reg;
		return 2;
	}
	r[0] = (uint8_t)reg;
	return 1;
}

#endif /* _DEVONN_CAM_H_ */
