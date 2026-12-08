// clang++ -std=c++17 -idirafter ../../../kernel/mediatek/common/osfmk test-dsd-system-status.cc
// Offline QMUX replay. Only the AT transport is replaced for DSD.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mach/mach_time.h>
#define _KERN_CLOCK_H_
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *value) { *value = ns; }
#define IOLog(...) do { if (false) std::printf(__VA_ARGS__); } while (0)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable" // inherited WMS local
#include "../../../kernel/mediatek/common/iokit/Kernel/arm/MT6855VoiceQMUX.h"
#pragma clang diagnostic pop

struct Radio {
	const char *attach, *eps, *nr, *gprs;
};
static Radio radio;
static unsigned reads;
extern "C" int mt6855_at_query(const char *command, char *reply, size_t length, int) {
	const char *answer = nullptr;
	if (!strcmp(command, "AT+CGATT?")) { ++reads; answer = radio.attach; }
	else if (!strcmp(command, "AT+CEREG?")) answer = radio.eps;
	else if (!strcmp(command, "AT+C5GREG?")) answer = radio.nr;
	else if (!strcmp(command, "AT+CGREG?")) answer = radio.gprs;
	else assert(false);
	if (!answer) return 1;
	std::snprintf(reply, length, "\r\n%s\r\nOK\r\n", answer);
	return 0;
}
extern "C" int mt6855_serving_system(mt6855_serving *) { return 1; }
extern "C" int mt6855_operating_mode(uint8_t *) { return 1; }
extern "C" int mt6855_sim_status(mt6855_sim *) { return 1; }
extern "C" unsigned mt6855_sms_generation() { return 0; }
extern "C" int mt6855_sms_pop(uint8_t *, unsigned, unsigned *) { return 1; }
extern "C" int mt6855_sms_send(const uint8_t *, unsigned, int *) { return 1; }
extern "C" int mt6855_voice_calls(mt6855_calls *) { return 1; }
extern "C" int mt6855_voice_control(uint8_t, int) { return 1; }
extern "C" int mt6855_voice_dial(const char *, uint8_t *) { return 1; }
extern "C" int mt6855_data_connect(const char *, uint32_t *) { return 1; }
extern "C" int mt6855_data_owns(uint32_t) { return 0; }
extern "C" void mt6855_data_forget(uint32_t) {}
extern "C" void mt6855_data_settings(uint32_t *, uint32_t[2]) {}
extern "C" unsigned mt6855_data_disconnect(uint32_t) { return 1; }
static void mt6855AbmSoftReset() {}

using mt6855::Packet;
using mt6855::VoiceQMUX;
static Packet request(VoiceQMUX &q, unsigned svc, unsigned cid, unsigned id,
    std::initializer_list<uint8_t> tlvs = {}, unsigned error = 0) {
	Packet in = {}, out = {};
	in.start(svc, cid, 0, 7, id);
	in.bytes[3] = 0;
	for (uint8_t v : tlvs) in.bytes[in.size++] = v;
	in.lengths();
	assert(q.handle(in.bytes, in.size, out));
	unsigned off = svc ? 13 : 12;
	assert(out.bytes[off] == 2 && mt6855::le16(out.bytes + off + 1) == 4);
	assert(mt6855::le16(out.bytes + off + 3) == !!error && mt6855::le16(out.bytes + off + 5) == error);
	return out;
}
static unsigned allocate(VoiceQMUX &q) {
	Packet out = request(q, 0, 0, 0x22, {1,1,0,0x2a});
	assert(out.bytes[22] == 0x2a);
	return out.bytes[23];
}
static void status(const Packet &p, unsigned cid, unsigned rat, bool ind, bool nullReason = false) {
	assert(p.bytes[4] == 0x2a && p.bytes[5] == cid && p.bytes[6] == (ind ? 4 : 2));
	assert(mt6855::le16(p.bytes + 7) == (ind ? 0 : 7) && mt6855::le16(p.bytes + 9) == (ind ? 0x26 : 0x24));
	unsigned off = ind ? 13 : 20;
	assert(p.size == off + 20 + (nullReason ? 11 : 0));
	assert(mt6855::le16(p.bytes + 1) == p.size - 1 && mt6855::le16(p.bytes + 11) == p.size - 13);
	const uint8_t expected[20] = {0x10,17,0,1,0,0,0,0,static_cast<uint8_t>(rat)};
	assert(!std::memcmp(p.bytes + off, expected, sizeof(expected)));
	if (nullReason) {
		const uint8_t reason[11] = {0x14,8,0};
		assert(!std::memcmp(p.bytes + off + 20, reason, sizeof(reason)));
	}
}
static const char *attached = "+CGATT: 1";
// cell24 at 10:46:19, with the tracking area and cell ID replaced.
static const Radio lte = {attached, "+CEREG: 3,1,\"1234\",\"1234abcd\",7,0,0", "+C5GREG: 0", nullptr};
static const Radio nr = {attached, "+CEREG: 2,0", "+C5GREG: 2,5,,,11", nullptr};
static const Radio detached = {"+CGATT: 0", lte.eps, nr.nr, nullptr};

