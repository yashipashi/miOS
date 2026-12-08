/* Driver interface used by the donor telephony stack. Only the matching
 * MediaTek nub can instantiate it. Power and reset come from the live SPM. */
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <sys/errno.h>
#include <sys/proc.h>

extern "C" void mt6855_md_power_status(bool *powered, bool *reset);
extern "C" int mt6855_md_request_power(bool on, bool cycle);

/* The transport uses raw IP on pdp_ip0. Report that framing to the
 * system's ApplePDPHelper interface. */
class AppleIPAppender : public IOService {
	OSDeclareDefaultStructors(AppleIPAppender);
};
OSDefineMetaClassAndStructors(AppleIPAppender, IOService);

static volatile uint32_t settling; /* ABM manager start: report reset until the modem is up */

static bool telephonyClient(task_t task)
{
	OSObject *right = IOUserClient::copyClientEntitlement(task, "com.apple.basebandd.xpc.allow");
	bool allowed = right == kOSBooleanTrue;
	if (right) right->release();
	return allowed;
}

static bool scalarShape(IOExternalMethodArguments *args, unsigned inputs, unsigned outputs)
{
	return args && args->scalarInputCount == inputs && (!inputs || args->scalarInput) &&
	    args->scalarOutputCount == outputs && (!outputs || args->scalarOutput) &&
	    !args->structureInputSize && !args->structureInputDescriptor &&
	    !args->structureOutputSize && !args->structureOutputDescriptor && !args->asyncReferenceCount;
}

#include "MT6855VoiceChannel.h"

/* Read-only USB validation of the same service allocation and VOICE query
 * used by both native channels. Do not allocate a native client's session. */
extern "C" int mt6855_qmux_voice_check(unsigned *count);
extern "C" int mt6855_qmux_voice_check(unsigned *count)
{
	static mt6855::VoiceQMUX session; session.reset();
	mt6855::Packet reply = {};
	const uint8_t allocate[] = {1,15,0,0,0,0,0,1,0x22,0,4,0,1,1,0,9};
	if (!session.handle(allocate, sizeof(allocate), reply) || reply.size != 24) return EPROTO;
	uint8_t request[] = {1,12,0,0,9,reply.bytes[23],0,2,0,0x2f,0,0,0};
	if (!session.handle(request, sizeof(request), reply) || reply.size < 24 ||
	    mt6855::le16(reply.bytes + 16) || reply.bytes[20] != 0x10) return EIO;
	*count = reply.bytes[23];
	return 0;
}


extern "C" int mt6855_qmux_serving_check(struct mt6855_serving *serving);
extern "C" int mt6855_qmux_serving_check(struct mt6855_serving *serving)
{
	static mt6855::VoiceQMUX session; session.reset();
	mt6855::Packet reply = {};
	const uint8_t allocate[] = {1,15,0,0,0,0,0,1,0x22,0,4,0,1,1,0,3};
	if (!session.handle(allocate, sizeof(allocate), reply) || reply.size != 24) return EPROTO;
	const uint8_t request[] = {1,12,0,0,3,reply.bytes[23],0,2,0,0x24,0,0,0};
	if (!session.handle(request, sizeof(request), reply) || reply.size < 28 ||
	    mt6855::le16(reply.bytes + 16) || reply.bytes[20] != 1) return EIO;
	const uint8_t *s = reply.bytes + 23;
	if (s[4] > 1 || reply.size < 28u + s[4] || mt6855::le16(reply.bytes + 21) != 5u + s[4])
		return EPROTO;
	*serving = {s[0],s[1],s[2],s[3],static_cast<uint8_t>(s[4] ? s[5] : 0),0,0};
	for (unsigned off = 28u + s[4]; off < reply.size;) {
		if (reply.size - off < 3) return EPROTO;
		unsigned length = mt6855::le16(reply.bytes + off + 1);
		if (length > reply.size - off - 3) return EPROTO;
		if (reply.bytes[off] == 0x10) {
			if (length != 1 || reply.bytes[off + 3] > 1) return EPROTO;
			serving->serving_state = reply.bytes[off + 3] ? 1 : 5;
		}
		off += length + 3;
	}
	return 0;
}

