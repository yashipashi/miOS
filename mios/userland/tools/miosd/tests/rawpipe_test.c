/* host test of rawpipe.h: cc -O2 -Wall -Wextra tests/rawpipe_test.c -o /tmp/rp -lm && /tmp/rp */
#include <stdio.h>
#include <stdlib.h>
#include "../rawpipe.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); fails++; } } while (0)

enum { W = 64, H = 48 };

/* the scene: 4 vertical bands (linear 10-bit, black excluded): red, green, blue, gray; times a tint */
static void
scene(int x, int y, const float tint[3], float level, int rgb[3])
{
	(void)y;
	static const float band[4][3] = { { 1, .1f, .1f }, { .1f, 1, .1f }, { .1f, .1f, 1 }, { .5f, .5f, .5f } };
	const float *b = band[x * 4 / W];
	for (int c = 0; c < 3; c++) {
		float v = b[c] * tint[c] * level;
		rgb[c] = (int)(v > 900 ? 900 : v);
	}
}

/* mosaic into RAW10 packed with black level 64 */
static void
mosaic(uint8_t *buf, size_t stride, enum rawpipe_bayer bayer, const float tint[3], float level)
{
	for (int y = 0; y < H; y++) {
		uint8_t *row = buf + (size_t)y * stride;
		memset(row, 0, stride);
		for (int x = 0; x < W; x++) {
			int rgb[3];
			scene(x & ~1, y & ~1, tint, level, rgb);
			int ex = x & 1, ey = y & 1, c;
			/* which colour sits at (ex, ey) for this order */
			static const int map[4][2][2] = {
				{ { 0, 1 }, { 1, 2 } },         /* RGGB: [ey][ex] */
				{ { 1, 0 }, { 2, 1 } },         /* GRBG */
				{ { 1, 2 }, { 0, 1 } },         /* GBRG */
				{ { 2, 1 }, { 1, 0 } },         /* BGGR */
			};
			c = map[bayer][ey][ex];
			int v = rgb[c] + 64;
			uint8_t *g = row + (size_t)(x >> 2) * 5;
			g[x & 3] = (uint8_t)(v >> 2);
			g[4] |= (uint8_t)((v & 3) << (2 * (x & 3)));
		}
	}
}

static void
px(const uint8_t *bgra, int x, int y, int rgb[3])
{
	uint32_t p = ((const uint32_t *)bgra)[y * (W / 2) + x];
	rgb[0] = (p >> 16) & 255;
	rgb[1] = (p >> 8) & 255;
	rgb[2] = p & 255;
}

int
main(void)
{
	size_t stride = W / 4 * 5;
	uint8_t *raw = malloc(stride * H), out[(W / 2) * (H / 2) * 4];
	const float none[3] = { 1, 1, 1 };
	struct rawpipe_state s;

	/* every Bayer order: colours come out where they belong (AWB and AE off) */
	for (int b = 0; b < 4; b++) {
		mosaic(raw, stride, (enum rawpipe_bayer)b, none, 800);
		struct rawpipe_frame f = { raw, W, H, stride, (enum rawpipe_bayer)b, RAW_PACKED10, 64 };
		rawpipe_init(&s);
		s.awb = s.ae = -1;
		rawpipe_render(&f, &s, out, (W / 2) * 4, W / 2, H / 2);
		int r[3], g[3], bl[3], gr[3];
		px(out, 2, 5, r);
		px(out, 10, 5, g);
		px(out, 18, 5, bl);
		px(out, 26, 5, gr);
		CHECK(r[0] > 200 && r[1] < 120 && r[2] < 120);
		CHECK(g[1] > 200 && g[0] < 120 && g[2] < 120);
		CHECK(bl[2] > 200 && bl[0] < 120 && bl[1] < 120);
		CHECK(abs(gr[0] - gr[1]) < 4 && abs(gr[1] - gr[2]) < 4);
	}
	/* gray world: a warm tint on the scene comes out neutral after some frames */
	const float warm[3] = { 1.6f, 1.0f, 0.6f };
	mosaic(raw, stride, RAW_GRBG, warm, 500);
	struct rawpipe_frame f = { raw, W, H, stride, RAW_GRBG, RAW_PACKED10, 64 };
	rawpipe_init(&s);
	s.ae = -1;
	for (int i = 0; i < 40; i++) {
		rawpipe_render(&f, &s, out, (W / 2) * 4, W / 2, H / 2);
	}
	int gr[3];
	px(out, 26, 5, gr);
	CHECK(abs(gr[0] - gr[2]) < 16 && abs(gr[0] - gr[1]) < 16);
	CHECK(s.wb[0] < 0.8f && s.wb[2] > 1.4f);
	/* a dark scene: the digital gain rises */
	mosaic(raw, stride, RAW_RGGB, none, 60);
	struct rawpipe_frame d = { raw, W, H, stride, RAW_RGGB, RAW_PACKED10, 64 };
	rawpipe_init(&s);
	for (int i = 0; i < 40; i++) {
		rawpipe_render(&d, &s, out, (W / 2) * 4, W / 2, H / 2);
	}
	CHECK(s.gain > 2.0f);
	/* the 16-bit packing reads the same pixels */
	uint16_t u16[4] = { 100, 200, 300, 400 };
	struct rawpipe_frame u = { (const uint8_t *)u16, 2, 2, 4, RAW_RGGB, RAW_U16, 64 };
	int q[3];
	rawpipe_quad(&u, 0, 0, q);
	CHECK(q[0] == 36 && q[1] == 186 && q[2] == 336);
	printf("%s\n", fails ? "rawpipe: FAILED" : "rawpipe: all passed");
	free(raw);
	return fails != 0;
}