static void queries(VoiceQMUX &q) {
	auto check = [&](Radio input, int rat) {
		radio = input;
		Packet out = request(q, 0x2a, 1, 0x24, {}, rat < 0 ? 3 : 0);
		if (rat < 0) assert(out.size == 20);
		else status(out, 1, rat, false);
	};
	check(lte, 3); check(nr, 6); check(detached, 0);
	check({attached, "+CEREG: 3,5,,,13", nullptr, nullptr}, 3); // EN-DC LTE anchor
	check({attached, nullptr, nullptr, "+CGREG: 2,5,,,3"}, 2);
	check({attached, nullptr, nullptr, "+CGREG: 2,1,,,6"}, 1);
	check({attached, nullptr, "+C5GREG: 1,1", nullptr}, -1);
	check({attached, nullptr, "+C5GREG: 2,1,,,7", nullptr}, -1);
	check({attached, "+CEREG: 2,3,,,7", "+C5GREG: 2,2,,,11", "+CGREG: 2,8,,,3"}, -1);
	check({nullptr, lte.eps, nr.nr, nullptr}, -1);
	check({"+CGATT: 1bad", lte.eps, nr.nr, nullptr}, -1);
	check({"+CGATT: 1\r\n+CGATT: 0", lte.eps, nr.nr, nullptr}, -1);
}
static void subscriptions(VoiceQMUX &q) {
	assert(allocate(q) == 2 && allocate(q) == 3);
	Packet out[4] = {};
	auto poll = [&](unsigned ticks, unsigned capacity = 4) {
		unsigned used = 0;
		while (ticks--) q.pollNetwork(out, capacity, used);
		return used;
	};
	request(q, 0x2a, 4, 0x25, {}, mt6855::errInvalidClient);
	request(q, 0x2a, 1, 0x25); // vendor registration default is enabled
	request(q, 0x2a, 2, 0x25, {0x10,1,0,1,0x11,1,0,1,0x13,1,0,1});
	request(q, 0x2a, 3, 0x25, {0x12,1,0,1}); // preferred family only
	radio = lte;
	assert(poll(1,1) == 1); status(out[0],1,3,true);
	assert(poll(1) == 2); status(out[0],2,3,true); status(out[1],3,3,true);
	assert(poll(20) == 0);
	// Malformed requests must leave the previous subscriptions intact.
	request(q, 0x2a, 1, 0x25, {0x11,1,0,2}, mt6855::errMalformed);
	request(q, 0x2a, 1, 0x25, {0x11,0,0}, mt6855::errMalformed);
	request(q, 0x2a, 1, 0x25, {0x11,1,0,0,0x11,1,0,1}, mt6855::errMalformed);
	radio = {};
	assert(poll(20) == 0); // a transient read failure must not report a detach
	radio = nr;
	assert(poll(20) == 2); status(out[0],1,6,true); status(out[1],2,6,true);
	radio = detached;
	assert(poll(20) == 2); status(out[0],1,0,true); status(out[1],2,0,true,true);
	// In-flight indications must be dropped when disabled or released.
	request(q, 0x2a, 1, 0x25, {0x11,1,0,0});
	unsigned queued = 2;
	q.discardInactiveStatus(out, queued);
	assert(queued == 1 && out[0].bytes[5] == 2);
	request(q, 0, 0, 0x23, {1,2,0,0x2a,2});
	q.discardInactiveStatus(out, queued);
	assert(!queued && allocate(q) == 2);
	radio = lte; assert(poll(20) == 0);
	request(q, 0x2a, 2, 0x25, {0x11,1,0,1});
	assert(poll(20) == 1); status(out[0],2,3,true);
	request(q, 0, 0, 0x27);
	queued = 1; q.discardInactiveStatus(out, queued); assert(!queued);
	unsigned before = reads;
	assert(poll(20) == 0 && reads == before);
}
int main() {
	VoiceQMUX q;
	assert(allocate(q) == 1);
	queries(q);
	subscriptions(q);
	std::puts("DSD packet registration, wire replies, transition indications and client lifetime passed");
}
extern "C" unsigned mt6855_initial_attach(const char *, unsigned) { __builtin_trap(); }