extern "C" int mt6855_qmux_mode_check(unsigned *queried, unsigned *reported);
extern "C" int mt6855_qmux_mode_check(unsigned *queried, unsigned *reported)
{
	static mt6855::VoiceQMUX session; session.reset();
	mt6855::Packet reply = {};
	const uint8_t allocate[] = {1,15,0,0,0,0,0,1,0x22,0,4,0,1,1,0,2};
	if (!session.handle(allocate, sizeof(allocate), reply) || reply.size != 24) return EPROTO;
	const uint8_t cid = reply.bytes[23];
	const uint8_t get[] = {1,12,0,0,2,cid,0,2,0,0x2d,0,0,0};
	if (!session.handle(get, sizeof(get), reply) || reply.size != 24 ||
	    mt6855::le16(reply.bytes + 16) || reply.bytes[20] != 1 || mt6855::le16(reply.bytes + 21) != 1)
		return EIO;
	*queried = reply.bytes[23];
	const uint8_t subscribe[] = {1,16,0,0,2,cid,0,3,0,1,0,4,0,0x14,1,0,1};
	if (!session.handle(subscribe, sizeof(subscribe), reply) || reply.size != 20 ||
	    mt6855::le16(reply.bytes + 16)) return EPROTO;
	unsigned count = 0;
	if (!session.pollModeStatus(&reply, 1, count)) return EIO;
	if (count != 1 || reply.size != 17 || reply.bytes[4] != 2 || reply.bytes[5] != cid || reply.bytes[6] != 4 ||
	    mt6855::le16(reply.bytes + 7) != 0 || mt6855::le16(reply.bytes + 9) != 1 ||
	    reply.bytes[13] != 0x14 || mt6855::le16(reply.bytes + 14) != 1) return EPROTO;
	*reported = reply.bytes[16];
	return 0;
}

extern "C" int mt6855_qmux_sim_check(bool event, unsigned *present, unsigned *app);
extern "C" int mt6855_qmux_sim_check(bool event, unsigned *present, unsigned *app)
{
	static mt6855::VoiceQMUX session; session.reset();
	mt6855::Packet reply = {};
	const uint8_t allocate[] = {1,15,0,0,0,0,0,1,0x22,0,4,0,1,1,0,11};
	if (!session.handle(allocate, sizeof(allocate), reply) || reply.size != 24) return EPROTO;
	const uint8_t cid = reply.bytes[23];
	unsigned tlv;
	if (event) {
		const uint8_t subscribe[] = {1,19,0,0,11,cid,0,2,0,0x2e,0,7,0,1,4,0,1,0,0,0};
		if (!session.handle(subscribe, sizeof(subscribe), reply) || reply.size != 27 ||
		    mt6855::le16(reply.bytes + 16) || reply.bytes[20] != 0x10 ||
		    mt6855::le16(reply.bytes + 21) != 4 || mt6855::le16(reply.bytes + 23) != 1 ||
		    mt6855::le16(reply.bytes + 25) != 0) return EPROTO;
		unsigned count = 0;
		if (!session.pollCardStatus(&reply, 1, count)) return EIO;
		if (count != 1 || reply.bytes[4] != 11 || reply.bytes[5] != cid || reply.bytes[6] != 4 ||
		    mt6855::le16(reply.bytes + 7) != 0 || mt6855::le16(reply.bytes + 9) != 0x32) return EPROTO;
		tlv = 13;
	} else {
		const uint8_t request[] = {1,12,0,0,11,cid,0,2,0,0x2f,0,0,0};
		if (!session.handle(request, sizeof(request), reply) || reply.size < 20 ||
		    mt6855::le16(reply.bytes + 16)) return EIO;
		tlv = 20;
	}
	if (reply.size < tlv + 18 || reply.bytes[tlv] != 0x10) return EPROTO;
	const uint8_t *card = reply.bytes + tlv + 3;
	unsigned cardLength = mt6855::le16(reply.bytes + tlv + 1);
	if (card[8] != 1 || cardLength != reply.size - tlv - 3) return EPROTO;
	*present = card[9];
	if (!*present && !card[14] && cardLength == 15) { *app = 0; return 0; }
	if (*present != 1 || card[14] != 1 || cardLength < 29 || card[15] != 2 ||
	    !card[21] || card[21] > 16 || cardLength != 29u + card[21]) return EPROTO;
	*app = card[16];
	return 0;
}

