#include <assert.h>
#include <string.h>
#include "../../kernel/mediatek/common/bsd/dev/mt6855_speech.h"

static void test_common_speech_params(void)
{
	uint8_t info[128], expected[128];
	static const uint8_t wire[24] = {
		0, 0, 0xbd, 0xda, 0x18, 0x79, 0x00, 0x2a, 0x01, 0x80
	};
	memset(info, 0xa5, sizeof(info));
	memset(expected, 0xa5, sizeof(expected));
	memcpy(expected + 28, wire, sizeof(wire));
	mt6855_speech_common_params(info);
	assert(memcmp(info, expected, sizeof(info)) == 0);
}

int main(void)
{
	test_common_speech_params();
	uint8_t p[194] = {0x34,0x12,20,0,184,0,1,0,1,0};
	uint32_t h[4] = {0,210,4,0xaf9000c2};
	assert(mt6855_codec_indication(h,p,194));
	memset(p + 10, 0xff, sizeof(p) - 10);
	assert(mt6855_codec_indication(h,p,194)); /* do not dereference as C strings */
	assert(!mt6855_codec_indication(h,p,193));
	assert(!mt6855_codec_indication(h,0,194));
	for (unsigned i = 0; i < 10; ++i) {
		p[i] ^= 1;
		assert(!mt6855_codec_indication(h,p,194));
		p[i] ^= 1;
	}
	h[0] = UINT32_MAX;
	assert(!mt6855_codec_indication(h,p,194));
	h[0] = 0; h[1]--;
	assert(!mt6855_codec_indication(h,p,194));
	h[1]++; h[3]--;
	assert(!mt6855_codec_indication(h,p,194));
	h[3] = 0xaf9100c2;
	assert(!mt6855_codec_indication(h,p,194));
	assert(!strcmp(mt6855_speech_band(0), "NB"));
	assert(!strcmp(mt6855_speech_band(8), "WB"));
	assert(!strcmp(mt6855_speech_band(16), "SWB"));
	assert(!strcmp(mt6855_speech_band(24), "unknown"));
	assert(!strcmp(mt6855_speech_band(0x8000), "NB"));
	assert(!strcmp(mt6855_speech_band(0x8010), "WB"));
	assert(!strcmp(mt6855_speech_band(0x8020), "SWB"));
	assert(!strcmp(mt6855_speech_band(0x8030), "unknown"));
	return 0;
}
