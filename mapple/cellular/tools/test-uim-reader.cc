// Offline QMUX replay. File bodies and card identifiers are never taken from a subscriber.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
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
extern "C" int mt6855_serving_system(mt6855_serving *s) { *s = sample; return 0; }
struct Exchange { std::string command, reply; };
static std::vector<Exchange> exchanges;
static size_t step;
extern "C" int mt6855_at_query(const char *command, char *out, size_t cap, int quiet) {
	assert(quiet && step < exchanges.size());
	const Exchange &e = exchanges[step++];
	assert(e.command == command && e.reply.size() < cap);
	memcpy(out, e.reply.c_str(), e.reply.size() + 1);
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

static mt6855::Packet query(mt6855::VoiceQMUX &driver, unsigned id, unsigned fid, unsigned offset, unsigned length,
    std::vector<Exchange> replies, unsigned error, int sw)
{
	mt6855::Packet request = {}, response = {};
	request.start(mt6855::svcUIM, 1, 0, 1, id);
	request.bytes[3] = 0;
	uint8_t session[] = {0, 0}, file[] = {uint8_t(fid), uint8_t(fid >> 8), 0};
	uint8_t info[4]; mt6855::put16(info, offset); mt6855::put16(info + 2, length);
	request.append(1,session,sizeof(session)); request.append(2,file,sizeof(file));
	if (id != 0x24) request.append(3,info,sizeof(info));
	exchanges = std::move(replies); step = 0;
	assert(driver.handle(request.bytes, request.size, response) && step == exchanges.size());
	const uint8_t *result = tlv(response, 2, 4), *status = tlv(response, 0x10, 2);
	assert(result && mt6855::le16(result) == !!error && mt6855::le16(result+2) == error);
	assert(sw < 0 ? !status : status && (status[0] << 8 | status[1]) == sw);
	if (error) assert(!tlv(response, 0x11, 0));
	return response;
}
static std::string fcp(const std::string &body, unsigned sw1 = 144, unsigned sw2 = 0, bool longForm = false)
{
	char prefix[48]; snprintf(prefix,sizeof(prefix),"+CRSM: %u,%u,\"62%s%02x",sw1,sw2,longForm ? "81" : "",unsigned(body.size()/2));
	return prefix + body + "\"\r\n";
}
int main()
{
	mt6855::VoiceQMUX driver;
	mt6855::Packet connect = {}, allocated = {};
	connect.start(0,0,0,1,0x22); connect.bytes[3]=0; connect.u8(1,mt6855::svcUIM);
	assert(driver.handle(connect.bytes,connect.size,allocated));
	const char *get = "AT+CRSM=192,28589,0,0,0", *read = "AT+CRSM=176,28589,0,0,4";
	// Physical Magenta EF.AD returned 9000 and a 30-byte FCP with descriptor
	// 41 21, size 00 04, and FID 6F AD. All other fields below are synthetic.
	const std::string ef = "8202412183026fada506c104000000008a01058b032f060180020004";
	using namespace mt6855;
	Packet actual = query(driver,0x24,0x6fad,0,0,{{get,fcp(ef)}},0,0x9000);
	const uint8_t *attributes = tlv(actual,0x11,26+30);
	assert(attributes && le16(attributes)==4 && le16(attributes+2)==0x6fad && attributes[4]==0 && le16(attributes+24)==30);
	Packet r = query(driver,0x20,0x6fad,0,0,{{get,fcp(ef,145,22)},{read,"+CRSM: 145,37,\"10203040\""}},0,0x9125);
	const uint8_t *bytes = tlv(r,0x11,6); assert(bytes && le16(bytes)==4 && bytes[2]==0x10 && bytes[5]==0x40);
	for (const char *bad : {"+CRSM: 144,0,\"ABC\"", "+CRSM: 144,0,\"1020304050\"", "+CRSM: 144,0,\"10\"", "+CRSM: 144,0,\"1234", "+CRSM: 144,0,\"12345678\"junk"})
		query(driver,0x20,0x6fad,0,4,{{read,bad}},errInternal,0x9000);
	query(driver,0x20,0x6fad,0,4,{{read,"+CRSM: 144,1"}},errSimFile,0x9001);
	query(driver,0x20,0x6fad,0,4,{{read,"+CRSM: 146,64"}},errSimFile,0x9240);
	query(driver,0x20,0x6fad,0,0,{{get,"+CRSM: 106,130"}},errSimFile,0x6a82);
	query(driver,0x20,0x6fad,0,4,{{read,"+CRSM: 144,0,\""+std::string(514,'A')+"\""}},errInternal,0x9000);
	query(driver,0x20,0x6fad,0,4,{{read,"+CRSM: 400,0,\"12345678\""}},errInternal,-1);
	query(driver,0x20,0x6fad,0x7fff,2,{},errInvalidArg,-1);
	query(driver,0x21,0x6fad,256,1,{},errInvalidArg,-1);
	query(driver,0x20,0x6fad,0,601,{},errInvalidArg,-1);
	query(driver,0x20,0x6fad,0,256,{{"AT+CRSM=176,28589,0,0,255","+CRSM: 144,0,\""+std::string(510,'0')+"\""},
	    {"AT+CRSM=176,28589,0,255,1","+CRSM: 98,130,\"\""}},errSimFile,0x6282);
	const std::string df = "8202782183027f10810200c8";
	r=query(driver,0x24,0x7f10,0,0,{{"AT+CRSM=192,32528,0,0,0",fcp(df)}},0,0x9000);
	bytes=tlv(r,0x11,26+2+df.size()/2);assert(bytes && bytes[4]==3 && le16(bytes)==200);
	std::string longEF = ef + "9f33020000a56f" + std::string(222,'0');
	r=query(driver,0x24,0x6fad,0,0,{{get,fcp(longEF,145,17,true)}},0,0x9111);
	bytes=tlv(r,0x11,26+3+longEF.size()/2);assert(bytes && bytes[4]==0 && le16(bytes)==4);
	for (const char *bad : {"62068202412183", "620082024121", "62800000", "620482024121", "620c8202792183026fad80020004", "620c8202412183026f0780020004", "620c8202412183026fad80030004"})
		query(driver,0x24,0x6fad,0,0,{{get,std::string("+CRSM: 144,0,\"")+bad+"\""}},errInternal,0x9000);
	const std::string record="8205422100030283022f0080020006";
	unsigned width, count; assert(mt6855_sim_dir_size(fcp(record,145,48).c_str(),&width,&count) && width==3 && count==2);
	r=query(driver,0x21,0x2f00,2,0,{{"AT+CRSM=192,12032,0,0,0",fcp(record)}, {"AT+CRSM=178,12032,2,4,3","+CRSM: 144,0,102030\r\n"}},0,0x9000);
	assert(tlv(r,0x11,5));
	puts("UIM file attributes, bounded reads, card status and directory geometry passed");
}
extern "C" unsigned mt6855_initial_attach(const char *, unsigned) { __builtin_trap(); }
