// clang++ -std=c++17 -idirafter ../../../kernel/mediatek/common/osfmk test-nas-registration.cc
// Offline replay: all modem input comes from fixtures. No device or network access.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mach/mach_time.h>

static uint64_t now = 1;
static uint64_t replayTime() { return now; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *value) { *value = ns; }
#define mach_absolute_time replayTime
#define _KERN_CLOCK_H_
#define IOLog(...) do { if (false) std::printf(__VA_ARGS__); } while (0)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable" // inherited WMS local
#include "../../../kernel/mediatek/common/iokit/Kernel/arm/MT6855VoiceQMUX.h"
#pragma clang diagnostic pop
#undef mach_absolute_time

static mt6855_serving sample;
static const char *operatorReply;
static const char *bandReply;
static const char *imeiReply;
extern "C" int mt6855_serving_system(mt6855_serving *s) { *s = sample; return 0; }
extern "C" int mt6855_at_query(const char *command, char *out, size_t size, int quiet) {
	if (!strcmp(command,"AT+CESQ")) return 1;
	if (!strcmp(command,"AT+CGSN")) {
		assert(quiet);
		if (!imeiReply) return 1;
		strlcpy(out,imeiReply,size);
		return 0;
	}
	if (!strcmp(command,"AT+EPBSEH=?")) {
		assert(quiet);
		if (!bandReply) return 1;
		strlcpy(out,bandReply,size);
		return 0;
	}
	assert(!strcmp(command,"AT+COPS=3,2;+COPS?;+COPS=3,0;+COPS?") && quiet);
	if (!operatorReply) return 1;
	strlcpy(out,operatorReply,size);
	return 0;
}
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

static const uint8_t *tlv(const mt6855::Packet &p, unsigned tag, unsigned length)
{
	for (unsigned off = 13; off < p.size;) {
		assert(p.size - off >= 3);
		unsigned size = mt6855::le16(p.bytes + off + 1);
		assert(size <= p.size - off - 3);
		if (p.bytes[off] == tag) {
			assert(size == length);
			return p.bytes + off + 3;
		}
		off += size + 3;
	}
	return nullptr;
}

static mt6855::Packet query(mt6855::VoiceQMUX &q, unsigned service, unsigned id)
{
	mt6855::Packet in = {}, out = {};
	in.start(service, service ? 1 : 0, 0, 1, id);
	in.bytes[3] = 0;
	if (!service) in.u8(1, mt6855::svcNAS);
	if (service && id == 3) { in.u8(0x13, 1); in.u8(0x18, 1); }
	assert(q.handle(in.bytes, in.size, out));
	assert(out.size >= 19 && out.bytes[service ? 16 : 15] == 0);
	return out;
}

static void checkRadioInterfaces()
{
	using namespace mt6855;
	VoiceQMUX q;
	const unsigned services[] = {svcDMS, svcNAS};
	for (unsigned svc : services) {
		Packet alloc = {}, request = {}, result = {};
		alloc.start(0,0,0,1,0x22); alloc.bytes[3] = 0; alloc.u8(1,svc);
		assert(q.handle(alloc.bytes,alloc.size,result));
		auto get = [&](unsigned id) {
			request.start(svc,1,0,2,id); request.bytes[3] = 0;
			assert(q.handle(request.bytes,request.size,result));
			return le16(result.bytes+18);
		};
		if (svc == svcDMS) {
			assert(!get(0x20));
			const uint8_t radios[] = {4,4,5,8,10}; // Count, GSM, UMTS, LTE, NR
			assert(!memcmp(tlv(result,1,15)+10,radios,sizeof(radios)));
			imeiReply = "\r\n123456789012345\r\nOK\r\n"; // synthetic fixture
			assert(!get(0x25) && result.size==38);
			assert(!memcmp(tlv(result,0x11,15),"123456789012345",15) && !tlv(result,0x10,1));
			imeiReply = nullptr;
			assert(get(0x25)==errInternal && result.size==20);
			assert(get(0x53)==errDeviceUnsupported && result.size==20);
		} else {
			assert(!get(0x34) && le16(tlv(result,0x11,2))==0x5c);
			assert(get(0x2c)==errDeviceUnsupported && result.size==20);
		}
	}
}

