// On macOS, compile with clang++ -std=c++17 -idirafter ../../../kernel/mediatek/common/osfmk
// from this directory. The kernel clock and logging use host equivalents in this test only.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>
#include <mach/mach_time.h>
#define _KERN_CLOCK_H_
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *value) { *value = ns; }
#define IOLog(...) do { if (false) std::printf(__VA_ARGS__); } while (0)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable" // inherited WMS local in the QMUX header
#include "../../../kernel/mediatek/common/iokit/Kernel/arm/MT6855VoiceQMUX.h"
#pragma clang diagnostic pop
#include "../../../kernel/mediatek/common/bsd/dev/mt6855_wds.h"

static void transactionReplay() {
	const char *command = "AT+EAPNACT=1,\"internet.test\",\"default\",0";
	// Cell7 sequence. Network identifiers and address are replaced by test values.
	std::string begin = std::string(command) + "\r\n";
	std::string candidate = "+CGEV: ME PDN ACT 0\r\n";
	std::string reply = begin + "+EWIFIPDNACT: 0\r\n+EWIFIPDNACT: 0\r\n" + candidate +
	    "OK\r\n+EIF: 100, ifup, 3, 192.0.2.1, ::1, 0\r\n";
	assert(wds_transaction_aid(reply.c_str(), command, true) == 0);
	auto parse = [&](std::string value) { return wds_transaction_aid(value.c_str(), command, true); };
	assert(parse(begin + "+CGEV: ME PDN ACT 3,2,5\r\nOK\r\n") == 3);
	assert(parse(begin + "OK\r\n" + candidate) == -1);
	assert(parse(candidate + begin + "OK\r\n") == -1);
	assert(parse(begin + candidate + candidate + "OK\r\n") == -1);
	assert(parse(begin + candidate + "ERROR\r\nOK\r\n") == -1);
	assert(parse(begin + candidate + "OK") == -1);
	assert(parse(begin + "+CGEV: NW PDN ACT 1\r\nOK\r\n") == -1);
	assert(parse(begin + "+CGEV: ME PDN ACT 256\r\nOK\r\n") == -1);
	assert(parse(begin + "+CGEV: ME PDN ACT 0,\r\nOK\r\n") == -1);

	const char *stop = "AT+EAPNACT=0,0,1";
	assert(wds_transaction_aid("AT+EAPNACT=0,0,1\r\n+CGEV: ME PDN DEACT 0\r\nOK\r\n", stop, false) == 0);
	assert(wds_transaction_aid("AT+EAPNACT=0,0,1\r\n+CGEV: ME PDN DEACT 2\r\nOK\r\n", stop, false) != 0);
	assert(wds_transaction_aid("AT+EAPNACT=0,0,1\r\n+EIF: 100, ifdown\r\nOK\r\n", stop, false) < 0);
	assert(wds_all_inactive("+CGACT: 0,0\r\n+CGACT: 1,0\r\nOK\r\n"));
	assert(!wds_all_inactive("+CGACT: 0,0\r\n+CGACT: 1,1\r\nOK\r\n"));
	assert(!wds_all_inactive("+CGACT: 0,0\r\n"));
	assert(!wds_all_inactive("OK\r\n"));
	const char *addr = "+CGPADDR: 0,\"192.0.2.1\",\"::1\"\r\nOK\r\n";
	assert(wds_context_address(addr, 0, "192.0.2.1"));
	assert(!wds_context_address(addr, 1, "192.0.2.1"));
	assert(!wds_context_address(addr, 0, "192.0.2.10"));
	const char *runtime = "+CGCONTRDP: 0,5,\"internet.test.mnc001.mcc001.gprs\",\"\",\"\"\r\nOK\r\n";
	assert(wds_context_matches(runtime, 0, "internet.test"));
	assert(!wds_context_matches(runtime, 1, "internet.test"));
	assert(!wds_context_matches(runtime, 0, "internet"));
	assert(!wds_context_matches(runtime, 0, "ims"));
	assert(!wds_context_matches("+CGCONTRDP: 0,5,\"internet.test\"\r\n+CGCONTRDP: 0,5,\"ims\"\r\nOK\r\n", 0, "internet.test"));
	assert(!wds_default_apn("IMS.mnc001.mcc001.gprs"));
	assert(!wds_default_apn("sos") && !wds_default_apn("Emergency.test"));
	mt6855_wds_link s = {};
	wds_observe_pdn(&s, "+CGEV: ME PDN ACT 0");
	auto claim = [&](uint64_t epoch, uint64_t count, int aid) {
		return wds_assign_owner(&s, epoch, count, aid, 0, 100, 1, "internet.test");
	};
	assert(!claim(0, 1, 0) && !claim(0, 0, -1) && !claim(0, 0, 100));
	uint32_t h1 = claim(0, 0, 0);
	assert(h1 && !claim(0, 0, 0));
	wds_observe_pdn(&s, "+CGEV: NW PDN ACT 3");
	wds_observe_pdn(&s, "+CGEV: NW PDN DEACT 3");
	assert(wds_owns_link(&s, h1, 100, 1) && !wds_owns_link(&s, h1, 101, 1));
	wds_observe_pdn(&s, "+CGEV: ME PDN DEACT 0");
	assert(!wds_owns_link(&s, h1, 100, 1));
	wds_observe_pdn(&s, "+CGEV: ME PDN ACT 0");
	uint32_t h2 = claim(s.epoch, s.activations - 1, 0);
	assert(h2 && h2 != h1);
	wds_link_lost(&s); // physical reset or EIF link loss
	assert(!wds_owns_link(&s, h2, 100, 1));
	assert(!claim(s.epoch - 1, s.activations - 1, 0));
	s.serial = UINT32_MAX - 1; // QMI reserves the all-ones global handle
	assert(!claim(s.epoch, s.activations - 1, 0));
}

