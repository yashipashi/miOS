// Offline replay of the Qualcomm WDS attach/profile request wire format.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <string>
#include <mach/mach_time.h>

static uint64_t now = 1;
static uint64_t replayTime() { return now; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *value) { *value = ns; }
#define mach_absolute_time replayTime
#define _KERN_CLOCK_H_
static std::string logText;
static void recordLog(const char *format, ...) {
	char line[512]; va_list args; va_start(args, format);
	vsnprintf(line, sizeof(line), format, args); va_end(args); logText += line;
}
#define IOLog recordLog
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable" // inherited WMS local
#include "../../../kernel/mediatek/common/iokit/Kernel/arm/MT6855VoiceQMUX.h"
#include "../../../kernel/mediatek/common/bsd/dev/mt6855_initial_attach.h"
#pragma clang diagnostic pop
#undef mach_absolute_time

static mt6855_serving sample;
static mt6855_ia_state ia;
static unsigned reads, caps, writes;
static bool voiceBusy, capability = true, failure, reflect = true;
static uint32_t generation = 1;
static bool restartDuringIdle, restartDuringWrite, expireDuringIdle;
static const char *contextReply;
static int auth;
static const char *profile = "+CGDCONT: 0,\"IPV4V6\",\"service.example\",\"\",0,0,0,2,0,0,,0,1,0\r\n";
static int radio(const char *command, char *out, size_t size) {
	if (!strcmp(command,"AT+EMDVER?")) {
		++caps;
		snprintf(out,size,"\r\n+EMDVER: \"Full IA Parameter Supported\",\"%d\"\r\n"
		    "+EMDVER: \"IA MD Preferred APN\",\"1\"\r\nOK\r\n",capability);
	} else if (!strcmp(command,"AT+CGDCONT?;+CGAUTH?")) {
		++reads;
		if (contextReply) { strlcpy(out,contextReply,size); return 0; }
		snprintf(out,size,"\r\n%s+CGAUTH: 0,%d,\"\"\r\nOK\r\n",profile,auth);
	} else {
		assert(!strcmp(command,"AT+EIAAPN=\"service.example\",0,\"IPV4V6\",\"IPV4V6\",1,\"\",\"\""));
		++writes;
		if (restartDuringWrite) ++generation;
		if (failure) return 1;
		if (reflect) auth=1;
		strlcpy(out,"\r\nOK\r\n",size);
	}
	return 0;
}
static unsigned applyAttach(const char *apn, unsigned action, uint32_t epoch, uint64_t deadline) {
	switch (mt6855_ia_apply(&ia,apn,action,radio,[]() {
		if (restartDuringIdle) ++generation;
		if (expireDuringIdle) now+=5000000000;
		return !voiceBusy;
	}, []() {return generation;}, epoch, deadline)) {
	case MT6855_IA_VERIFIED: return 0;
	case MT6855_IA_UNSUPPORTED: return 0x5e;
	case MT6855_IA_BUSY: return 0x17;
	case MT6855_IA_CONTEXT_PENDING: return deadline ? MT6855_ATTACH_PENDING : 0x4a;
	default: return 0x4a;
	}
}
extern "C" unsigned mt6855_initial_attach(const char *apn, unsigned action) {
	return applyAttach(apn,action,generation,0);
}
extern "C" unsigned mt6855_initial_attach_step(const char *apn, uint32_t *epoch, uint64_t deadline, int resume) {
	if (!resume) *epoch=generation;
	return applyAttach(apn,2,*epoch,deadline);
}
extern "C" int mt6855_serving_system(mt6855_serving *s) { *s = sample; return 0; }
static unsigned attachmentReads;
static const char *negotiated = "+EIAATTACH: service.example,2\r\n";
extern "C" int mt6855_at_query(const char *command, char *out, size_t capacity, int quiet) {
	assert(!strcmp(command,"AT+CEREG?;+EIAATTACH") && quiet);
	++attachmentReads;
	snprintf(out,capacity,"\r\n+CEREG: 3,1,\"1234\",\"12345678\",7\r\n%sOK\r\n",negotiated);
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
extern "C" int mt6855_data_connect(const char *, uint32_t *) { std::abort(); }
extern "C" int mt6855_data_owns(uint32_t) { return 0; }
extern "C" void mt6855_data_forget(uint32_t) {}
extern "C" void mt6855_data_settings(uint32_t *, uint32_t[2]) {}
extern "C" unsigned mt6855_data_disconnect(uint32_t) { return 1; }
static void mt6855AbmSoftReset() {}

static mt6855::Packet request(unsigned message) {
	mt6855::Packet p = {};
	p.start(mt6855::svcWDS, 1, 0, 7, message);
	p.bytes[3] = 0;
	return p;
}
static void expectResult(mt6855::VoiceQMUX &driver, const mt6855::Packet &p, unsigned error) {
	mt6855::Packet out = {};
	assert(driver.handle(p.bytes, p.size, out));
	assert(out.size == 20 && out.bytes[13] == 2 && mt6855::le16(out.bytes + 16) == (error != 0));
	assert(mt6855::le16(out.bytes+18) == error);
}
static void result_unknown_profile(mt6855::VoiceQMUX &driver, const mt6855::Packet &p) {
	mt6855::Packet out = {};
	assert(driver.handle(p.bytes, p.size, out));
	assert(out.size == 25 && mt6855::le16(out.bytes+18) == 0x51 && out.bytes[20] == 0xe0 && mt6855::le16(out.bytes+23) == 5);
}
static void expectUnsupported(mt6855::VoiceQMUX &driver, const mt6855::Packet &p) {
	expectResult(driver,p,mt6855::errNotSupported);
}
static mt6855::Packet ordinary(const char *apn, unsigned action) {
	auto p=request(0xc8);
	p.u8(0x11,3); p.str(0x14,apn); p.u8(0x1d,1); p.u8(0x1f,0); p.u8(0x90,0);
	const uint8_t bytes[] = {static_cast<uint8_t>(action),0,0,0}; p.append(0x91,bytes,4);
	return p;
}
static void checkOutstandingAttach() {
	using namespace mt6855;
	VoiceQMUX q;
	q.enableAttachPolling(mt6855_initial_attach_step);
	Packet out[4] = {}, alloc = {}, release = {}, abortRequest = request(2);
	unsigned count=0;
	auto submit = [&](const Packet &p){ assert(q.handle(p.bytes,p.size,out,4,count)); };
	auto poll = [&]{ q.pollInitialAttach(out,4,count); };
	auto complete = [&](unsigned expected, unsigned error) {
		assert(count==expected && le16(out[expected-1].bytes+9)==0xc8);
		assert(out[expected-1].bytes[5]==1 && le16(out[expected-1].bytes+7)==7);
		assert(le16(out[expected-1].bytes+18)==error); count=0;
	};
	alloc.start(0,0,0,1,0x22); alloc.bytes[3]=0; alloc.u8(1,svcWDS);
	release.start(0,0,0,2,0x23); release.bytes[3]=0;
	const uint8_t client[]={svcWDS,1}, target[]={7,0};
	release.append(1,client,2); abortRequest.append(1,target,2);
	put16(abortRequest.bytes+7,9);
	submit(alloc); count=0;
	ia={}; auth=1; reflect=true; failure=false; voiceBusy=false;
	unsigned initialWrites=writes;
	auto apply = ordinary("service.example",2);
	contextReply="\r\nOK\r\n";
	submit(apply); submit(apply); assert(!count && writes==initialWrites);
	auto newer = apply; put16(newer.bytes+7,8);
	submit(newer); assert(count==1 && le16(out[0].bytes+18)==0x17); count=0;
	now+=2000000000; poll(); assert(!count);
	contextReply=nullptr; poll(); complete(1,0);
	poll(); assert(!count && writes==initialWrites+1);
	ia={}; contextReply="\r\nOK\r\n"; submit(apply); assert(!count);
	now+=5000000000; contextReply=nullptr; poll(); complete(1,0x4a);
	assert(writes==initialWrites+1);
	contextReply="\r\nOK\r\n"; submit(apply); assert(!count);
	submit(abortRequest); complete(2,4); contextReply=nullptr; poll(); assert(!count);
	contextReply="\r\nOK\r\n"; submit(apply); assert(!count);
	assert(q.handle(abortRequest.bytes,abortRequest.size,out,1,count) && count==1);
	contextReply=nullptr; count=0; poll(); complete(1,4);
	contextReply="\r\nOK\r\n"; submit(apply); assert(!count);
	submit(request(0)); count=0; contextReply=nullptr; poll(); complete(1,4);
	contextReply="\r\nOK\r\n"; submit(apply); assert(!count);
	submit(release); count=0; submit(alloc); count=0; contextReply=nullptr; poll(); assert(!count);
	contextReply="\r\nOK\r\n"; submit(apply); assert(!count); ++generation;
	contextReply=nullptr; poll(); complete(1,0x4a); assert(writes==initialWrites+1);
	contextReply="\r\nOK\r\n"; submit(apply); assert(!count);
	contextReply=nullptr; voiceBusy=true; poll(); complete(1,0x17);
	voiceBusy=false; assert(writes==initialWrites+1);
	contextReply="\r\nOK\r\n"; submit(apply); assert(!count);
	contextReply=nullptr; expireDuringIdle=true; poll(); complete(1,0x4a);
	expireDuringIdle=false; assert(writes==initialWrites+1);
}
int main() {
	using namespace mt6855;
	VoiceQMUX driver;
	Packet connect = {}, allocated = {};
	connect.start(0,0,0,1,0x22); connect.bytes[3]=0; connect.u8(1,svcWDS);
	assert(driver.handle(connect.bytes,connect.size,allocated));
	traceFrames = true;
	Packet attach = request(0xc8);
	attach.str(0x14, "confidential.example"); attach.str(0x1c, "secret-password");
	attach.u8(0x11,3); attach.u8(0x1d,0); attach.u8(0x1f,1); attach.u8(0x90,1);
	const uint8_t action[] = {2,0,0,0}; attach.append(0x91,action,4);
	expectUnsupported(driver, attach);
	assert(logText.find("pdp=3 authPref=0 pco=1 append=1 action=2") != std::string::npos);
	Packet modify = request(0x28);
	const uint8_t ident[] = {1,18}; modify.append(1,ident,2);
	modify.str(0xa1,"confidential.example"); modify.u8(0xa2,2); modify.u8(0xa3,1); modify.u8(0xa8,3);
	modify.str(0xf0,"opaque-value");
	result_unknown_profile(driver, modify); // 3GPP2 profiles are stored now; index 18 was never created
	assert(logText.find("family=1 index=18 pdn3gpp2=2 pcscf3gpp2=1 rat3gpp2=3") != std::string::npos);
	assert(logText.find("auth3gpp2=-1 append3gpp2=-1") != std::string::npos);
	assert(logText.find("confidential") == std::string::npos && logText.find("secret-password") == std::string::npos);
	assert(logText.find("opaque-value") == std::string::npos && logText.find("qmi: >") == std::string::npos);
	Packet missing = request(0x28), result = {};
	const uint8_t absent[] = {1,255};
	missing.append(1,absent,2); missing.str(0xa1,"confidential.example");
	missing.u8(0x9a,1); missing.u8(0xf0,0);
	assert(driver.handle(missing.bytes,missing.size,result));
	assert(logText.find("auth3gpp2=1 append3gpp2=0") != std::string::npos);
	assert(result.size == 25 && result.bytes[16] == 1 && le16(result.bytes+18) == 0x51);
	assert(result.bytes[20] == 0xe0 && le16(result.bytes+21) == 2 && le16(result.bytes+23) == 5);
	Packet ehrpd = request(0x28);
	ehrpd.u8(0xa8,2); ehrpd.append(1,absent,2); ehrpd.str(0xa1,"service.example");
	ehrpd.u8(0xa2,2); ehrpd.u8(0xa3,0); ehrpd.u8(0x9a,1); ehrpd.u8(0xf0,0);
	expectResult(driver,ehrpd,0);
	ehrpd.bytes[ehrpd.size-1] = 1;
	for (unsigned i=1;i<8;i++) expectResult(driver,ehrpd,0);
	expectResult(driver,ehrpd,errInternal); // bounded fallback list, no radio operations
	ehrpd.bytes[ehrpd.size-1] = 0;
	expectResult(driver,ehrpd,0); // replacing a full list frees its old entries
	auto invalidFallback = ehrpd; invalidFallback.str(0xa1,"duplicate.example");
	expectResult(driver,invalidFallback,errMalformed);
	invalidFallback = ehrpd; invalidFallback.str(0x9b,"unhandled-credential");
	expectUnsupported(driver,invalidFallback);
	invalidFallback = ehrpd; invalidFallback.bytes[invalidFallback.size-9] = 2; // invalid P-CSCF Boolean
	expectResult(driver,invalidFallback,errInvalidArg);
	ehrpd.bytes[ehrpd.size-1] = 2;
	expectResult(driver,ehrpd,errInvalidArg);
	ehrpd.u8(0xf0,0);
	expectResult(driver,ehrpd,errMalformed);
	missing.bytes[16] = 0; // the same number in the 3GPP family is a distinct address: no such profile
	result = {}; assert(driver.handle(missing.bytes,missing.size,result));
	assert(result.size == 25 && le16(result.bytes+18) == 0x51 && result.bytes[20] == 0xe0 && le16(result.bytes+23) == 5);
	expectResult(driver,request(0x28),errMalformed);
	Packet malformedId = request(0x28); malformedId.u8(1,1);
	expectResult(driver,malformedId,errMalformed);
	Packet del = request(0xcd);
	Packet mip = request(0x3e); mip.u8(1,0);
	expectResult(driver,mip,errDeviceUnsupported);
	const uint8_t mask[] = {1,0,0,0,0,0,0,0};
	del.append(1,mask,8); del.append(0x10,mask,8); del.append(0x11,mask,8);
	expectUnsupported(driver,del); assert(!reads && !writes);
	logText.clear();
	const uint8_t malformed[] = {0,0,0,1}; Packet invalid = request(0xc8);
	invalid.u8(0x11,3); invalid.u8(0x11,0); invalid.append(0x91,malformed,4);
	expectUnsupported(driver, invalid); assert(logText.find("pdp=-1 authPref=-1 pco=-1 append=-1 action=-1") != std::string::npos);
	for (unsigned n=0; n<16; n++) expectUnsupported(driver, attach);
	logText.clear(); expectUnsupported(driver, attach); assert(logText.empty());
	auto keep=ordinary("service.example",1), apply=ordinary("service.example",2);
	expectUnsupported(driver,keep);
	expectUnsupported(driver,ordinary("service.example",0));
	expectUnsupported(driver,ordinary("IMS",2));
	expectUnsupported(driver,ordinary("injected\",1",2));
	auto unknown=apply; unknown.u8(0x92,0); expectUnsupported(driver,unknown);
	auto duplicate=apply; duplicate.u8(0x1f,0); expectResult(driver,duplicate,errMalformed);
	assert(!reads && !caps && !writes);
	const char *waiting[] = {
		"\r\nOK\r\n", "+CGAUTH: 0,1\r\nOK\r\n",
		"+CGDCONT: 0,\"IPV4V6\",\"service.example\",\"\",0,0,0,2,0,0\r\nOK\r\n",
		"+CGDCONT: 1,\"IPV4V6\",\"other.example\"\r\n+CGAUTH: 1,1,\"other\"\r\nOK\r\n"
	};
	for (const char *r : waiting) {
		contextReply = r;
		expectResult(driver,apply,0x4a);
		assert(!caps && !writes && !ia.submitted[0]);
	}
	const char *conflicts[] = {
		"+CGDCONT: 0,\"IPV4V6\",\"other.example\",\"\",0,0,0,2,0,0\r\nOK\r\n",
		"+CGAUTH: 0,1,\"protected-user\"\r\nOK\r\n", "+CGAUTH: 00,1\r\nOK\r\n"
	};
	for (const char *r : conflicts) {
		contextReply = r;
		expectUnsupported(driver,apply);
		assert(!caps && !writes && !ia.submitted[0]);
	}
	contextReply = nullptr;
	unsigned initialReads = reads;
	expectUnsupported(driver,ordinary("other.example",2)); assert(reads==initialReads+1 && !writes);
	capability=false; expectUnsupported(driver,apply); assert(caps==1 && !writes);
	capability=true; voiceBusy=true; expectResult(driver,apply,0x17); assert(caps==2 && !writes);
	voiceBusy=false; expectResult(driver,apply,0); assert(auth==1 && writes==1);
	expectResult(driver,keep,0); expectResult(driver,apply,0); assert(writes==1);
	auth=0; expectResult(driver,keep,0x4a); expectResult(driver,apply,0x4a); assert(writes==1);
	ia={}; reflect=false; expectResult(driver,apply,0x4a); expectResult(driver,apply,0x4a); assert(writes==2);
	// A later successful read may confirm an acknowledged write without resubmission.
	auth=1; expectResult(driver,keep,0); assert(ia.acknowledged && writes==2);
	ia={}; failure=true; expectResult(driver,apply,0x4a); expectResult(driver,apply,0x4a); assert(writes==3);
	// A matching runtime PAP row cannot prove that a timed-out setter supplied the roaming profile.
	auth=1; failure=false; reflect=true;
	expectResult(driver,keep,0x4a); expectResult(driver,apply,0x4a); assert(writes==3 && !ia.acknowledged);
	++generation;
	expectUnsupported(driver,keep); assert(!ia.submitted[0] && writes==3);
	restartDuringIdle=true; expectResult(driver,apply,0x4a); assert(writes==3);
	restartDuringIdle=false; restartDuringWrite=true;
	expectResult(driver,apply,0x4a); assert(writes==4 && !ia.acknowledged);
	restartDuringWrite=false; expectUnsupported(driver,keep);
	expectResult(driver,apply,0); assert(writes==5 && ia.acknowledged);
	expectResult(driver,keep,0); assert(writes==5);
	++generation; expectUnsupported(driver,keep); assert(writes==5 && !ia.acknowledged);
	assert(logText.find("service.example")==std::string::npos);
	const char *bad[] = {
		"+CGDCONT: 0,\"IPV4V6\",\"service.example\",\"\",0,0,0,2,1,0\r\n+CGAUTH: 0,1\r\nOK\r\n",
		"+CGDCONT: 0,\"IPV4V6\",\"service.example\",\"\",0,0,0,2,0,1\r\n+CGAUTH: 0,1\r\nOK\r\n",
		"+CGDCONT: 1,\"IPV4V6\",\"service.example\",\"\",0,0,0,2,0,0\r\n+CGAUTH: 0,1\r\nOK\r\n",
		"+CGDCONT: 0,\"IPV4V6\",\"service.example\",\"\",0,0,0,2,0,0\r\n+CGAUTH: 0,1,\"user\"\r\nOK\r\n",
		"+CGDCONT: 0,\"IPV4V6\",\"service.example\",\"\",0,0,0,2,0,0\r\n+CGAUTH: 0,1\r\n+CGAUTH: 0,0\r\nOK\r\n"
	};
	for (const char *r:bad) assert(mt6855_ia_current(r,"service.example")<0);
	Packet indication = {};
	unsigned used = 0;
	auto poll = [&] { assert(driver.pollNetwork(&indication,1,used)); };
	Packet registration = request(0x03); registration.u8(0x12,1);
	expectResult(driver,registration,0);
	poll(); assert(!attachmentReads && !used); // extended IP config is not an attach subscription
	registration.u8(0x22,1); expectResult(driver,registration,0);
	poll(); assert(used==1 && attachmentReads==1);
	assert(indication.bytes[6]==4 && le16(indication.bytes+9)==0xc6);
	assert(indication.bytes[13]==1 && indication.bytes[16]==1 && indication.bytes[17]==0x10);
	assert(indication.bytes[indication.size-4]==0x11 && indication.bytes[indication.size-1]==2);
	used=0;
	for (int i=0;i<20;i++) poll();
	assert(!used && attachmentReads==2);
	negotiated="+EIAATTACH:\r\n";
	for (int i=0;i<20;i++) poll();
	assert(used==1 && indication.size==17 && indication.bytes[16]==0);
	auto off=request(0x03); off.u8(0x22,0); expectResult(driver,off,0);
	driver.discardInactiveStatus(&indication,used); assert(!used);
	unsigned before=attachmentReads;
	for (int i=0;i<21;i++) poll();
	assert(attachmentReads==before && !used);
	checkOutstandingAttach();
	puts("WDS profiles, cold attach transactions, cancellation, physical resets and privacy passed");
}