extern "C" int mt6855_pdp_attach(void);
class MT6855PDPUserClient : public IOUserClient {
	OSDeclareDefaultStructors(MT6855PDPUserClient);
public:
	bool initWithTask(task_t task, void *security, UInt32 type) override {
		if (!IOUserClient::initWithTask(task, security, type) || !telephonyClient(task)) return false;
		int e = mt6855_pdp_attach(); /* CommCenter assigns contexts to an existing pdp_ip0 */
		if (e) IOLog("MT6855 data: pdp_ip0 attach for ApplePDPHelper failed: %d\n", e);
		return e == 0;
	}
	IOReturn clientClose() override { terminate(); return kIOReturnSuccess; }
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *, OSObject *, void *) override {
		if (selector == 0x11) {
			if (!scalarShape(args, 1, 1)) return kIOReturnBadArgument;
			args->scalarOutput[0] = 0; /* No metadata trailer on MediaTek raw IP. */
			return args->scalarInput[0] ? kIOReturnUnsupported : kIOReturnSuccess;
		}
		/* Throughput reports, dormancy checks, flow control: nothing to do on this
		 * data path; succeed with zeroed outputs (as redfin 1075). */
		static uint32_t logged;
		if (__atomic_fetch_add(&logged, 1u, __ATOMIC_RELAXED) < 16)
			IOLog("MT6855 data: AppleIPAppender method 0x%x (in %u/%u, out %u/%u) answered locally\n", selector,
			    args->scalarInputCount, args->structureInputSize, args->scalarOutputCount, args->structureOutputSize);
		for (uint32_t i = 0; i < args->scalarOutputCount; i++) args->scalarOutput[i] = 0;
		if (args->structureOutput && args->structureOutputSize && !args->structureOutputDescriptor)
			bzero(args->structureOutput, args->structureOutputSize);
		return kIOReturnSuccess;
	}
};
OSDefineMetaClassAndStructors(MT6855PDPUserClient, IOUserClient);

class AppleBaseband : public IOService {
	OSDeclareDefaultStructors(AppleBaseband);
};
OSDefineMetaClassAndStructors(AppleBaseband, IOService);

class MT6855Baseband : public AppleBaseband {
	OSDeclareDefaultStructors(MT6855Baseband);
public:
	bool start(IOService *provider) override;
	IONotifier *registerInterest(const OSSymbol *type, IOServiceInterestHandler handler,
	    void *target, void *ref = nullptr) override;
private:
	uint32_t subscriptionLogs = 0;
};
OSDefineMetaClassAndStructors(MT6855Baseband, AppleBaseband);

IONotifier *MT6855Baseband::registerInterest(const OSSymbol *type, IOServiceInterestHandler handler,
    void *target, void *ref)
{
	IONotifier *notifier = AppleBaseband::registerInterest(type, handler, target, ref);
	if (notifier && type == gIOGeneralInterest && proc_selfpid() > 0 &&
	    __atomic_fetch_add(&subscriptionLogs, 1u, __ATOMIC_RELAXED) < 16) {
		char name[32] = {};
		proc_selfname(name, sizeof(name));
		IOLog("MT6855 baseband: %s[%d] registered general interest\n", name, proc_selfpid());
	}
	return notifier;
}

/* ABM ResetDetection listens on the baseband provider. Look it up only
 * on hardware edges. copyMatchingService retains it across delivery and
 * releases the registry lock before returning. Late subscribers can read
 * the current hardware reset bit through selector 0x03. */
extern "C" void mt6855_native_reset_edge(bool reset);
extern "C" void mt6855_native_reset_edge(bool reset)
{
	auto *match = IOService::serviceMatching("MT6855Baseband");
	if (!match) return;
	IOService *service = IOService::copyMatchingService(match);
	match->release();
	if (!service) return;
	if (!reset) __atomic_store_n(&settling, 0u, __ATOMIC_RELEASE);
	if (!service->isInactive()) {
		const UInt32 message = reset ? 0xe3ff8000u : 0xe3ff8001u;
		IOReturn status = service->messageClients(message, nullptr, 0);
		IOLog("MT6855 baseband: delivered %s edge (0x%x, result 0x%x)\n",
		    reset ? "hardware reset" : "firmware alive", message, status);
	}
	service->release();
}

