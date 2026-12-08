// clang++ -std=c++17 -idirafter ../../../kernel/mediatek/common/osfmk test-bsp-settings.cc
#include <cassert>
#include <unistd.h>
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
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *value) { // host Mach ticks, as the kernel's
	mach_timebase_info_data_t tb; mach_timebase_info(&tb); *value = ns * tb.denom / tb.numer;
}
#define _KERN_CLOCK_H_
#define IOLog recordLog
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable" // inherited WMS local
#include "../../../kernel/mediatek/common/iokit/Kernel/arm/MT6855VoiceQMUX.h"
#pragma clang diagnostic pop

// All identity data below is synthetic. No handset or subscriber data is used.
static bool identityAvailable = true, inService = true;
extern "C" int mt6855_at_query(const char *command, char *out, size_t capacity, int) {
 const char *reply = nullptr;
 if (!strcmp(command,"AT+COPS=3,2;+COPS?;+COPS=3,0;+COPS?"))
  reply="+COPS: 0,2,\"00101\",7\r\n+COPS: 0,0,\"Test Network\",7\r\nOK\r\n";
 else if (!strcmp(command,"AT+CESQ")) reply="+CESQ: 99,99,255,255,20,60\r\nOK\r\n";
 else if (!strcmp(command,"AT+CIMI")) reply=identityAvailable ? "001010123456789\r\nOK\r\n" : nullptr;
 else if (!strcmp(command,"AT+CRSM=176,12258,0,0,10"))
  reply=identityAvailable ? "+CRSM: 144,0,\"981001214365870921F3\"\r\nOK\r\n" : nullptr;
 else std::abort();
 if (!reply) return 1;
 strlcpy(out,reply,capacity); return 0;
}
extern "C" int mt6855_serving_system(mt6855_serving *s) {
 *s={}; s->registration=inService ? 1 : 2; s->cs_attach=1; s->ps_attach=1; s->radio=8; s->serving_state=1; return 0;
}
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
static const uint8_t *tlv(const Packet &p, unsigned tag, unsigned length) {
 for (unsigned off=13; off+3<=p.size; off+=3+le16(p.bytes+off+1)) {
  if (p.bytes[off]==tag) { assert(le16(p.bytes+off+1)==length); return p.bytes+off+3; }
 }
 return nullptr;
}
int main() {
 VoiceQMUX q; Packet allocate={}, request={}, result={}, out[2]={}; unsigned used=0;
 allocate.start(0,0,0,1,0x22); allocate.bytes[3]=0; allocate.u8(1,svcBSP);
 assert(q.handle(allocate.bytes,allocate.size,result));
 request.start(svcBSP,1,0,2,0xb00c); request.bytes[3]=0;
 assert(q.handle(request.bytes,request.size,result));
 assert(q.pollActivation(out,2,used) && used==1);
 assert(out[0].bytes[4]==svcBSP && out[0].bytes[5]==1 && out[0].bytes[6]==4);
 assert(le16(out[0].bytes+9)==0xb00c);
 const uint8_t expectedIccid[]={0x89,0x01,0x10,0x12,0x34,0x56,0x78,0x90,0x12,0x3f};
 const uint8_t expectedImsi[]={0x00,0x10,0x10,0x12,0x34,0x56,0x78,0x9f};
 assert(!memcmp(tlv(out[0],0x42,10),expectedIccid,10));
 assert(!memcmp(tlv(out[0],0x43,8),expectedImsi,8));
 // Decode the fixed-width high-nibble-first array as the donor driver does.
 char digits[17]={}; const uint8_t *imsi=tlv(out[0],0x43,8);
 for (unsigned i=0;i<15;i++) digits[i]='0'+((imsi[i/2]>>(i%2 ? 0 : 4))&15);
 assert(!strcmp(digits,"001010123456789"));
 assert(logText.find(digits)==std::string::npos && logText.find("890110")==std::string::npos);
 used=0; assert(q.pollActivation(out,2,used) && !used);
 identityAvailable=false;
 assert(q.handle(request.bytes,request.size,result));
 assert(q.pollActivation(out,2,used) && used==1);
 assert(!tlv(out[0],0x42,10) && !tlv(out[0],0x43,8));
 // Late SIM: at the 45 s mark the indication goes out without identity (CommCenter then turns the radio on);
 // it is repeated once, with the identity, as soon as the IMSI is readable, and not again.
 inService=false; identityAvailable=false;
 usleep(2100000); // readNet() shares one network sample per 2 s
 assert(q.handle(request.bytes,request.size,result));
 unsigned polls=0; used=0;
 while (!used && polls<400) { assert(q.pollActivation(out,2,used)); polls++; }
 assert(used==1 && polls>=180 && polls<190 && !tlv(out[0],0x43,8));
 for (unsigned i=0;i<40;i++) { used=0; assert(q.pollActivation(out,2,used) && !used); } // no identity: no repeat
 identityAvailable=true;
 used=0; for (unsigned i=0;i<8 && !used;i++) assert(q.pollActivation(out,2,used));
 assert(used==1 && tlv(out[0],0x43,8) && !memcmp(tlv(out[0],0x43,8),expectedImsi,8));
 for (unsigned i=0;i<40;i++) { used=0; assert(q.pollActivation(out,2,used) && !used); } // exactly one repeat
 puts("BSP activation fixed-width identities, one-shot delivery, late SIM identity repeat and privacy passed");
}
