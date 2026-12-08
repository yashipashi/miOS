/*
 * rawpipe: a camera sensor's raw Bayer frame -> BGRA, for mios-captured's preview and photos (devonn's sensors:
 * mios/research/devonn-camera-sensors.md). Pure C, no allocation; tests/rawpipe_test.c runs it on the Mac.
 *
 * Steps, per output pixel (nearest 2x2 quad of the frame, "superpixel" demosaic: one RGB per Bayer quad, so the
 * picture has half the sensor's resolution, without zipper artefacts):
 *   unpack (RAW10 MIPI packed: 4 pixels in 5 bytes, high 8 bits each, then the 4 low 2-bit pairs; or 16-bit little
 *   endian) -> minus the black level -> white balance gains (gray world, smoothed across frames) -> digital gain
 *   (mean brightness towards a target, smoothed: until the kernel drives the sensor's exposure) -> sRGB gamma (LUT).
 * Bayer orders: RGGB (GC02M1, OV02B10), GRBG (HI1634Q), GBRG (S5KJN1's binned modes), BGGR.
 */
#ifndef RAWPIPE_H
#define RAWPIPE_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum rawpipe_bayer { RAW_RGGB, RAW_GRBG, RAW_GBRG, RAW_BGGR };
enum rawpipe_packing { RAW_PACKED10, RAW_U16 };

struct rawpipe_frame {
	const uint8_t *data;
	int width, height;              /* pixels */
	size_t stride;                  /* bytes per line */
	enum rawpipe_bayer bayer;
	enum rawpipe_packing packing;
	int black;                      /* black level, in 10-bit counts (64 on most sensors) */
};

struct rawpipe_state {
	float wb[3];                    /* R, G, B gains; 0 = not started */
	float gain;                     /* digital gain */
	int awb, ae;                    /* on unless set to -1 */
	uint8_t lut[4096];              /* linear 0..4095 (12-bit after gains) -> sRGB 8-bit */
	int lut_ready;
};

static inline int
rawpipe_px(const struct rawpipe_frame *f, int x, int y)
{
	const uint8_t *row = f->data + (size_t)y * f->stride;
	if (f->packing == RAW_U16) {
		return (row[2 * x] | row[2 * x + 1] << 8) & 0x3ff;
	}
	const uint8_t *g = row + (size_t)(x >> 2) * 5;
	int k = x & 3;
	return g[k] << 2 | ((g[4] >> (2 * k)) & 3);
}

/* the quad at (qx, qy) (in 2x2 units) as linear R, G, B (G averaged), black removed, 10-bit scale */
static inline void
rawpipe_quad(const struct rawpipe_frame *f, int qx, int qy, int rgb[3])
{
	int x = 2 * qx, y = 2 * qy;
	int a = rawpipe_px(f, x, y), b = rawpipe_px(f, x + 1, y), c = rawpipe_px(f, x, y + 1), d = rawpipe_px(f, x + 1, y + 1);
	int r, g, bl;
	switch (f->bayer) {
	case RAW_RGGB: r = a; g = (b + c) / 2; bl = d; break;
	case RAW_GRBG: r = b; g = (a + d) / 2; bl = c; break;
	case RAW_GBRG: r = c; g = (a + d) / 2; bl = b; break;
	default:       r = d; g = (b + c) / 2; bl = a; break;
	}
	rgb[0] = r > f->black ? r - f->black : 0;
	rgb[1] = g > f->black ? g - f->black : 0;
	rgb[2] = bl > f->black ? bl - f->black : 0;
}

static void
rawpipe_init(struct rawpipe_state *s)
{
	memset(s, 0, sizeof(*s));
	s->wb[0] = s->wb[1] = s->wb[2] = 1.0f;
	s->gain = 1.0f;
	for (int i = 0; i < 4096; i++) {
		double v = i / 4095.0;
		v = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
		s->lut[i] = (uint8_t)(v * 255.0 + 0.5);
	}
	s->lut_ready = 1;
}

/* gray world and mean brightness over a coarse grid of quads; updates s->wb and s->gain (smoothed) */
static void
rawpipe_stats(const struct rawpipe_frame *f, struct rawpipe_state *s)
{
	int qw = f->width / 2, qh = f->height / 2, step = qw / 64 > 1 ? qw / 64 : 1;
	double sum[3] = { 0, 0, 0 };
	long n = 0;
	for (int qy = 0; qy < qh; qy += step) {
		for (int qx = 0; qx < qw; qx += step) {
			int rgb[3];
			rawpipe_quad(f, qx, qy, rgb);
			if (rgb[0] > 1000 || rgb[1] > 1000 || rgb[2] > 1000) {
				continue;               /* clipped quads say nothing about the light's colour */
			}
			sum[0] += rgb[0];
			sum[1] += rgb[1];
			sum[2] += rgb[2];
			n++;
		}
	}
	if (n == 0 || sum[1] <= 0) {
		return;
	}
	if (s->awb != -1) {
		for (int c = 0; c < 3; c += 2) {
			float want = sum[c] > 0 ? (float)(sum[1] / sum[c]) : 1.0f;
			want = want < 0.5f ? 0.5f : want > 4.0f ? 4.0f : want;
			s->wb[c] += (want - s->wb[c]) * 0.2f;
		}
		s->wb[1] = 1.0f;
	}
	if (s->ae != -1) {
		/* mean green (after white balance it is the luminance's main part) towards 18 % of full scale */
		double mean = sum[1] / n;
		float want = mean > 0 ? (float)(0.18 * 1023.0 / mean) : 8.0f;
		want = want < 1.0f ? 1.0f : want > 16.0f ? 16.0f : want;
		s->gain += (want - s->gain) * 0.2f;
	}
}

/* One frame into a BGRA buffer of out_w x out_h (any size: nearest quad). Stats first (updates the state). */
static void
rawpipe_render(const struct rawpipe_frame *f, struct rawpipe_state *s, uint8_t *bgra, size_t out_stride, int out_w,
    int out_h)
{
	if (!s->lut_ready) {
		rawpipe_init(s);
	}
	rawpipe_stats(f, s);
	int qw = f->width / 2, qh = f->height / 2;
	int k[3];
	for (int c = 0; c < 3; c++) {
		k[c] = (int)(s->wb[c] * s->gain * 4.0f * 256.0f + 0.5f);   /* 10-bit -> 12-bit, x256 fixed point */
	}
	for (int oy = 0; oy < out_h; oy++) {
		int qy = (int)((int64_t)oy * qh / out_h);
		uint32_t *row = (uint32_t *)(bgra + (size_t)oy * out_stride);
		for (int ox = 0; ox < out_w; ox++) {
			int qx = (int)((int64_t)ox * qw / out_w), rgb[3];
			rawpipe_quad(f, qx, qy, rgb);
			uint32_t o[3];
			for (int c = 0; c < 3; c++) {
				int v = (rgb[c] * k[c]) >> 8;
				o[c] = s->lut[v > 4095 ? 4095 : v];
			}
			row[ox] = 0xff000000u | o[0] << 16 | o[1] << 8 | o[2];      /* BGRA in memory */
		}
	}
}

#endif /* RAWPIPE_H */