bool MT6855Baseband::start(IOService *provider)
{
	if (!AppleBaseband::start(provider)) return false;
	setProperty("IOUserClientClass", "MT6855BasebandUserClient");
	AppleIPAppender *pdp = OSTypeAlloc(AppleIPAppender);
	if (!pdp) return false;
	if (!pdp->init() || !pdp->attach(this)) { pdp->release(); return false; }
	if (!pdp->start(this)) { pdp->detach(this); pdp->release(); return false; }
	pdp->setProperty("IOUserClientClass", "MT6855PDPUserClient");
	pdp->registerService();
	pdp->release();
	if (!publishVoiceController(this)) IOLog("MT6855 voice: cannot publish controller\n");
	registerService();
	IOLog("MT6855 baseband: CCIF power status service registered\n");
	return true;
}

/* The manager owns this software state across connections. It is separate
 * from the reset and power bits returned by the hardware. */
static uint64_t managerState, basebandState;

/* With the fake boot ABM finishes "Wait for Ready on Fake Boot" on the first
 * reset poll when the modem is already up (CommCenter restart). That races
 * ipc.mod's registration for the boot-state event and the QMI transport is
 * never engaged. When the manager starts (state 1), read as in reset for
 * two seconds and then announce the alive edge, as the modem would. */
#include <kern/thread_call.h>
static thread_call_t settleCall;
extern "C" int mt6855_md_ready(void);
/* With the fake boot ABM never powers the modem: start it here. The alive
 * edge follows the firmware handshake (HS2); the CCCI worker reports it
 * through mt6855_native_reset_edge, which also ends the settle window. */
static thread_call_t powerCall;
static void powerOn(thread_call_param_t, thread_call_param_t)
{
	if (!mt6855_md_ready()) mt6855_md_request_power(true, false);
}
static void settleDone(thread_call_param_t, thread_call_param_t)
{
	bool powered, reset;
	mt6855_md_power_status(&powered, &reset);
	bool ready = powered && !reset && mt6855_md_ready();
	IOLog("MT6855 baseband: manager settle done, hardware power=%u reset=%u handshake=%u\n", powered, reset,
	    mt6855_md_ready());
	if (ready) {
		__atomic_store_n(&settling, 0u, __ATOMIC_RELEASE);
		mt6855_native_reset_edge(false);
	}
}
static void startSettle()
{
	if (!settleCall) settleCall = thread_call_allocate(settleDone, nullptr);
	if (!powerCall) powerCall = thread_call_allocate(powerOn, nullptr);
	if (!settleCall || !powerCall) return;
	uint64_t deadline;
	__atomic_store_n(&settling, 1u, __ATOMIC_RELEASE);
	if (!mt6855_md_ready()) thread_call_enter(powerCall);
	clock_interval_to_deadline(2000, kMillisecondScale, &deadline);
	thread_call_enter_delayed(settleCall, deadline);
	IOLog("MT6855 baseband: manager started, reporting reset until the modem handshake (at least 2000 ms)\n");
}

/* DMS reset (operating mode 4) from ABM: the radio stays up; announce a
 * reset and then the alive edge so ABM re-engages, as on redfin. */
static thread_call_t softResetCall;
static volatile uint32_t softResetPhase;
static void softResetStep(thread_call_param_t, thread_call_param_t)
{
	uint64_t deadline;
	if (softResetPhase == 1) {
		softResetPhase = 2;
		__atomic_store_n(&settling, 1u, __ATOMIC_RELEASE);
		mt6855_native_reset_edge(true);
		clock_interval_to_deadline(1500, kMillisecondScale, &deadline);
		thread_call_enter_delayed(softResetCall, deadline);
	} else {
		softResetPhase = 0;
		settleDone(nullptr, nullptr);
	}
}
static void mt6855AbmSoftReset()
{
	if (!softResetCall) softResetCall = thread_call_allocate(softResetStep, nullptr);
	if (!softResetCall || softResetPhase) return;
	softResetPhase = 1;
	uint64_t deadline;
	clock_interval_to_deadline(100, kMillisecondScale, &deadline);
	thread_call_enter_delayed(softResetCall, deadline);
	IOLog("MT6855 baseband: soft reset requested over QMI\n");
}

