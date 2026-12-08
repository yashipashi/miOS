#ifndef MT6855_SPEECH_H
#define MT6855_SPEECH_H

#include <stdint.h>

/* Devonn vendor SpeechGeneral_AudioParam.xml, Common / speech_common_para.
 * SpeechDriverNormal::configSpeechInfo writes the 12 factory uint16s at
 * offset 0x1c in sph_info_t, separately from the shared-memory descriptors. */
static inline void
mt6855_speech_common_params(uint8_t info[128])
{
	static const uint16_t common[12] = {
		0, 0xdabd, 0x7918, 0x2a00, 0x8001, 0, 0, 0, 0, 0, 0, 0
	};
	for (unsigned int i = 0; i < sizeof(common) / sizeof(common[0]); ++i) {
		info[0x1c + 2 * i] = (uint8_t)common[i];
		info[0x1c + 2 * i + 1] = (uint8_t)(common[i] >> 8);
	}
}

/* AF90 contains two fixed 92-byte RIL display strings. Its 10-byte MD
 * envelope differs from the 6-byte envelope used for outgoing AP data.
 * Only acknowledge an entire codec indication. Neither string is retained. */
static inline int
mt6855_codec_indication(const uint32_t h[4], const uint8_t *p, uint32_t n)
{
	return n == 194 && h[0] != UINT32_MAX && h[1] == 16 + n &&
	    h[3] == (0xaf900000u | n) && p &&
	    p[0] == 0x34 && p[1] == 0x12 && p[2] == 20 && p[3] == 0 &&
	    p[4] == 184 && p[5] == 0 && p[6] == p[8] && p[7] == p[9];
}

/* AF75 RAT INFO has two layouts distinguished by bit 15 of param16. */
static inline const char *
mt6855_speech_band(uint16_t rat_info)
{
	unsigned int band = (rat_info & 0x8000) ? (rat_info >> 4) & 3 : (rat_info >> 3) & 7;
	switch (band) {
	case 0: return "NB";
	case 1: return "WB";
	case 2: return "SWB";
	default: return "unknown";
	}
}

#endif