static void checkBands()
{
	using namespace mt6855;
	VoiceQMUX q; Packet allocate = {}, request = {}, result = {};
	allocate.start(0,0,0,1,0x22); allocate.bytes[3] = 0; allocate.u8(1,svcDMS);
	assert(q.handle(allocate.bytes,allocate.size,result));
	request.start(svcDMS,1,0,2,0x45); request.bytes[3] = 0;
	auto get = [&] { assert(q.handle(request.bytes,request.size,result)); };
	bandReply = "\r\n+EPBSEH: \"0000009a\",\"0000009b\",\"330938DF000081E000000042\",\"330028520000810000003062\"\r\nOK\r\n";
	get(); assert(le16(result.bytes+18)==0);
	const unsigned lte[] = {1,2,3,4,5,7,8,12,13,14,17,20,25,26,29,30,38,39,40,41,48,66,71};
	const unsigned nr[] = {2,5,7,12,14,25,26,29,30,41,48,66,70,71,77,78};
	auto checkList = [&](unsigned tag, const unsigned *bands, unsigned n) {
		const uint8_t *p = tlv(result,tag,2+2*n);
		assert(p && le16(p)==n);
		for (unsigned i=0; i<n; ++i) assert(le16(p+2+2*i)==bands[i]);
	};
	checkList(0x12,lte,sizeof(lte)/sizeof(lte[0]));
	checkList(0x13,nr,sizeof(nr)/sizeof(nr[0]));
	const uint8_t expectLegacy[] = {0x80,0x01,0xe8,0x06,0,0,0x02,0};
	const uint8_t expectLte[] = {0xdf,0x38,0x09,0x33,0xe0,0x01,0,0};
	assert(!memcmp(tlv(result,1,8),expectLegacy,8) && !memcmp(tlv(result,0x10,8),expectLte,8));
	const char *invalid[] = {nullptr, "OK\r\n", "+EPBSEH: \"0000000G\",\"00000001\",\"00000001\",\"00000001\"\r\nOK\r\n",
	    "+EPBSEH: \"00000001\",\"00000001\",\"00000001\",\"00000001\"\r\nERROR\r\n",
	    "+EPBSEH: \"1\",\"00000001\",\"00000001\",\"00000001\"\r\nOK\r\n"};
	for (const char *s : invalid) { bandReply = s; get(); assert(result.size==20 && le16(result.bytes+18)==errInternal); }
}

static void checkServing(const mt6855::Packet &p, int indicator, unsigned radio)
{
	const uint8_t *serving = tlv(p, 1, radio ? 6 : 5);
	assert(serving && serving[4] == !!radio && (!radio || serving[5] == radio));
	const uint8_t *value = tlv(p, 0x10, 1);
	if (indicator < 0) assert(!value);
	else assert(value && *value == indicator);
}

static void checkSystems(const mt6855::Packet &p, int lteRoaming, int nrRoaming, bool ind)
{
	assert(!tlv(p, 0x10, 2) && !tlv(p, 0x11, 2)); // devonn only supplies 3GPP radio status
	const uint8_t *lte = tlv(p, 0x19, 29);
	const uint8_t *nr = tlv(p, ind ? 0x4d : 0x4b, 29);
	const uint8_t *nrService = tlv(p, ind ? 0x4c : 0x4a, 3);
	if (lteRoaming < 0) assert(!lte);
	else assert(lte && lte[4] == 1 && lte[5] == lteRoaming);
	if (nrRoaming < 0) assert(!nr && !nrService);
	else assert(nr && nr[4] == 1 && nr[5] == nrRoaming && nrService && nrService[0] == 2);
}

static void replay(const char *csReply, const char *epsReply, const char *nrReply, int mode,
    unsigned nrState, int primaryIndicator, unsigned radio, int lteRoaming, int nrRoaming)
{
	mt6855_registration cs = {-1,-1}, eps = {-1,-1};
	mt6855_registration_reply(csReply, "+CREG:", &cs);
	mt6855_registration_reply(epsReply, "+CEREG:", &eps);
	sample = {};
	int reportedMode;
	sample.nr_state = mt6855_nr_registration_reply(nrReply, &reportedMode);
	assert(reportedMode == mode && sample.nr_state == nrState);
	assert(mt6855_set_serving_registration(&sample, &cs, &eps));
	now += 3000000000ULL; // expire the production network sample cache
	mt6855::VoiceQMUX q;
	query(q, 0, 0x22);
	checkServing(query(q, 3, 0x24), primaryIndicator, radio);
	checkSystems(query(q, 3, 0x4d), lteRoaming, nrRoaming, false);
	query(q, 3, 3);
	mt6855::Packet indications[2] = {};
	unsigned used = 0;
	assert(q.pollNetwork(indications, 2, used) && used == 2);
	assert(mt6855::le16(indications[0].bytes + 9) == 0x4e);
	assert(mt6855::le16(indications[1].bytes + 9) == 0x24);
	checkSystems(indications[0], lteRoaming, nrRoaming, true);
	checkServing(indications[1], primaryIndicator, radio);
}