/* `md qmi ...` over the USB link: stats | trace 0|1 | clear | set SVC MSG|* ok|drop|err:N|resp:HEX|default */
static unsigned parseNumber(const char *&p, bool &ok)
{
	while (*p == ' ') p++;
	unsigned v = 0, base = 10, digits = 0;
	if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { base = 16; p += 2; }
	for (;; p++, digits++) {
		int d = mt6855::hexNibble(*p);
		if (d < 0 || (unsigned)d >= base) break;
		v = v * base + d;
	}
	ok = digits > 0;
	return v;
}
extern "C" void mt6855_qmi_link(const char *args, char *out, size_t outLen);
extern "C" void mt6855_qmi_link(const char *args, char *out, size_t outLen)
{
	size_t o = 0;
	out[0] = 0;
	while (*args == ' ') args++;
	if (!strncmp(args, "trace", 5)) {
		mt6855::traceFrames = strnstr(args, "1", 16) != nullptr;
		snprintf(out, outLen, "qmi trace %u\n", mt6855::traceFrames);
	} else if (!strncmp(args, "clear", 5)) {
		memset(mt6855::overrides, 0, sizeof(mt6855::overrides));
		snprintf(out, outLen, "qmi overrides cleared\n");
	} else if (!strncmp(args, "set", 3)) {
		const char *p = args + 3;
		bool ok;
		unsigned svc = parseNumber(p, ok), msg;
		if (!ok || svc > 255) { snprintf(out, outLen, "bad service\n"); return; }
		while (*p == ' ') p++;
		if (*p == '*') { msg = 0xffff; p++; } else { msg = parseNumber(p, ok); if (!ok) { snprintf(out, outLen, "bad msg\n"); return; } }
		while (*p == ' ') p++;
		mt6855::Override v = {1, (uint8_t)svc, mt6855::actOk, (uint16_t)msg, 0, 0, {}};
		if (!strncmp(p, "ok", 2)) v.action = mt6855::actOk;
		else if (!strncmp(p, "drop", 4)) v.action = mt6855::actDrop;
		else if (!strncmp(p, "default", 7)) v.action = mt6855::actDefault;
		else if (!strncmp(p, "err:", 4)) { p += 4; v.action = mt6855::actError; v.error = parseNumber(p, ok); }
		else if (!strncmp(p, "resp:", 5)) {
			p += 5;
			v.action = mt6855::actResponse;
			while (mt6855::hexNibble(p[0]) >= 0 && mt6855::hexNibble(p[1]) >= 0 && v.length < sizeof(v.tlvs)) {
				v.tlvs[v.length++] = mt6855::hexNibble(p[0]) * 16 + mt6855::hexNibble(p[1]);
				p += 2;
			}
		} else { snprintf(out, outLen, "bad action\n"); return; }
		unsigned slot = ~0u;
		for (unsigned i = 0; i < sizeof(mt6855::overrides) / sizeof(mt6855::overrides[0]); i++) {
			auto &e = mt6855::overrides[i];
			if (e.used && e.svc == svc && e.msg == msg) { slot = i; break; }
			if (!e.used && slot == ~0u) slot = i;
		}
		if (slot == ~0u) { snprintf(out, outLen, "override table full\n"); return; }
		mt6855::overrides[slot] = v;
		snprintf(out, outLen, "qmi svc 0x%02x msg 0x%04x action %u\n", svc, msg, v.action);
	} else {
		o += snprintf(out + o, outLen - o, "qmi requests seen: %u\n", mt6855::seenCount);
		for (unsigned i = 0; i < mt6855::seenCount && o + 40 < outLen; i++)
			o += snprintf(out + o, outLen - o, "%02x/%04x x%u r%x%s", mt6855::seen[i].svc, mt6855::seen[i].msg,
			    mt6855::seen[i].count, mt6855::seen[i].lastResult, i % 4 == 3 ? "\n" : "  ");
		if (o + 2 < outLen) snprintf(out + o, outLen - o, "\n");
	}
}

class MT6855BasebandUserClient : public IOUserClient {
	OSDeclareDefaultStructors(MT6855BasebandUserClient);
public:
	bool initWithTask(task_t task, void *security, UInt32 type) override;
	IOReturn clientClose() override;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *, OSObject *, void *) override;
};
OSDefineMetaClassAndStructors(MT6855BasebandUserClient, IOUserClient);

bool MT6855BasebandUserClient::initWithTask(task_t task, void *security, UInt32 type)
{
	if (!IOUserClient::initWithTask(task, security, type)) return false;
	bool allowed = telephonyClient(task);
	if (allowed) IOLog("MT6855 baseband: telephony client open, type %u\n", (unsigned)type);
	return allowed;
}

IOReturn MT6855BasebandUserClient::clientClose()
{
	terminate();
	return kIOReturnSuccess;
}

