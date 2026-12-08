// clang++ -std=c++17 -idirafter ../../../kernel/mediatek/common/osfmk test-bsp-settings.cc
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <mach/mach_time.h>

static std::string logText;
static void recordLog(const char *format, ...) {
	char line[512];
	va_list args;
	va_start(args, format);
	vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	logText += line;
}
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *value) { *value = ns; }
#define _KERN_CLOCK_H_
#define IOLog recordLog
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable" // inherited WMS local
#include "../../../kernel/mediatek/common/iokit/Kernel/arm/MT6855VoiceQMUX.h"
#pragma clang diagnostic pop

// Virtual BSP configuration must never access or change the physical device.
extern "C" int mt6855_at_query(const char *, char *, size_t, int) { std::abort(); }
extern "C" int mt6855_serving_system(mt6855_serving *) { std::abort(); }
extern "C" int mt6855_operating_mode(uint8_t *) { std::abort(); }
extern "C" int mt6855_sim_status(mt6855_sim *) { std::abort(); }
extern "C" unsigned mt6855_initial_attach(const char *, unsigned) { std::abort(); }
extern "C" unsigned mt6855_sms_generation() { std::abort(); }
extern "C" int mt6855_sms_pop(uint8_t *, unsigned, unsigned *) { std::abort(); }
extern "C" int mt6855_sms_send(const uint8_t *, unsigned, int *) { std::abort(); }
extern "C" int mt6855_voice_calls(mt6855_calls *) { std::abort(); }
extern "C" int mt6855_voice_control(uint8_t, int) { std::abort(); }
extern "C" int mt6855_voice_dial(const char *, uint8_t *) { std::abort(); }
extern "C" int mt6855_data_connect(const char *, uint32_t *) { std::abort(); }
extern "C" int mt6855_data_owns(uint32_t) { std::abort(); }
extern "C" void mt6855_data_forget(uint32_t) { std::abort(); }
extern "C" void mt6855_data_settings(uint32_t *, uint32_t[2]) { std::abort(); }
extern "C" unsigned mt6855_data_disconnect(uint32_t) { std::abort(); }
static void mt6855AbmSoftReset() { std::abort(); }

using namespace mt6855;
static Packet setRequest() {
	Packet p = {};
	p.start(svcBSP, 1, 0, 0x37, 0xe00d);
	p.bytes[3] = 0;
	return p;
}
static void expect(VoiceQMUX &q, const Packet &request, unsigned error) {
	Packet out[3] = {};
	unsigned used = 0;
	assert(q.handle(request.bytes, request.size, out, 3, used));
	assert(used == 1 && out[0].size == 20);
	const uint8_t expected[] = {2, 4, 0, static_cast<uint8_t>(!!error), 0, static_cast<uint8_t>(error), 0};
	assert(out[0].bytes[4] == svcBSP && out[0].bytes[5] == 1 && out[0].bytes[6] == 2);
	assert(le16(out[0].bytes + 7) == 0x37 && le16(out[0].bytes + 9) == 0xe00d);
	assert(!memcmp(out[0].bytes + 13, expected, sizeof(expected)));
}

int main() {
	VoiceQMUX q;
	Packet p = setRequest(), alloc = {}, response = {};
	p.u8(0x10, 0);
	expect(q, p, errInvalidClient);
	alloc.start(svcCTL, 0, 0, 1, 0x22);
	alloc.bytes[3] = 0;
	alloc.u8(1, svcBSP);
	assert(q.handle(alloc.bytes, alloc.size, response));

	for (unsigned tag : {0x10, 0x11}) {
		for (unsigned value : {0, 1}) {
			p = setRequest();
			p.u8(tag, value);
			logText.clear();
			expect(q, p, value ? errNotSupported : 0);
			char expected[96];
			snprintf(expected, sizeof(expected), "BSP 0xe00d tag 0x%02x requested %u %s", tag, value,
			    value ? "unsupported" : "already disabled");
			assert(logText.find(expected) != std::string::npos);
			logText.clear();
			expect(q, p, value ? errNotSupported : 0);
			assert(logText.empty());
		}
	}
	p = setRequest(); p.u8(0x10, 0); p.u8(0x11, 1); expect(q, p, errNotSupported);
	p = setRequest(); p.u8(0x10, 0); p.u8(0x11, 0); expect(q, p, 0);
	p = setRequest(); p.u8(0x11, 1); p.u8(0x11, 0); expect(q, p, errMalformed);
	p = setRequest(); p.u8(0x10, 2); expect(q, p, errInvalidArg);
	const uint8_t wide[] = {1, 0};
	p = setRequest(); p.append(0x10, wide, sizeof(wide)); expect(q, p, errMalformed);
	p = setRequest(); p.u8(0x7f, 0); expect(q, p, errNotSupported);
	p = setRequest(); p.u8(0x10, 0); p.u8(0x7f, 0); expect(q, p, errNotSupported);
	p = setRequest(); expect(q, p, errMalformed);
	q.reset();
	p = setRequest(); p.u8(0x10,0); expect(q,p,errInvalidClient);
	assert(q.handle(alloc.bytes,alloc.size,response));
	expect(q,p,0);
	std::puts("BSP settings replay passed");
}