static void unsolicitedLoss() {
	mt6855_wds_link s = {};
	mt6855_wds_configuration current = {0x020000c0, 7, 3}, pending = {};
	wds_observe_pdn(&s, "+CGEV: ME PDN ACT 1");
	assert(wds_assign_owner(&s, 0, 0, 1, 1, 100, current.address, "internet.test"));
	assert(!wds_observe_pdn(&s, "+CGEV: NW PDN DEACT 0")); // other PDN
	assert(!wds_observe_pdn(&s, "+EWIFIPDNACT: 0"));
	assert(wds_observe_pdn(&s, "+CGEV: NW PDN DEACT 1"));
	assert(wds_queue_loss(&current, &pending, 3));
	assert(pending.generation == 7 && pending.ifups == 3 && !current.generation);
	assert(!wds_queue_loss(&current, &pending, 3)); // duplicate EIF down / reset
	// A replacement may acquire an identical IP and transport before work executes.
	current = {pending.address, 8, 4};
	assert(!wds_queue_loss(&current, &pending, 5));
	assert(pending.generation == 7 && current.generation == 8);
	assert(wds_queue_loss(&current, &pending, 4)); // a newer loss supersedes older work
	assert(pending.generation == 8 && pending.ifups == 4);
	// A shared/adopted context has only a CID. No destructive authority derives from it.
	s.address = pending.address; s.context = 1; s.owner = 0;
	assert(!wds_observe_pdn(&s, "+CGEV: ME PDN DEACT 1"));
	// Even a deactivation of a known AID with a malformed suffix needs EIF corroboration.
	wds_observe_pdn(&s, "+CGEV: ME PDN ACT 1");
	assert(wds_assign_owner(&s, s.epoch, s.activations - 1, 1, 1, 100, pending.address, "internet.test"));
	assert(!wds_observe_pdn(&s, "+CGEV: ME PDN DEACT 1x"));
}

// The transport below is shared by independent real QMUX instances (separate opens).
static uint32_t owner, serial = 0xfffeffff, liveIP;
static unsigned starts, stops;
static bool shared, ambiguousStop;
extern "C" int mt6855_data_connect(const char *, uint32_t *h) {
	starts++;
	if (owner) return EBUSY;
	liveIP = 1;
	*h = shared ? 0 : (owner = ++serial);
	return 0;
}
extern "C" int mt6855_data_owns(uint32_t h) { return h && h == owner; }
extern "C" void mt6855_data_forget(uint32_t h) { if (h == owner) owner = 0; }
extern "C" void mt6855_data_settings(uint32_t *ip, uint32_t dns[2]) { *ip = liveIP; dns[0] = dns[1] = 0; }
extern "C" unsigned mt6855_data_disconnect(uint32_t h) {
	if (!h || h != owner) return 9;
	stops++;
	owner = 0;
	if (ambiguousStop) return 3;
	liveIP = 0;
	return 0;
}
extern "C" int mt6855_at_query(const char *, char *, size_t, int) { return 1; }
extern "C" int mt6855_operating_mode(uint8_t *) { return 1; }
extern "C" int mt6855_serving_system(mt6855_serving *) { return 1; }
extern "C" int mt6855_sim_status(mt6855_sim *) { return 1; }
extern "C" unsigned mt6855_sms_generation() { return 0; }
extern "C" int mt6855_sms_pop(uint8_t *, unsigned, unsigned *) { return 1; }
extern "C" int mt6855_sms_send(const uint8_t *, unsigned, int *) { return 1; }
extern "C" int mt6855_voice_calls(mt6855_calls *) { return 1; }
extern "C" int mt6855_voice_control(uint8_t, int) { return 1; }
extern "C" int mt6855_voice_dial(const char *, uint8_t *) { return 1; }
static void mt6855AbmSoftReset() {}