static void checkPlmn(const char *response, const char *mnc)
{
	operatorReply = response;
	now += 3000000000ULL;
	mt6855_registration cs = {1,7}, eps = {1,7};
	sample = {};
	assert(mt6855_set_serving_registration(&sample,&cs,&eps));
	mt6855::VoiceQMUX q;
	query(q,0,0x22);
	auto serving = query(q,3,0x24);
	auto info = query(q,3,0x4d);
	query(q,3,3);
	mt6855::Packet indications[2] = {};
	unsigned used = 0;
	assert(q.pollNetwork(indications,2,used) && used==2);
	auto verify = [&](const mt6855::Packet &system, const mt6855::Packet &network, bool ind) {
		const uint8_t *lte = tlv(system,0x19,29);
		assert(lte && lte[19]==(mnc!=nullptr));
		const uint8_t *plmn = tlv(network,0x12,5);
		const uint8_t *pcs = tlv(network,ind ? 0x29 : 0x27,5);
		if (!mnc) { assert(!plmn && !pcs); return; }
		assert(plmn && pcs && !memcmp(plmn,pcs,4));
		assert(mt6855::le16(pcs)==1 && mt6855::le16(pcs+2)==1 && pcs[4]==(strlen(mnc)==3));
		assert(!memcmp(lte+20,"001",3) && !memcmp(lte+23,mnc,strlen(mnc)));
		if (strlen(mnc)==2) assert(lte[25]==0xff);
	};
	verify(info,serving,false);
	verify(indications[0],indications[1],true);
}

int main()
{
	checkBands();
	checkRadioInterfaces();
	checkPlmn("\r\n+COPS: 0,2,\"00101\",7\r\n+COPS: 0,0,\"Test Operator\",7\r\nOK\r\n","01");
	checkPlmn("\r\n+COPS: 0,2,\"001001\",7\r\n+COPS: 0,0,\"Test Operator\",7\r\nOK\r\n","001");
	checkPlmn("\r\n+COPS: 0,2,\"00101X\",7\r\n+COPS: 0,0,\"00101\",7\r\nOK\r\n",nullptr);
	checkPlmn("\r\n+COPS: 0,2,\"0010010\",7\r\nOK\r\n",nullptr);
	operatorReply = nullptr;
	const char *home = "+CEREG: 2,1,\"1234\",\"1234ABCD\",7\r\nOK\r\n";
	const char *roaming = "+CEREG: 2,5,\"1234\",\"1234ABCD\",7\r\nOK\r\n";
	const char *csHome = "+CREG: 1,1\r\nOK\r\n";
	// Physical cell24 reporting modes. TAC and CI are replaced with test values.
	replay(csHome,home,"+C5GREG: 0\r\nOK\r\n",0,0,1,8,0,-1);
	replay(csHome,home,"+C5GREG: 1,1\r\nOK\r\n",1,0,1,8,0,-1);
	replay(csHome,home,"+C5GREG: 2,1,\"1234\",\"1234ABCD\",7\r\nOK\r\n",2,0,1,8,0,-1);
	replay(csHome,roaming,"+C5GREG: 2,5,,,7\r\n",2,0,0,8,1,-1);
	replay(csHome,roaming,"+C5GREG: 1,5\r\n",1,0,0,8,1,-1);
	replay("",home,"+C5GREG: 2,1,,,10\r\n",2,0,1,8,0,-1);
	replay("",home,"+C5GREG: 2,1,,,12\r\n",2,0,1,8,0,-1);
	replay("",home,"+C5GREG: 2,1,,,13\r\n",2,0,1,8,0,-1);
	replay("",home,"+C5GREG: 2,1,,,11junk\r\n",2,0,1,8,0,-1);
	replay("",home,"+C5GREG: 1\r\n",-1,0,1,8,0,-1);
	replay("","","+C5GREG: 2,1,,,11,0\r\n",2,1,1,12,-1,0);
	replay("","","+C5GREG: 1,\"1234\",\"1234ABCD\",7\r\n+C5GREG: 2,5,,,11\r\n",2,5,0,12,-1,1);
	replay("",home,"+C5GREG: 2,5,,,11\r\n",2,5,1,8,0,1);
	replay("","+CEREG: 2,2\r\n","+C5GREG: 2,3,,,11\r\n",2,0,-1,0,-1,-1);
	replay("","+CEREG: 2,2\r\n","+C5GREG: 2,8,,,11\r\n",2,0,-1,0,-1,-1);
	std::puts("15 NAS registration replays passed, including serving and system queries and indications");
}
extern "C" unsigned mt6855_initial_attach(const char *, unsigned) { __builtin_trap(); }