IOReturn MT6855BasebandUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    IOExternalMethodDispatch *, OSObject *, void *)
{
	if (!args) return kIOReturnBadArgument;
	/* Neither query accepts a buffer, an address or any input values. */
	if (selector == 0x0f) {
		/* The fixed-size label identifies the connection for diagnostics.
		 * Authorization already happened in initWithTask. */
		if (!args->structureInput || args->structureInputSize != 64 || args->structureInputDescriptor ||
		    args->scalarInputCount || args->scalarOutputCount || args->structureOutputSize ||
		    args->structureOutputDescriptor || args->asyncReferenceCount) return kIOReturnBadArgument;
		char label[65];
		memcpy(label, args->structureInput, 64);
		label[64] = 0;
		return setProperty("ClientLabel", label) ? kIOReturnSuccess : kIOReturnNoMemory;
	}
	if (selector == 0x16 || selector == 0x1b) {
		if (!scalarShape(args, 1, 0)) return kIOReturnBadArgument;
		uint64_t prior = __atomic_exchange_n(selector == 0x16 ? &managerState : &basebandState,
		    args->scalarInput[0], __ATOMIC_ACQ_REL);
		if (prior != args->scalarInput[0]) IOLog("MT6855 baseband: %s state %llu -> %llu\n",
		    selector == 0x16 ? "manager" : "baseband", prior, args->scalarInput[0]);
		if (selector == 0x16 && args->scalarInput[0] == 1 && prior != 1) startSettle();
		return kIOReturnSuccess;
	}
	if (selector == 0x17 || selector == 0x1a) {
		if (!scalarShape(args, 0, 1)) return kIOReturnBadArgument;
		args->scalarOutput[0] = __atomic_load_n(selector == 0x17 ? &managerState : &basebandState, __ATOMIC_ACQUIRE);
		IOLog("MT6855 baseband: queried %s state %llu\n",
		    selector == 0x17 ? "manager" : "baseband", args->scalarOutput[0]);
		return kIOReturnSuccess;
	}
	if (selector == 0x00) {
		if (!scalarShape(args, 1, 0) || args->scalarInput[0] > 1) return kIOReturnBadArgument;
		bool powered, reset;
		mt6855_md_power_status(&powered, &reset);
		bool requested = args->scalarInput[0] != 0;
		IOLog("MT6855 baseband: reset request %u, actual %u\n", requested, reset);
		if (requested == reset) return kIOReturnSuccess;
		/* CCIF startup releases the real modem from reset after the
		 * bootloader has checked its firmware. */
		if (!requested && !powered)
			return mt6855_md_request_power(true, false) == 0 ? kIOReturnSuccess : kIOReturnNotReady;
		return kIOReturnBusy;
	}
	if (selector == 0x01 || selector == 0x06) {
		bool cycle = selector == 0x06;
		if (!scalarShape(args, cycle ? 0 : 1, 0) || (!cycle && args->scalarInput[0] > 1))
			return kIOReturnBadArgument;
		int error = mt6855_md_request_power(cycle || args->scalarInput[0], cycle);
		return !error ? kIOReturnSuccess : error == EBUSY ? kIOReturnBusy : kIOReturnNotReady;
	}
	if (selector != 0x03 && selector != 0x0b) {
		/* The donor's remaining AppleBaseband methods are wake votes, VBUS,
		 * diagnostics and status reads that have no MediaTek counterpart.
		 * Report success; status reads give diag ready (0x10) = 1, else 0. */
		static uint32_t logged;
		if (__atomic_fetch_add(&logged, 1u, __ATOMIC_RELAXED) < 24)
			IOLog("MT6855 baseband: method 0x%x (in %u, out %u) answered locally\n",
			    selector, args->scalarInputCount, args->scalarOutputCount);
		for (uint32_t i = 0; i < args->scalarOutputCount; i++)
			args->scalarOutput[i] = (i == 0 && selector == 0x10) ? 1 : 0;
		if (args->structureOutput && args->structureOutputSize && !args->structureOutputDescriptor)
			bzero(args->structureOutput, args->structureOutputSize);
		return kIOReturnSuccess;
	}
	if (!scalarShape(args, 0, 1)) return kIOReturnBadArgument;
	bool powered, reset;
	mt6855_md_power_status(&powered, &reset);
	args->scalarOutput[0] = selector == 0x03 ? (reset || __atomic_load_n(&settling, __ATOMIC_ACQUIRE)) : powered;
	return kIOReturnSuccess;
}