static mt6855::Packet request(mt6855::VoiceQMUX &q, unsigned service, unsigned cid, unsigned id,
    std::initializer_list<uint8_t> tlvs, unsigned expected, unsigned indications = 0) {
	mt6855::Packet in = {}, out[4] = {};
	in.start(service, cid, 0, 9, id);
	in.bytes[3] = 0;
	for (uint8_t v : tlvs) in.bytes[in.size++] = v;
	in.lengths();
	unsigned used = 0;
	assert(q.handle(in.bytes, in.size, out, 4, used));
	assert(used == 1 + indications);
	unsigned header = service ? 13 : 12;
	assert(out[0].bytes[header] == 2 && mt6855::le16(out[0].bytes + header + 5) == expected);
	for (unsigned i = 1; i < used; i++) {
		assert(out[i].bytes[6] == 4 && mt6855::le16(out[i].bytes + 9) == 0x22);
		assert(out[i].bytes[16] == (id == 0x20 ? 2 : 1));
	}
	return out[0];
}

static void clientLifecycle() {
	mt6855::VoiceQMUX a, b;
	auto allocate = [](mt6855::VoiceQMUX &q) { request(q, 0, 0, 0x22, {1,1,0,1}, 0); };
	allocate(a); allocate(a); allocate(b);
	auto start = [](mt6855::VoiceQMUX &q, unsigned cid, unsigned error, unsigned indications = 0) {
		return request(q, 1, cid, 0x20, {0x14,4,0,'t','e','s','t'}, error, indications);
	};
	auto stop = [](mt6855::VoiceQMUX &q, unsigned cid, uint32_t h, unsigned error, unsigned indications = 0) {
		return request(q, 1, cid, 0x21, {1,4,0,uint8_t(h),uint8_t(h >> 8),uint8_t(h >> 16),uint8_t(h >> 24)}, error, indications);
	};
	request(a, 1, 1, 0x20, {0x14,1,0,0}, 1);
	request(a, 1, 1, 0x20, {0x14,1,0,'a',0x14,1,0,'b'}, 1);
	auto created = start(a, 1, 0, 2);
	uint32_t h1 = owner;
	assert(created.size == 27 && mt6855::le16(created.bytes + 23) == (h1 & 0xffff) &&
	    mt6855::le16(created.bytes + 25) == h1 >> 16);
	assert(starts == 1);
	start(a, 1, 0x1a); assert(starts == 1);
	start(a, 2, 0x17);
	stop(a, 2, h1, 9); stop(b, 1, h1, 9);
	stop(a, 1, h1 + 1, 9); stop(a, 1, 0, 9); stop(a, 1, UINT32_MAX, 9);
	request(a, 1, 1, 0x21, {}, 1); request(a, 1, 1, 0x21, {1,2,0,1,0}, 1);
	request(a, 1, 1, 0x21, {1,4,0,0,0,0,0,0x10,1,0,1}, 0x5e);
	request(a, 1, 1, 0x21, {0x10,1,0,0,1,4,0,0,0,0,0}, 9);
	request(a, 1, 1, 0x21, {1,4,0,0,0,0,0,0x10,1,0,0,0x10,1,0,0}, 1);
	assert(stops == 0 && owner == h1);
	stop(a, 1, h1, 0, 2); stop(a, 1, h1, 9);
	assert(!liveIP && stops == 1);
	auto status = request(a, 1, 1, 0x22, {}, 0); assert(status.bytes[23] == 1);
	request(a, 1, 1, 0x2d, {}, 15);
	start(a, 1, 0, 2);
	uint32_t h2 = owner;
	request(a, 0, 0, 0x23, {1,2,0,1,1}, 0); assert(!owner && liveIP);
	allocate(a); stop(a, 1, h2, 9);
	shared = true;
	start(b, 1, 0x1a); stop(b, 1, h2, 9);
	status = request(b, 1, 1, 0x22, {}, 0); assert(status.bytes[23] == 2);
	shared = false;
	start(b, 1, 0, 1);
	uint32_t h3 = owner;
	request(b, 0, 0, 0x27, {}, 0); assert(!owner && liveIP);
	allocate(b); stop(b, 1, h3, 9);
	start(a, 1, 0, 2); h3 = owner;
	a.forgetDataHandles(); stop(a, 1, h3, 9); assert(!owner && liveIP);
	start(b, 1, 0, 1); h3 = owner;
	ambiguousStop = true; stop(b, 1, h3, 3); stop(b, 1, h3, 9);
	assert(stops == 2);
}
int main() {
	transactionReplay();
	unsolicitedLoss();
	clientLifecycle();
	std::puts("WDS factory transaction replay, ownership and QMUX client lifetime passed");
}
extern "C" unsigned mt6855_initial_attach(const char *, unsigned) { __builtin_trap(); }
