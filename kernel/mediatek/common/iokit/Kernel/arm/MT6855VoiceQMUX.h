// Qualcomm QMUX server for the donor iOS telephony stack (CommCenter, ABM),
// answered from the physical MediaTek radio over AT commands. Wire formats as
// described by libqmi; Apple's own services (0xe1-0xea) as observed by the
// redfin port. Unknown requests get an empty success and one log line each.
#pragma once
#include "../../../bsd/dev/mt6855_sim.h"
#include <kern/clock.h>
#include <sys/errno.h>
#include "MT6855LTEAttach.h"
#include "MT6855BandCapabilities.h"
#include "MT6855WDSProfiles.h"
#ifdef KERNEL
#include <os/cpp_util.h>
#else
#include <new>
#endif

extern "C" int mt6855_at_query(const char *command, char *reply, size_t length, int quiet);
extern "C" unsigned mt6855_initial_attach(const char *apn, unsigned action);
extern "C" unsigned mt6855_sms_generation(void);
extern "C" int mt6855_sms_pop(uint8_t *pdu, unsigned capacity, unsigned *length);
extern "C" int mt6855_sms_send(const uint8_t *pdu, unsigned length, int *reference);
extern "C" int mt6855_data_connect(const char *apn, uint32_t *handle);
extern "C" int mt6855_data_owns(uint32_t handle);
extern "C" void mt6855_data_forget(uint32_t handle);
extern "C" void mt6855_data_settings(uint32_t *ip, uint32_t dns[2]);
extern "C" unsigned mt6855_data_disconnect(uint32_t handle);
static void mt6855AbmSoftReset();

namespace mt6855 {
static inline unsigned le16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static inline void put16(uint8_t *p, unsigned value) { p[0] = value; p[1] = value >> 8; }
static inline void put32(uint8_t *p, uint32_t value) { put16(p, value & 0xffff); put16(p + 2, value >> 16); }

enum : unsigned { svcCTL = 0, svcWDS = 1, svcDMS = 2, svcNAS = 3, svcWMS = 5, svcPDS = 6, svcVOICE = 9,
	svcUIM = 11, svcDSD = 0x2a, svcMFSE = 0x2c, svcBSP = 0xe2 };
enum : unsigned { errNone = 0, errMalformed = 1, errInternal = 3, errInvalidClient = 7, errNoEffect = 0x1a,
	errNotProvisioned = 0x10, errDeviceUnsupported = 0x19, errInvalidArg = 0x30, errExtendedInternal = 0x51,
	errNotSupported = 0x5e, errSimFile = 0x40 };

struct Packet {
	uint8_t bytes[760];
	unsigned size;

	void start(unsigned service, unsigned client, unsigned flags, unsigned txn, unsigned id) {
		size = service ? 13 : 12;
		bytes[0] = 1;
		bytes[3] = 0x80;
		bytes[4] = service;
		bytes[5] = client;
		bytes[6] = flags;
		if (service) put16(bytes + 7, txn);
		else bytes[7] = txn;
		put16(bytes + size - 4, id);
		lengths();
	}
	void lengths() {
		put16(bytes + 1, size - 1);
		unsigned header = bytes[4] ? 13 : 12;
		put16(bytes + header - 2, size - header);
	}
	void append(unsigned type, const void *data, unsigned count) {
		if (size + 3 + count > sizeof(bytes)) return; // bounded by the callers; never overflow
		bytes[size++] = type;
		put16(bytes + size, count);
		size += 2;
		if (count) memcpy(bytes + size, data, count);
		size += count;
		lengths();
	}
	void appendRaw(const uint8_t *tlvs, unsigned count) {
		if (size + count > sizeof(bytes)) return;
		memcpy(bytes + size, tlvs, count);
		size += count;
		lengths();
	}
	void u8(unsigned type, unsigned v) { uint8_t b = v; append(type, &b, 1); }
	void str(unsigned type, const char *s) { append(type, s, (unsigned)strlen(s)); }
	void result(unsigned error) {
		uint8_t data[4] = {static_cast<uint8_t>(error != 0), 0, 0, 0};
		put16(data + 2, error);
		append(2, data, sizeof(data));
	}
	void cardStatus(const mt6855_sim &sim) {
		uint8_t data[29 + sizeof(sim.aid)] = {};
		memset(data, 0xff, 8); // unassigned GW/1x provisioning indices
		data[8] = 1; // one physical slot
		data[9] = sim.present;
		if (!sim.present) { append(0x10, data, 15); return; }
		put16(data, 0); // slot 0, first application
		data[14] = 1;
		data[15] = 2; // USIM identified in EF.DIR
		data[16] = sim.app_state;
		data[18] = 11; // personalization feature unknown
		data[21] = sim.aid_len;
		memcpy(data + 22, sim.aid, sim.aid_len);
		uint8_t *pin = data + 22 + sim.aid_len;
		pin[1] = sim.pin1_state;
		pin[2] = sim.pin1_left;
		pin[3] = sim.puk1_left;
		pin[5] = sim.pin2_left;
		pin[6] = sim.puk2_left;
		append(0x10, data, 29 + sim.aid_len);
	}
	void calls(unsigned type, const mt6855_calls &inventory, const mt6855_calls *old = nullptr, unsigned radio = 0) {
		static const uint8_t states[] = {3, 6, 1, 5, 2, 7};
		uint8_t data[1 + 14 * MT6855_MAX_CALLS] = {};
		uint8_t mode = radio == 8 ? 4 : radio == 5 ? 3 : radio == 4 ? 2 : 0;
		auto addCall = [&](const mt6855_call &call, uint8_t state) {
			uint8_t *row = &data[1 + data[0] * 7];
			row[0] = call.id;
			row[1] = state;
			row[2] = 0; // ordinary voice
			row[3] = call.direction ? 2 : 1;
			row[4] = mode;
			row[5] = call.multiparty;
			row[6] = 0;
			data[0]++;
		};
		for (unsigned i = 0; i < inventory.count; i++) {
			const auto &call = inventory.calls[i];
			if (call.mode == 0 && call.state < sizeof(states)) addCall(call, states[call.state]);
		}
		if (old) for (unsigned i = 0; i < old->count; i++) {
			const auto &call = old->calls[i];
			bool present = false;
			for (unsigned j = 0; j < inventory.count; j++) {
				if (inventory.calls[j].id == call.id) present = true;
			}
			if (!present && call.mode == 0) addCall(call, 9); // QMI VOICE ended
		}
		append(type, data, 1 + data[0] * 7);
		// Remote party numbers (indication 0x10, Get All Call Info 0x11): call id, presentation, length, digits.
		uint8_t numbers[1 + MT6855_MAX_CALLS * 27] = {};
		unsigned o = 1;
		for (unsigned i = 0; i < inventory.count; i++) {
			const auto &call = inventory.calls[i];
			unsigned n = (unsigned)strnlen(call.number, sizeof(call.number));
			if (call.mode != 0 || o + 3 + n > sizeof(numbers)) continue;
			numbers[o++] = call.id;
			numbers[o++] = n ? 0 : 2; // allowed, or unavailable
			numbers[o++] = n;
			memcpy(numbers + o, call.number, n);
			o += n;
			numbers[0]++;
		}
		if (numbers[0]) append(type == 1 ? 0x10 : 0x11, numbers, o);
	}
};

/* ---- AT reply parsing (no libc beyond the kernel's string functions) ---- */
static inline const char *atField(const char *reply, const char *tag)
{
	const char *p = strnstr(reply, tag, strlen(reply));
	return p ? p + strlen(tag) : nullptr;
}
static inline bool atInt(const char *&p, long &v)
{
	while (*p == ' ') p++;
	bool neg = *p == '-';
	if (neg) p++;
	if (*p < '0' || *p > '9') return false;
	v = 0;
	while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
	if (neg) v = -v;
	while (*p == ' ') p++;
	return true;
}
static inline int hexNibble(char c) { return mt6855_sim_hex(c); }
/* First line that is only digits (CGSN, CIMI). */
static inline unsigned atDigits(const char *reply, char *out, unsigned cap)
{
	for (const char *p = reply; *p;) {
		while (*p == '\r' || *p == '\n') p++;
		const char *line = p;
		while (*p >= '0' && *p <= '9') p++;
		unsigned n = (unsigned)(p - line);
		if (n >= 6 && n < cap && (*p == '\r' || *p == '\n')) { memcpy(out, line, n); out[n] = 0; return n; }
		while (*p && *p != '\n') p++;
	}
	return 0;
}

/* SIM file access through +CRSM (27.007 8.18). Path from the MF, 3F00 omitted. */
struct SimReply { int sw1, sw2; unsigned length; uint8_t data[256]; };
static inline bool simCommand(unsigned command, unsigned file, unsigned p1, unsigned p2, unsigned p3,
    const char *path, SimReply &out)
{
	char cmd[96], reply[700];
	if (path && *path) snprintf(cmd, sizeof(cmd), "AT+CRSM=%u,%u,%u,%u,%u,,\"%s\"", command, file, p1, p2, p3, path);
	else snprintf(cmd, sizeof(cmd), "AT+CRSM=%u,%u,%u,%u,%u", command, file, p1, p2, p3);
	out.sw1 = out.sw2 = -1;
	out.length = 0;
	if (mt6855_at_query(cmd, reply, sizeof(reply), 1)) return false;
	int length = mt6855_sim_response(reply, out.data, sizeof(out.data), &out.sw1, &out.sw2);
	if (length < 0) return false;
	out.length = (unsigned)length;
	return true;
}

/* Current registration, operator and signal from the radio. */
struct NetState {
	mt6855_serving serving;
	char mcc[4], mnc[4];
	int8_t rssi, rsrq;
	int16_t rsrp, snr;
	bool signal;
	char name[32]; // network long name (+COPS format 0)
	bool nrSignal; // NR measurement (+CESQ ss fields)
	int16_t nrRsrp, nrSnr;
};
static inline bool readNetNow(NetState &n);
/* All channels and report types share one sample per two seconds. */
static inline bool readNet(NetState &n)
{
	static NetState cached;
	static uint64_t when;
	static bool valid;
	uint64_t now = mach_absolute_time(), limit;
	nanoseconds_to_absolutetime(2000000000ull, &limit);
	if (valid && now - when < limit) { n = cached; return true; }
	valid = readNetNow(n);
	if (valid) { cached = n; when = now; }
	return valid;
}
static inline bool readNetNow(NetState &n)
{
	n = {};
	if (mt6855_serving_system(&n.serving)) return false;
	char reply[400];
	/* COPS display format is shared by the AT port. Read both formats under
	 * one transaction and accept an operator only in the format it declares. */
	if (n.serving.registration == 1 && !mt6855_at_query("AT+COPS=3,2;+COPS?;+COPS=3,0;+COPS?", reply, sizeof(reply), 1)) {
		for (const char *p = reply; *p;) {
			while (*p == '\r' || *p == '\n') ++p;
			const char *field = p;
			while (*p && *p != '\r' && *p != '\n') ++p;
			if (p - field < 7 || memcmp(field,"+COPS:",6)) continue;
			field += 6;
			long mode, format;
			if (!atInt(field,mode) || mode < 0 || mode > 4 || field >= p || *field++ != ',' ||
			    !atInt(field,format) || field >= p || *field++ != ',' || field >= p || *field++ != '"') continue;
			const char *name = field;
			while (field < p && *field != '"') ++field;
			if (field == p || (field + 1 != p && field[1] != ',')) continue;
			size_t length = static_cast<size_t>(field - name);
			if (format == 2 && (length == 5 || length == 6)) {
				size_t i = 0;
				while (i < length && name[i] >= '0' && name[i] <= '9') ++i;
				if (i != length) continue;
				memcpy(n.mcc,name,3);
				memcpy(n.mnc,name+3,length-3);
				n.mnc[length-3] = 0;
			} else if (format == 0 && length) {
				if (length >= sizeof(n.name)) length = sizeof(n.name) - 1;
				memcpy(n.name,name,length);
				n.name[length] = 0;
			}
		}
	}
	if (!mt6855_at_query("AT+CESQ", reply, sizeof(reply), 0)) {
		const char *p = atField(reply, "+CESQ:");
		long v[6];
		bool ok = p != nullptr;
		for (unsigned i = 0; ok && i < 6; i++) ok = atInt(p, v[i]) && (i == 5 || *p++ == ',');
		if (ok && v[4] != 255 && v[5] != 255) {
			n.rsrq = (int8_t)((v[4] - 39) / 2); // -19.5 dB + 0.5 per step
			n.rsrp = (int16_t)(v[5] - 141);
			n.rssi = (int8_t)(n.rsrp + 30 > -51 ? -51 : n.rsrp + 30);
			n.snr = 100;
			n.signal = true;
		} else if (ok && v[0] != 99) {
			n.rssi = (int8_t)(v[0] - 111);
			n.signal = true;
		}
		long nr[3];
		bool more = ok && *p == ',';
		for (unsigned i = 0; more && i < 3; i++) { if (*p == ',') p++; more = atInt(p, nr[i]); }
		if (more && nr[1] > 0 && nr[1] < 126) { // ss_rsrp 1..126 = -156..-31 dBm; ss_sinr 0..127 = -23..40 dB
			n.nrSignal = true;
			n.nrRsrp = (int16_t)(nr[1] - 157);
			n.nrSnr = (int16_t)(nr[2] >= 0 && nr[2] <= 127 ? (nr[2] * 5 - 230) : 0);
		}
	}
	return true;
}

/* Runtime overrides from `md qmi set` (one table for all channels). */
struct Override { uint8_t used, svc, action; uint16_t msg, error, length; uint8_t tlvs[96]; };
enum : uint8_t { actDefault, actOk, actError, actDrop, actResponse };
static Override overrides[24];
struct Seen { uint8_t svc; uint16_t msg; uint32_t count; uint16_t lastResult; };
static Seen seen[160];
static unsigned seenCount;
static bool traceFrames;

class VoiceQMUX {
	static constexpr unsigned MaxClients = 24;
	uint32_t allocated[256] = {}; // per service, bit n = client ID n in use
	struct Subscription {
		bool enabled, sampled;
		mt6855_calls previous;
	};
	Subscription subscriptions[MaxClients + 1] = {};
	uint32_t dataHandles[MaxClients + 1] = {};
	decltype(&mt6855_initial_attach_step) attachStep = nullptr;
	struct PendingAttach {
		unsigned cid, txn;
		char apn[100];
		uint32_t epoch;
		uint64_t deadline;
		bool cancelled;
	} pendingAttach = {};
	bool loggedAttachWait = false;
	unsigned profileReports[2] = {};
	// Apple's ordered eHRPD fallback settings belong to the virtual QMI
	// profile store. Keeping them does not create a MediaTek data bearer.
	struct FallbackProfile { char apn[101]; uint8_t pdp, auth, pcscf; };
	FallbackProfile fallbackProfiles[8] = {};
	unsigned fallbackProfileCount = 0;
	MT6855WdsProfiles wdsProfiles; // CommCenter's per-call 3GPP/EPC profiles (Create/Modify Profile)
	unsigned reportedDomains = 0;
	// One physical sample per report every five seconds. Preserve it while a full
	// outgoing FIFO prevents any subscribed client from receiving its indication.
	template <typename State>
	struct PolledReports {
		struct Listener { bool enabled, sampled, pending; };
		Listener listeners[MaxClients + 1] = {};
		State previous = {};
		unsigned countdown = 0;

		void enable(unsigned cid, bool on) {
			if (cid > MaxClients) return;
			if (on) listeners[cid].enabled = true;
			else listeners[cid] = {};
		}
		bool enabled(unsigned cid) const { return cid <= MaxClients && listeners[cid].enabled; }

		template <typename Read, typename Encode>
		bool poll(Packet *packets, unsigned capacity, unsigned &used, Read read, Encode encode,
		    uint32_t initialOnly = 0) {
			bool subscribed = false, pending = false;
			for (unsigned cid = 1; cid <= MaxClients; cid++) {
				subscribed |= listeners[cid].enabled;
				pending |= listeners[cid].pending;
			}
			if (!subscribed) { countdown = 0; return true; }
			if (countdown) countdown--;
			if (!pending && !countdown) {
				countdown = 20; // command-channel timer ticks every 250 ms
				State current = {};
				if (!read(current)) return false;
				bool changed = memcmp(&current, &previous, sizeof(current)) != 0;
				previous = current;
				for (unsigned cid = 1; cid <= MaxClients; cid++) {
					Listener &s = listeners[cid];
					s.pending = s.enabled && (!s.sampled || (changed && !(initialOnly & (1u << cid))));
				}
			}
			for (unsigned cid = 1; cid <= MaxClients && used < capacity; cid++) {
				Listener &s = listeners[cid];
				if (!s.pending) continue;
				encode(packets[used++], cid, previous);
				s.sampled = true;
				s.pending = false;
			}
			return true;
		}
	};
	PolledReports<mt6855_sim> cardReports;
	PolledReports<lteAttach::Parameters> attachReports;
	unsigned uimFileReports = 0;
	uint8_t bspSettingsReported[2] = {};
	PolledReports<uint8_t> modeReports;
	PolledReports<NetState> sysInfoReports, sigInfoReports, servingReports, nameReports;
	PolledReports<uint8_t> dsdReports;
	uint32_t dsdFamilyOnly = 0, dsdNullReason = 0;
	unsigned lastRadio = 0;
	uint16_t indicationTxn = 1;
	uint32_t smsReports = 0; // WMS clients with MT message reports on
	uint32_t activationPending = 0; // BSP clients waiting for the 0xb00c activation indication
	unsigned activationWait = 0;
	uint32_t activationRepeat = 0;   // BSP clients whose indication went out without the SIM identity
	unsigned activationRepeatWait = 0;
	uint32_t smsTransaction = 1;
	static bool smsConfigured;

	static bool readCardStatus(mt6855_sim &card) {
		return mt6855_sim_status(&card) == 0 && card.present <= 1 &&
		    card.aid_len <= sizeof(card.aid) && (card.present == (card.aid_len != 0));
	}
	bool owns(unsigned service, unsigned cid) const {
		return cid && cid <= MaxClients && (allocated[service] & (1u << cid));
	}
	static void note(unsigned svc, unsigned msg, unsigned result, const uint8_t *frame, unsigned header, unsigned len) {
		for (unsigned i = 0; i < seenCount; i++) {
			if (seen[i].svc == svc && seen[i].msg == msg) {
				seen[i].count++;
				seen[i].lastResult = result;
				return;
			}
		}
		if (seenCount == sizeof(seen) / sizeof(seen[0])) return;
		seen[seenCount++] = {static_cast<uint8_t>(svc), static_cast<uint16_t>(msg), 1, static_cast<uint16_t>(result)};
		char tlvs[96];
		unsigned o = 0;
		tlvs[0] = 0;
		for (unsigned off = header; off + 3 <= len && o + 12 < sizeof(tlvs);) {
			unsigned n = le16(frame + off + 1);
			o += snprintf(tlvs + o, sizeof(tlvs) - o, " %02x:%u", frame[off], n);
			off += 3 + n;
		}
		IOLog("MT6855 qmi: NEW #%u svc 0x%02x msg 0x%04x tlvs[%s ] -> %s 0x%x\n", seenCount, svc, msg, tlvs,
		    result == 0xffff ? "drop" : result ? "error" : "ok", result == 0xffff ? 0 : result);
	}
	static const Override *override(unsigned svc, unsigned msg) {
		const Override *any = nullptr;
		for (const auto &o : overrides) {
			if (!o.used || o.svc != svc) continue;
			if (o.msg == msg) return &o;
			if (o.msg == 0xffff) any = &o;
		}
		return any;
	}
	void indication(Packet &p, unsigned svc, unsigned cid, unsigned msg) {
		p.start(svc, cid, 4, indicationTxn++, msg);
		if (!indicationTxn) indicationTxn = 1;
	}

	/* ---- NAS encodings ---- */
	static void sysInfo(Packet &p, const NetState &n, bool ind) {
		const mt6855_serving &s = n.serving;
		bool reg = s.registration == 1;
		unsigned radio = s.radio;
		uint8_t status = reg ? 2 : s.registration == 2 ? 0 : 1; // QMI: 0 none, 1 limited, 2 full
		uint8_t domain = (s.cs_attach == 1 ? 1 : 0) | (s.ps_attach == 1 ? 2 : 0);
		uint8_t none[3] = {0, 0, 0};
		uint8_t service[3] = {status, status, 1};
		// Service status for GSM (0x12), WCDMA (0x13), LTE (0x14).
		// CDMA and HDR status are optional. The devonn radio supplies no samples for either.
		p.append(0x12, radio == 4 ? service : none, 3);
		p.append(0x13, radio == 5 ? service : none, 3);
		p.append(0x14, radio == 8 ? service : none, 3);
		if (!reg) return;
		uint8_t common[33] = {};
		common[0] = 1; common[1] = domain ? domain : 3;
		common[2] = 1; common[3] = 3; // capability CS+PS
		int roaming = mt6855_nas_roaming_status(s.serving_state);
		common[4] = roaming >= 0; common[5] = roaming > 0;
		common[6] = 1; common[7] = 0;
		// LAC / cell ID unknown (valid 0); reject info 0.
		common[19] = n.mcc[0] ? 1 : 0;
		if (n.mcc[0]) {
			memcpy(common + 20, n.mcc, 3);
			memset(common + 23, 0xff, 3);
			memcpy(common + 23, n.mnc, strlen(n.mnc));
		}
		if (radio == 4) {
			common[26] = 1; common[27] = 1; common[28] = 1; common[29] = 0;
			p.append(0x17, common, 30);
		} else if (radio == 5) {
			p.append(0x18, common, 33);
		} else if (radio == 8) {
			p.append(0x19, common, 29);
		}
		if (radio == 12 || s.nr_state) { // 5G SA: NR5G service status and system info
			if (s.nr_state) {
				common[4] = 1;
				common[5] = mt6855_nas_roaming_status(s.nr_state);
			}
			p.append(ind ? 0x4c : 0x4a, service, 3);
			p.append(ind ? 0x4d : 0x4b, common, 29);
		}
		if (radio == 8 && n.nrSignal) p.u8(ind ? 0x50 : 0x4e, 1); // E-UTRA cell with NR5G (EN-DC) available
	}
	/* Qualcomm NAS name fields: coding scheme 1 = UCS2 (little endian). */
	static unsigned ucs2(uint8_t *out, const char *name) {
		unsigned n = 0;
		for (; name[n] && n < 31; n++) { out[2 * n] = (uint8_t)name[n]; out[2 * n + 1] = 0; }
		return 2 * n;
	}
	static void plmnName(Packet &p, const NetState &n) { // Current PLMN Name indication 0x0061
		if (!n.mcc[0] || !n.name[0]) return;
		uint8_t id[5];
		long mcc = 0, mnc = 0;
		for (unsigned i = 0; i < 3; i++) mcc = mcc * 10 + n.mcc[i] - '0';
		for (unsigned i = 0; n.mnc[i]; i++) mnc = mnc * 10 + n.mnc[i] - '0';
		put16(id, mcc); put16(id + 2, mnc); id[4] = strlen(n.mnc) == 3;
		p.append(0x10, id, 5);
		uint8_t name[4 + 64];
		unsigned len = ucs2(name + 4, n.name);
		name[0] = 1; name[1] = 0; name[2] = 0; name[3] = len; // UCS2, no country initials, no spare bits
		p.append(0x12, name, 4 + len);
		p.append(0x13, name, 4 + len);
	}
	static void sigInfo(Packet &p, const NetState &n) {
		if (n.nrSignal) {
			uint8_t nr[4];
			put16(nr, (uint16_t)n.nrRsrp); put16(nr + 2, (uint16_t)n.nrSnr);
			p.append(0x17, nr, 4);
		}
		if (!n.signal || n.serving.radio == 12) return;
		if (n.serving.radio == 8 || n.serving.radio == 12) {
			uint8_t lte[6];
			lte[0] = (uint8_t)n.rssi; lte[1] = (uint8_t)n.rsrq;
			put16(lte + 2, (uint16_t)n.rsrp); put16(lte + 4, (uint16_t)n.snr);
			p.append(0x14, lte, 6);
		} else if (n.serving.radio == 5) {
			uint8_t w[3] = {(uint8_t)n.rssi, 0, 0}; // RSSI, ECIO in -0.5 dB units (10 = -5 dB)
			put16(w + 1, 10);
			p.append(0x13, w, 3);
		} else {
			uint8_t g = (uint8_t)n.rssi;
			p.append(0x12, &g, 1);
		}
	}
	static void servingSystem(Packet &p, const NetState &n, bool ind) {
		const mt6855_serving &s = n.serving;
		const uint8_t serving[] = {s.registration, s.cs_attach, s.ps_attach, s.network, static_cast<uint8_t>(!!s.radio), s.radio};
		p.append(1, serving, s.radio ? 6 : 5);
		int roaming = mt6855_nas_roaming_indicator(s.serving_state);
		if (roaming >= 0) p.u8(0x10, roaming);
		if (n.mcc[0]) {
			uint8_t plmn[5] = {};
			long mcc = 0, mnc = 0;
			for (unsigned i = 0; i < 3; i++) mcc = mcc * 10 + n.mcc[i] - '0';
			for (unsigned i = 0; n.mnc[i]; i++) mnc = mnc * 10 + n.mnc[i] - '0';
			put16(plmn, mcc); put16(plmn + 2, mnc);
			p.append(0x12, plmn, 5);
			plmn[4] = strlen(n.mnc) == 3;
			p.append(ind ? 0x29 : 0x27, plmn, 5); // MNC PCS digit include status
		}
	}

	/* ---- SIM identity for the Apple activation indication ---- */
	static bool iccid(uint8_t out[10]) {
		SimReply r;
		if (!simCommand(176, 0x2fe2, 0, 0, 10, nullptr, r) || r.sw1 != 0x90 || r.length != 10) return false;
		for (unsigned i = 0; i < 10; i++) out[i] = (uint8_t)(r.data[i] << 4 | r.data[i] >> 4);
		return true;
	}
	static bool imsi(uint8_t out[8]) {
		char reply[200], digits[20];
		if (mt6855_at_query("AT+CIMI", reply, sizeof(reply), 1)) return false;
		unsigned n = atDigits(reply, digits, sizeof(digits));
		if (n < 6 || n > 15) return false;
		for (unsigned i = 0; i < 8; i++) {
			uint8_t a = 2 * i < n ? digits[2 * i] - '0' : 0xf, b = 2 * i + 1 < n ? digits[2 * i + 1] - '0' : 0xf;
			out[i] = (uint8_t)(a << 4 | b);
		}
		memset(digits, 0, sizeof(digits));
		memset(reply, 0, sizeof(reply));
		return true;
	}

	/* ---- UIM file reads ---- */
	static bool filePath(const uint8_t *file, unsigned n, unsigned &id, char *path, unsigned cap) {
		if (n < 3) return false;
		id = le16(file);
		unsigned len = file[2], o = 0;
		if (3 + len != n || len % 2) return false;
		path[0] = 0;
		for (unsigned i = 0; i < len; i += 2) {
			unsigned part = le16(file + 3 + i);
			if (i == 0 && part == 0x3f00) continue;
			if (o + 5 > cap) return false;
			o += snprintf(path + o, cap - o, "%04X", part);
		}
		return true;
	}
	static void uimResult(Packet &r, unsigned error, const SimReply &s) {
		r.result(error);
		if (s.sw1 >= 0 && s.sw2 >= 0) {
			uint8_t status[] = {static_cast<uint8_t>(s.sw1), static_cast<uint8_t>(s.sw2)};
			r.append(0x10, status, sizeof(status));
		}
	}
	static bool fileInfo(Packet &r, unsigned fid, const char *path, SimReply &s, mt6855_sim_file &f) {
		if (!simCommand(192, fid, 0, 0, 0, path, s)) { uimResult(r, errInternal, s); return false; }
		if (!mt6855_sim_read_ok(s.sw1, s.sw2)) { uimResult(r, errSimFile, s); return false; }
		if (!mt6855_sim_fcp(s.data, s.length, fid, &f)) { uimResult(r, errInternal, s); return false; }
		return true;
	}
	void uimRead(Packet &r, unsigned id, const uint8_t *file, unsigned fileLen, const uint8_t *info, unsigned infoLen) {
		unsigned fid;
		char path[40];
		if (!file || !info || !filePath(file, fileLen, fid, path, sizeof(path)) || infoLen != 4) { r.result(errMalformed); return; }
		const bool record = id == 0x21;
		unsigned start = le16(info), length = le16(info + 2);
		if ((record && (!start || start > 254 || length > 255)) || (!record && start >= 0x8000)) {
			r.result(errInvalidArg); return;
		}
		SimReply s;
		if (!length) {
			mt6855_sim_file f;
			if (!fileInfo(r, fid, path, s, f)) return;
			if (record) {
				if (f.type != 1 && f.type != 2) { uimResult(r, errInvalidArg, s); return; }
				length = f.recordSize;
			} else {
				if (f.type != 0 || start > f.size) { uimResult(r, errInvalidArg, s); return; }
				length = f.size - start;
			}
		}
		uint8_t data[2 + 600];
		if (length > sizeof(data) - 2 || (!record && length > 0x8000 - start)) { r.result(errInvalidArg); return; }
		unsigned have = 0;
		while (have < length) {
			unsigned chunk = length - have > 255 ? 255 : length - have, at = start + have;
			if (!simCommand(record ? 178 : 176, fid, record ? start : at >> 8,
			    record ? 4 : at & 0xff, chunk, path, s)) { uimResult(r, errInternal, s); return; }
			if (!mt6855_sim_read_ok(s.sw1, s.sw2)) { uimResult(r, errSimFile, s); return; }
			if (s.length != chunk) { uimResult(r, errInternal, s); return; }
			memcpy(data + 2 + have, s.data, chunk);
			have += chunk;
		}
		uimResult(r, 0, s);
		put16(data, have);
		r.append(0x11, data, 2 + have);
	}
	void uimAttributes(Packet &r, const uint8_t *file, unsigned fileLen) {
		unsigned fid;
		char path[40];
		if (!file || !filePath(file, fileLen, fid, path, sizeof(path))) { r.result(errMalformed); return; }
		SimReply s;
		mt6855_sim_file fi;
		if (!fileInfo(r, fid, path, s, fi)) return;
		uimResult(r, 0, s);
		uint8_t a[26 + sizeof(s.data)] = {};
		put16(a, fi.size); put16(a + 2, fid); a[4] = fi.type;
		put16(a + 5, fi.recordSize); put16(a + 7, fi.records);
		put16(a + 24, s.length);
		memcpy(a + 26, s.data, s.length);
		r.append(0x11, a, 26 + s.length);
	}

	/* ---- the request handlers ---- */
	void control(const uint8_t *frame, unsigned txn, unsigned id, const uint8_t *param, unsigned paramLen,
	    Packet *out, unsigned capacity, unsigned &used) {
		Packet &reply = out[used++];
		reply.start(0, 0, 1, txn, id);
		if (id == 0x21) { // Get Version Info
			static const uint8_t services[] = {0, 1, 2, 3, 4, 5, 6, 9, 0x0a, 0x0b, 0x0c, 0x1a, 0x22, 0x24, 0x2a, 0x2c, 0x30,
			    0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea};
			uint8_t list[1 + 5 * sizeof(services)];
			list[0] = sizeof(services);
			for (unsigned i = 0; i < sizeof(services); i++) {
				uint8_t *v = list + 1 + 5 * i;
				v[0] = services[i]; put16(v + 1, 1); put16(v + 3, services[i] == 9 ? 2 : 0x40);
			}
			reply.result(0);
			reply.append(1, list, sizeof(list));
		} else if (id == 0x27) { // Sync
			forgetDataHandles();
			memset(allocated, 0, sizeof(allocated));
			memset(subscriptions, 0, sizeof(subscriptions));
			cardReports = {}; modeReports = {}; smsReports = 0; activationPending = 0; activationRepeat = 0;
			sysInfoReports = {}; sigInfoReports = {}; servingReports = {}; nameReports = {};
			dsdReports = {}; dsdFamilyOnly = 0; dsdNullReason = 0;
			reply.result(0);
		} else if (id == 0x22 && paramLen >= 1) { // Get Client ID
			unsigned svc = param[0], slot = 1;
			while (slot <= MaxClients && (allocated[svc] & (1u << slot))) slot++;
			if (slot > MaxClients) { reply.result(5); return; }
			allocated[svc] |= 1u << slot;
			if (svc == svcVOICE) subscriptions[slot] = {true, false, {}};
			uint8_t pair[] = {static_cast<uint8_t>(svc), static_cast<uint8_t>(slot)};
			reply.result(0);
			reply.append(1, pair, sizeof(pair));
		} else if (id == 0x23 && paramLen == 2) { // Release Client ID
			unsigned svc = param[0], cid = param[1];
			if (!owns(svc, cid)) { reply.result(errInvalidClient); return; }
			allocated[svc] &= ~(1u << cid);
			if (svc == svcWDS && dataHandles[cid]) {
				mt6855_data_forget(dataHandles[cid]);
				dataHandles[cid] = 0;
			}
			if (svc == svcVOICE) subscriptions[cid] = {};
			if (svc == svcWDS) {
				attachReports.enable(cid, false);
				if (pendingAttach.cid == cid) pendingAttach = {};
			}
			if (svc == svcUIM) cardReports.enable(cid, false);
			if (svc == svcDMS) modeReports.enable(cid, false);
			if (svc == svcDSD) {
				dsdReports.enable(cid, false);
				dsdFamilyOnly &= ~(1u << cid);
				dsdNullReason &= ~(1u << cid);
			}
			if (svc == svcWMS) smsReports &= ~(1u << cid);
			if (svc == svcNAS) { sysInfoReports.enable(cid, false); sigInfoReports.enable(cid, false); servingReports.enable(cid, false); nameReports.enable(cid, false); }
			reply.result(0);
			reply.append(1, param, 2);
		} else if (id == 0x26) { // Set Data Format: echo the link protocol
			reply.result(0);
			const uint8_t proto[2] = {1, 0};
			reply.append(0x10, proto, 2);
		} else if (id == 0x20) { // Set Instance ID
			reply.result(0);
			uint8_t link[2] = {static_cast<uint8_t>(paramLen ? param[0] : 0), 1};
			reply.append(1, link, 2);
		} else reply.result(0);
		(void)frame; (void)capacity;
	}

	unsigned dms(unsigned cid, unsigned id, const uint8_t *frame, unsigned header, unsigned len, Packet &r,
	    Packet *out, unsigned capacity, unsigned &used) {
		char reply[300], text[24];
		switch (id) {
		case 0x01: { // Set Event Report: the operating mode report is the one this radio provides
			for (unsigned off = header; off + 3 <= len; off += 3 + le16(frame + off + 1))
				if (frame[off] == 0x14 && le16(frame + off + 1) == 1) modeReports.enable(cid, frame[off + 3] != 0);
			r.result(0);
			return 0;
		}
		case 0x20: { // Get Capabilities: CS+PS simultaneous, SIM supported, GSM/UMTS/LTE
			uint8_t caps[15] = {};
			put32(caps, 50000000); put32(caps + 4, 150000000);
			caps[8] = 3; caps[9] = 2; caps[10] = 4; caps[11] = 4; caps[12] = 5; caps[13] = 8; caps[14] = 10;
			r.result(0); r.append(1, caps, 15);
			return 0;
		}
		case 0x45: { // Get Band Capabilities, from the handset's factory capability query
			bandCaps::Bands bands = {};
			if (header != len) { r.result(errMalformed); return errMalformed; }
			if (mt6855_at_query("AT+EPBSEH=?", reply, sizeof(reply), 1) || !bandCaps::parse(reply, bands)) {
				r.result(errInternal); return errInternal;
			}
			return bandCaps::respond(bands,r);
		}
		case 0x21: r.result(0); r.str(1, "MediaTek"); return 0;
		case 0x22: r.result(0); r.str(1, "MT6855"); return 0;
		case 0x23: case 0x3c: r.result(0); r.str(1, "MOLY.NR15.R3.MD700"); return 0;
		case 0x24: { // MSISDN
			if (mt6855_at_query("AT+CNUM", reply, sizeof(reply), 1)) { r.result(errNotProvisioned); return errNotProvisioned; }
			const char *p = atField(reply, "+CNUM:");
			p = p ? strnstr(p, ",\"", strlen(p)) : nullptr;
			unsigned n = 0;
			if (p) { p += 2; while (n < 20 && p[n] && p[n] != '"') n++; }
			if (!n) { r.result(errNotProvisioned); return errNotProvisioned; }
			r.result(0); r.append(1, p, n);
			memset(reply, 0, sizeof(reply));
			return 0;
		}
		case 0x25: { // Get IDs: IMEI
			if (mt6855_at_query("AT+CGSN", reply, sizeof(reply), 1) || atDigits(reply, text, sizeof(text)) != 15) {
				r.result(errInternal); return errInternal;
			}
			// CGSN supplies the IMEI. There is no CDMA ESN in this response.
			r.result(0); r.str(0x11, text);
			memset(text, 0, sizeof(text));
			return 0;
		}
		case 0x53: // Get Current PRL Info: no CDMA preferred roaming list on devonn
			r.result(errDeviceUnsupported); return errDeviceUnsupported;
		case 0x26: { const uint8_t power[2] = {1, 100}; r.result(0); r.append(1, power, 2); return 0; }
		case 0x2d: {
			uint8_t mode;
			if (mt6855_operating_mode(&mode)) { r.result(errInternal); return errInternal; }
			r.result(0); r.append(1, &mode, 1);
			return 0;
		}
		case 0x2e: { // Set Operating Mode
			const uint8_t *m = nullptr;
			for (unsigned off = header; off + 3 <= len; off += 3 + le16(frame + off + 1))
				if (frame[off] == 1 && le16(frame + off + 1) == 1) m = frame + off + 3;
			if (!m) { r.result(errMalformed); return errMalformed; }
			unsigned mode = *m, error = 0;
			uint8_t current = 0xff;
			mt6855_operating_mode(&current);
			if ((mode == 0 && current == 0) || ((mode == 1 || mode == 3) && current == 1)) error = 0;
			else if (mode == 0) error = mt6855_at_query("AT+CFUN=1", reply, sizeof(reply), 0) ? errInternal : 0;
			else if (mode == 1 || mode == 3) error = mt6855_at_query("AT+CFUN=4", reply, sizeof(reply), 0) ? errInternal : 0;
			else if (mode == 4) mt6855AbmSoftReset();
			IOLog("MT6855 qmi: DMS set operating mode %u -> 0x%x\n", mode, error);
			r.result(error);
			if (!error && mode == 4) for (unsigned c = 1; c <= MaxClients && used < capacity; c++) {
				if (!owns(svcMFSE, c)) continue;
				Packet &ind = out[used++]; // MFSE reset notice, as the redfin modem
				indication(ind, svcMFSE, c, 0x0800);
				ind.u8(0x10, 0);
			}
			if (!error && mode <= 1) for (unsigned c = 1; c <= MaxClients && used < capacity; c++) {
				if (!modeReports.enabled(c)) continue;
				Packet &ind = out[used++];
				indication(ind, svcDMS, c, 0x01);
				ind.u8(0x14, mode);
			}
			return error;
		}
		}
		return 0xfffe;
	}

	// DSD describes the available packet system. CREG and signal measurements
	// alone cannot establish one. A transport/read error is distinct from CGATT=0.
	enum : uint8_t { dsdNull = 0, dsdWcdma = 1, dsdGeran = 2, dsdLte = 3, dsdNr = 6 };
	static bool readDsdRat(uint8_t &rat) {
		char reply[400];
		if (mt6855_at_query("AT+CGATT?", reply, sizeof(reply), 1)) return false;
		int attached = mt6855_packet_attach_reply(reply);
		if (attached < 0) return false;
		if (!attached) { rat = dsdNull; return true; }
		mt6855_registration registration;
		if (!mt6855_at_query("AT+CEREG?", reply, sizeof(reply), 1) &&
		    mt6855_registration_reply(reply, "+CEREG:", &registration) &&
		    mt6855_home_or_roaming(registration.state) && mt6855_radio_interface(registration.technology) == 8) {
			rat = dsdLte;
			return true;
		}
		if (!mt6855_at_query("AT+C5GREG?", reply, sizeof(reply), 1) && mt6855_nr_registration_reply(reply, nullptr)) {
			rat = dsdNr;
			return true;
		}
		if (mt6855_at_query("AT+CGREG?", reply, sizeof(reply), 1) ||
		    !mt6855_registration_reply(reply, "+CGREG:", &registration) || !mt6855_home_or_roaming(registration.state))
			return false;
		switch (mt6855_radio_interface(registration.technology)) {
		case 4: rat = dsdGeran; return true;
		case 5: rat = dsdWcdma; return true;
		default: return false;
		}
	}
	static void dsdSystemStatus(Packet &p, uint8_t rat, bool reportNullReason) {
		// TLV 0x10: count, then {3GPP:u32, RAT:u32, unspecified SO mask:u64}.
		uint8_t systems[17] = {1};
		put32(systems + 5, rat);
		p.append(0x10, systems, sizeof(systems));
		if (reportNullReason && rat == dsdNull) {
			uint8_t unspecified[8] = {};
			p.append(0x14, unspecified, sizeof(unspecified));
		}
	}
	unsigned dsd(unsigned cid, unsigned id, const uint8_t *frame, unsigned header, unsigned len, Packet &r) {
		if (id == 0x24) { // Get System Status
			uint8_t rat;
			if (!readDsdRat(rat)) { r.result(errInternal); return errInternal; }
			r.result(0);
			dsdSystemStatus(r, rat, false);
			return 0;
		}
		if (id != 0x25) return 0xfffe;
		// System Status Change defaults to reporting. With a fixed 3GPP
		// family, a family-only subscriber needs just its initial report.
		bool options[4] = {false, true, false, false};
		unsigned seen = 0;
		for (unsigned off = header; off < len;) {
			unsigned type = frame[off], size = le16(frame + off + 1);
			if (type >= 0x10 && type <= 0x13) {
				unsigned i = type - 0x10;
				if ((seen & (1u << i)) || size != 1 || frame[off + 3] > 1) {
					r.result(errMalformed);
					return errMalformed;
				}
				seen |= 1u << i;
				options[i] = frame[off + 3] != 0;
			}
			off += 3 + size;
		}
		// No SO-only transitions are generated, so 0x10 needs no extra state.
		uint32_t bit = 1u << cid;
		dsdFamilyOnly = options[2] ? dsdFamilyOnly | bit : dsdFamilyOnly & ~bit;
		dsdNullReason = options[3] ? dsdNullReason | bit : dsdNullReason & ~bit;
		dsdReports.enable(cid, options[1]);
		r.result(0);
		return 0;
	}

	unsigned nas(unsigned cid, unsigned id, const uint8_t *frame, unsigned header, unsigned len, Packet &r) {
		NetState n;
		switch (id) {
		case 0x03: // Register Indications: 0x13 serving system, 0x18 system info, 0x19 signal info
			for (unsigned off = header; off + 3 <= len; off += 3 + le16(frame + off + 1)) {
				if (le16(frame + off + 1) != 1) continue;
				bool on = frame[off + 3] != 0;
				if (frame[off] == 0x13) servingReports.enable(cid, on);
				if (frame[off] == 0x18) sysInfoReports.enable(cid, on);
				if (frame[off] == 0x19) sigInfoReports.enable(cid, on);
				if (frame[off] == 0x1e) nameReports.enable(cid, on);
			}
			r.result(0);
			return 0;
		case 0x24:
			if (!readNet(n)) { r.result(errInternal); return errInternal; }
			lastRadio = n.serving.radio;
			r.result(0); servingSystem(r, n, false);
			return 0;
		case 0x4d:
			if (!readNet(n)) { r.result(errInternal); return errInternal; }
			lastRadio = n.serving.radio;
			r.result(0); sysInfo(r, n, false);
			return 0;
		case 0x4f:
		case 0x20:
			if (!readNet(n)) { r.result(errInternal); return errInternal; }
			if (!n.signal) { r.result(errNoEffect); return errNoEffect; }
			r.result(0);
			if (id == 0x4f) sigInfo(r, n);
			else { uint8_t s[2] = {(uint8_t)n.rssi, static_cast<uint8_t>(n.serving.radio)}; r.append(1, s, 2); }
			return 0;
		case 0x2c: // Get ACCOLC requires a CDMA access overload class.
			r.result(errDeviceUnsupported); return errDeviceUnsupported;
		case 0x33: // Set System Selection Preference: observe the requested service domain.
			for (unsigned off = header; off < len; off += 3 + le16(frame + off + 1)) {
				if (frame[off] != 0x18 || le16(frame + off + 1) != 4) continue;
				const uint8_t *v = frame + off + 3;
				if (v[1] || v[2] || v[3] || v[0] > 5 || (reportedDomains & (1u << v[0]))) continue;
				reportedDomains |= 1u << v[0];
				IOLog("MT6855 NAS: requested service domain %u\n", (unsigned)v[0]);
			}
			return 0xfffe; // retain the existing selection handling
		case 0x34: { // Get System Selection Preference: automatic, GSM+UMTS+LTE+NR5G
			uint8_t pref[2]; put16(pref, 0x5c);
			r.result(0); r.append(0x11, pref, 2); r.u8(0x16, 0);
			return 0;
		}
		case 0x21: r.result(errNotSupported); return errNotSupported; // network scan (later: AT+COPS=?)
		case 0x44: case 0x39: { // PLMN name / operator name: the network's long name from +COPS (UCS2)
			if (!readNet(n) || !n.name[0]) { r.result(errNotProvisioned); return errNotProvisioned; }
			uint8_t name[64];
			unsigned len = ucs2(name, n.name);
			r.result(0);
			if (id == 0x44) {
				uint8_t e[2 + 4 + 64 + 4 + 64];
				unsigned o = 0;
				e[o++] = 1; e[o++] = 0; // SPN: UCS2, empty
				e[o++] = 1; e[o++] = 0; e[o++] = 0; e[o++] = len; memcpy(e + o, name, len); o += len; // short name
				e[o++] = 1; e[o++] = 0; e[o++] = 0; e[o++] = len; memcpy(e + o, name, len); o += len; // long name
				r.append(0x10, e, o);
			} else {
				uint8_t spn[2 + 40] = {0, (uint8_t)strlen(n.name)};
				memcpy(spn + 2, n.name, strlen(n.name));
				r.append(0x10, spn, 2 + strlen(n.name));
				r.str(0x13, n.name);
			}
			return 0;
		}
		}
		return 0xfffe;
	}

	unsigned uim(unsigned cid, unsigned id, const uint8_t *frame, unsigned header, unsigned len, Packet &r,
	    const uint8_t *param, unsigned paramLen) {
		const uint8_t *file = nullptr, *info = nullptr;
		unsigned fileLen = 0, infoLen = 0;
		for (unsigned off = header; off + 3 <= len; off += 3 + le16(frame + off + 1)) {
			if ((frame[off] == 2 && file) || (frame[off] == 3 && info)) { r.result(errMalformed); return errMalformed; }
			if (frame[off] == 2) { file = frame + off + 3; fileLen = le16(frame + off + 1); }
			if (frame[off] == 3) { info = frame + off + 3; infoLen = le16(frame + off + 1); }
		}
		mt6855_sim sim = {};
		switch (id) {
		case 0x2e: {
			if (paramLen != 4) { r.result(errMalformed); return errMalformed; }
			// UIM Register Events returns the mask actually enabled for this client.
			const uint8_t mask[] = {static_cast<uint8_t>(param[0] & 1), 0, 0, 0};
			cardReports.enable(cid, mask[0] != 0);
			r.result(0);
			r.append(0x10, mask, sizeof(mask));
			return 0;
		}
		case 0x2f:
			if (!readCardStatus(sim)) { r.result(errInternal); return errInternal; }
			r.result(0); r.cardStatus(sim);
			return 0;
		case 0x20: case 0x21: case 0x24: {
			if (id == 0x24) uimAttributes(r, file, fileLen);
			else uimRead(r, id, file, fileLen, info, infoLen);
			unsigned result = le16(r.bytes + 18);
			/* The first native file requests show carrier discovery without logging SIM contents. */
			if (fileLen >= 2 && uimFileReports < 64) {
				++uimFileReports;
				if (r.size >= 25 && r.bytes[20] == 0x10 && le16(r.bytes + 21) == 2) {
					IOLog("MT6855 UIM: msg=%02x file=%04x result=%u sw=%02x%02x\n",
					    id, le16(file), result, r.bytes[23], r.bytes[24]);
				} else {
					IOLog("MT6855 UIM: msg=%02x file=%04x result=%u no card status\n", id, le16(file), result);
				}
			}
			return result;
		}
		case 0x22: case 0x23: case 0x25: case 0x27: case 0x28: case 0x29: case 0x46:
			r.result(errNotSupported); return errNotSupported; // writes, PIN changes: protected
		}
		return 0xfffe;
	}

	unsigned voice(unsigned cid, unsigned id, Packet &r, const uint8_t *param, unsigned paramLen,
	    const uint8_t *notify, unsigned notifyLen) {
		switch (id) {
		case 0x2f: {
			mt6855_calls list = {};
			if (mt6855_voice_calls(&list)) { r.result(errInternal); return errInternal; }
			r.result(0); r.calls(0x10, list, nullptr, lastRadio);
			return 0;
		}
		case 0x03:
			if (notify && (notifyLen != 1 || *notify > 1)) { r.result(errMalformed); return errMalformed; }
			if (notify) {
				if (*notify) subscriptions[cid].enabled = true;
				else subscriptions[cid] = {};
			}
			r.result(0);
			return 0;
		case 0x20: case 0x21: case 0x22: {
			uint8_t callID = 0;
			int error;
			if (id == 0x20) {
				if (!paramLen || paramLen > 40 || memchr(param, 0, paramLen)) { r.result(errInvalidArg); return errInvalidArg; }
				char number[41] = {};
				memcpy(number, param, paramLen);
				error = mt6855_voice_dial(number, &callID);
				memset(number, 0, sizeof(number));
			} else {
				if (paramLen != 1) { r.result(errMalformed); return errMalformed; }
				callID = param[0];
				error = mt6855_voice_control(callID, id == 0x22);
			}
			IOLog("MT6855 qmi: VOICE %s -> %d\n", id == 0x20 ? "dial" : id == 0x21 ? "end" : "answer", error);
			r.result(error ? errInternal : 0);
			if (!error) r.append(0x10, &callID, 1);
			return error ? errInternal : 0;
		}
		case 0x29: case 0x2a: { // start / stop continuous DTMF
			if (id == 0x29) {
				if (paramLen < 2) { r.result(errMalformed); return errMalformed; }
				char cmd[16], reply[200];
				char digit = (char)param[1];
				if (!((digit >= '0' && digit <= '9') || digit == '*' || digit == '#' || (digit >= 'A' && digit <= 'D'))) {
					r.result(errInvalidArg); return errInvalidArg;
				}
				snprintf(cmd, sizeof(cmd), "AT+VTS=%c", digit);
				if (mt6855_at_query(cmd, reply, sizeof(reply), 1)) { r.result(errInternal); return errInternal; }
			}
			r.result(0);
			if (paramLen) r.append(0x10, param, 1);
			return 0;
		}
		}
		return 0xfffe;
	}

	/* WDS: one default bearer on pdp_ip0, brought up with CommCenter's APN. */
	static bool isWdsProfile(unsigned id) { return id == 0xc8 || id == 0x28; }
	static unsigned parseAttachProfile(const uint8_t *frame, unsigned start, unsigned end,
	    char (&apn)[100], unsigned &action) {
		/* The factory has one initial LTE attach profile. This subset requests
		 * a complete replacement with no credentials or other profile options. */
		unsigned seen = 0;
		for (unsigned off = start; off < end; off += 3 + le16(frame + off + 1)) {
			unsigned n = le16(frame + off + 1);
			const uint8_t *v = frame + off + 3;
			unsigned bit;
			switch (frame[off]) {
			case 0x11: bit = 1; if (n != 1 || v[0] != 3) return errNotSupported; break;
			case 0x14:
				bit = 2;
				if (!n || n >= sizeof(apn) || memchr(v, 0, n)) return errMalformed;
				memcpy(apn, v, n);
				break;
			case 0x1d: bit = 4; if (n != 1 || v[0] != 1) return errNotSupported; break;
			case 0x1f: bit = 8; if (n != 1 || v[0] != 0) return errNotSupported; break;
			case 0x90: bit = 16; if (n != 1 || v[0] != 0) return errNotSupported; break;
			case 0x91:
				bit = 32;
				if (n != 4 || (v[0] != 1 && v[0] != 2) || v[1] || v[2] || v[3]) return errNotSupported;
				action = v[0];
				break;
			default: return errNotSupported;
			}
			if (seen & bit) return errMalformed;
			seen |= bit;
		}
		return seen == 63 ? 0 : errNotSupported;
	}
	/* Only the fixed-size numeric fields in Qualcomm's WDS IDL are eligible
	 * for tracing. Variable-length APN and credential fields are never read. */
	void reportWdsProfile(unsigned id, const uint8_t *frame, unsigned header, unsigned len) {
		unsigned &count = profileReports[id == 0xc8 ? 0 : 1];
		if (count >= 16) return;
		++count;
		auto scalar = [&](unsigned tag, unsigned width, unsigned maximum, unsigned byte = 0) -> int {
			int result = -1;
			for (unsigned off = header; off < len; off += 3 + le16(frame + off + 1)) {
				if (frame[off] != tag) continue;
				if (result != -1 || le16(frame + off + 1) != width) return -1;
				const uint8_t *v = frame + off + 3;
				if ((width == 4 && (v[1] || v[2] || v[3])) || v[byte] > maximum) return -1;
				result = v[byte];
			}
			return result;
		};
		if (id == 0xc8) {
			IOLog("MT6855 WDS attach profile: pdp=%d authPref=%d pco=%d append=%d action=%d\n",
			    scalar(0x11, 1, 4), scalar(0x1d, 1, 3), scalar(0x1f, 1, 1),
			    scalar(0x90, 1, 1), scalar(0x91, 4, 2));
		} else {
			int family = scalar(1, 2, 2);
			IOLog("MT6855 WDS modify profile: family=%d index=%d pdn3gpp2=%d pcscf3gpp2=%d rat3gpp2=%d auth3gpp2=%d append3gpp2=%d\n",
			    family, scalar(1, 2, 255, 1), family == 1 ? scalar(0xa2, 1, 3) : -1,
			    family == 1 ? scalar(0xa3, 1, 1) : -1, family == 1 ? scalar(0xa8, 1, 3) : -1,
			    family == 1 ? scalar(0x9a, 1, 3) : -1, family == 1 ? scalar(0xf0, 1, 1) : -1);
		}
	}
	static void putIPv4(uint8_t *p, uint32_t networkOrder) { // QMI: u32 1.2.3.4 = 0x01020304, little endian
		const uint8_t *b = reinterpret_cast<const uint8_t *>(&networkOrder);
		p[0] = b[3]; p[1] = b[2]; p[2] = b[1]; p[3] = b[0];
	}
	unsigned setFallbackProfile(const uint8_t *frame, unsigned start, unsigned end) {
		FallbackProfile profile = {};
		unsigned seen = 0, append = 0;
		for (unsigned off = start; off < end; off += 3 + le16(frame + off + 1)) {
			const uint8_t *v = frame + off + 3;
			unsigned n = le16(frame + off + 1), bit = 0;
			switch (frame[off]) {
			case 1:
				bit = 1;
				if (n != 2 || v[0] != 1 || v[1] != 255) return errMalformed;
				break;
			case 0xa1:
				bit = 2;
				if (!lteAttach::validApn(reinterpret_cast<const char *>(v),n)) return errMalformed;
				memcpy(profile.apn,v,n);
				break;
			case 0xa2: case 0x9a: case 0xa3: case 0xa8: case 0xf0:
				bit = frame[off] == 0xa2 ? 4 : frame[off] == 0x9a ? 8 :
				    frame[off] == 0xa3 ? 16 : frame[off] == 0xa8 ? 32 : 64;
				if (n != 1) return errMalformed;
				if (frame[off] == 0xa2) { if (v[0] > 2) return errInvalidArg; profile.pdp = v[0]; }
				if (frame[off] == 0x9a) { if (v[0] > 3) return errInvalidArg; profile.auth = v[0]; }
				if (frame[off] == 0xa3) { if (v[0] > 1) return errInvalidArg; profile.pcscf = v[0]; }
				if (frame[off] == 0xa8 && v[0] != 2) return errNotSupported;
				if (frame[off] == 0xf0) { if (v[0] > 1) return errInvalidArg; append = v[0]; }
				break;
			default: return errNotSupported;
			}
			if (seen & bit) return errMalformed;
			seen |= bit;
		}
		if (seen != 127) return errNotSupported;
		unsigned count = append ? fallbackProfileCount : 0;
		if (count == sizeof(fallbackProfiles) / sizeof(fallbackProfiles[0])) return errInternal;
		if (!append) memset(fallbackProfiles,0,sizeof(fallbackProfiles));
		fallbackProfiles[count] = profile;
		fallbackProfileCount = count + 1;
		return 0;
	}
	void reportDataStatus(bool connected, Packet *out, unsigned capacity, unsigned &used) {
		const uint8_t status[2] = {static_cast<uint8_t>(connected ? 2 : 1), 0};
		for (unsigned c = 1; c <= MaxClients && used < capacity; c++) {
			if (!owns(svcWDS, c)) continue;
			Packet &ind = out[used++];
			indication(ind, svcWDS, c, 0x22);
			ind.append(1, status, sizeof(status));
		}
	}
	unsigned wds(unsigned cid, unsigned id, const uint8_t *frame, unsigned header, unsigned len, Packet &r,
	    Packet *out, unsigned capacity, unsigned &used) {
		uint32_t dataIP = 0, dataDNS[2] = {};
		if (id == 0x22 || id == 0x2d) mt6855_data_settings(&dataIP, dataDNS);
		switch (id) {
		case 0: // WDS reset closes this client's outstanding transactions.
			if (pendingAttach.cid == cid) pendingAttach.cancelled = true;
			return 0xfffe;
		case 2: { // WDS Abort, TLV 1 contains the original transaction ID.
			if (!pendingAttach.cid) return 0xfffe;
			if (len != header + 5 || frame[header] != 1 || le16(frame + header + 1) != 2) {
				r.result(errMalformed); return errMalformed;
			}
			if (pendingAttach.cid != cid || pendingAttach.txn != le16(frame + header + 3)) {
				r.result(0x16); return 0x16; // invalid transaction ID
			}
			r.result(0);
			// Keep the cancelled completion queued if only the abort reply fits.
			if (used < capacity) finishAttach(out[used++], 4); // QMI aborted
			else pendingAttach.cancelled = true;
			return 0;
		}
		case 0x03: { // WDS Indication Register, report_lte_attach_params
			int requested = -1;
			for (unsigned off = header; off < len; off += 3 + le16(frame + off + 1)) {
				if (frame[off] != 0x22) continue;
				if (requested != -1 || le16(frame + off + 1) != 1 || frame[off + 3] > 1) {
					r.result(errMalformed);
					return errMalformed;
				}
				requested = frame[off + 3];
			}
			if (requested == -1) return 0xfffe;
			attachReports.enable(cid, requested != 0);
			r.result(0);
			return 0;
		}
		case 0xc8: { // Set Attach Profile Info
			reportWdsProfile(id, frame, header, len);
			unsigned txn = le16(frame + 7), action = 0;
			char apn[100] = {};
			unsigned error = parseAttachProfile(frame, header, len, apn, action);
			if (pendingAttach.cid) {
				if (pendingAttach.cid == cid && pendingAttach.txn == txn) {
					if (!error && action == 2 && !strcmp(apn,pendingAttach.apn)) {
						--used; return MT6855_ATTACH_PENDING;
					}
					pendingAttach = {};
					error = errInvalidArg;
				} else if (!error) error = 0x17; // another attach is still outstanding
			} else if (!error && attachStep && action == 2) {
				uint64_t span;
				nanoseconds_to_absolutetime(4500000000ULL, &span);
				uint64_t deadline = mach_absolute_time() + span;
				uint32_t epoch = 0;
				error = attachStep(apn, &epoch, deadline, false);
				if (error == MT6855_ATTACH_PENDING) {
					pendingAttach.cid = cid; pendingAttach.txn = txn;
					pendingAttach.epoch = epoch; pendingAttach.deadline = deadline;
					strlcpy(pendingAttach.apn, apn, sizeof(pendingAttach.apn));
					if (!loggedAttachWait) {
						IOLog("MT6855 WDS: waiting for initial attach readiness on the outstanding transaction\n");
						loggedAttachWait = true;
					}
					--used; return error;
				}
			} else if (!error) error = mt6855_initial_attach(apn, action);
			r.result(error);
			return error;
		}
		case 0x28: { // Modify Profile Settings: the addressed 3GPP/3GPP2 profile
			reportWdsProfile(id, frame, header, len);
			for (unsigned off = header; off < len; off += 3 + le16(frame + off + 1)) {
				if (frame[off] != 1) continue;
				if (le16(frame + off + 1) != 2) { r.result(errMalformed); return errMalformed; }
				if (frame[off+3] == 1 && frame[off+4] == 0xff) {
					// iOS uses 255 with a replace/append flag for its eHRPD
					// fallback list, independently of the active LTE attach APN.
					int rat = -1, append = -1;
					for (unsigned t = header; t < len; t += 3 + le16(frame + t + 1)) {
						if (frame[t] != 0xa8 && frame[t] != 0xf0) continue;
						int &field = frame[t] == 0xa8 ? rat : append;
						if (field >= 0 || le16(frame + t + 1) != 1) {
							r.result(errMalformed); return errMalformed;
						}
						field = frame[t+3];
					}
					if (rat == 2 && append >= 0) {
						unsigned error = setFallbackProfile(frame,header,len);
						r.result(error); return error;
					}
					// Ordinary DS profile numbering excludes slot 255.
					const uint8_t invalidNumber[] = {5,0};
					r.result(errExtendedInternal);
					r.append(0xe0, invalidNumber, sizeof(invalidNumber));
					return errExtendedInternal;
				}
				unsigned error = wdsProfiles.modify(frame, header, len);
				r.result(error);
				if (error == errExtendedInternal) { const uint8_t invalidNumber[] = {5,0}; r.append(0xe0, invalidNumber, sizeof(invalidNumber)); }
				return error;
			}
			r.result(errMalformed); return errMalformed;
		}
		case 0x27: { // Create Profile: the new identifier {type, index} in TLV 0x01
			unsigned family = 0, index = 0;
			unsigned error = wdsProfiles.create(frame, header, len, family, index);
			IOLog("MT6855 WDS create profile: type %u -> index %u, error 0x%x\n", family, error ? 0 : index, error);
			r.result(error);
			if (!error) { const uint8_t ident[2] = {(uint8_t)family, (uint8_t)index}; r.append(1, ident, sizeof(ident)); }
			return error;
		}
		case 0xc7: { // Modify Profile Settings as CommCenter sends it right after Create Profile: TLV 0x01 {type,
			// index}, 0x14 APN, 0x11 PDP type (the same layout as 0x28, used for its own per-call profiles)
			unsigned error = wdsProfiles.modify(frame, header, len);
			unsigned family = 0, index = 0;
			MT6855WdsProfiles::identifier(frame, header, len, family, index);
			IOLog("MT6855 WDS profile %u/%u settings -> 0x%x\n", family, index, error);
			r.result(error);
			if (error == errExtendedInternal) { const uint8_t invalidNumber[] = {5,0}; r.append(0xe0, invalidNumber, sizeof(invalidNumber)); }
			return error;
		}
		case 0x29: { // Delete Profile
			unsigned error = wdsProfiles.remove(frame, header, len);
			r.result(error);
			if (error == errExtendedInternal) { const uint8_t invalidNumber[] = {5,0}; r.append(0xe0, invalidNumber, sizeof(invalidNumber)); }
			return error;
		}
		case 0x2a: { // Get Profile List: TLV 0x01 count, then {type, index, name length, name}
			int family = -1;
			for (unsigned off = header; off < len; off += 3 + le16(frame + off + 1))
				if (frame[off] == 0x10 && le16(frame + off + 1) == 1) family = frame[off + 3];
			uint8_t list[1 + MT6855WdsProfiles::Slots * (3 + 32)]; unsigned n = 1; list[0] = 0;
			for (unsigned i = 0; i < MT6855WdsProfiles::Slots; i++) {
				const MT6855WdsProfile &p = wdsProfiles.slot[i];
				if (!p.used || (family >= 0 && p.family != family)) continue;
				unsigned nameLength = (unsigned)strlen(p.name); if (nameLength > 32) nameLength = 32;
				list[n++] = p.family; list[n++] = (uint8_t)(i + 1); list[n++] = (uint8_t)nameLength;
				memcpy(list + n, p.name, nameLength); n += nameLength; list[0]++;
			}
			r.result(0); r.append(1, list, n);
			return 0;
		}
		case 0x2b: { // Get Profile Settings
			unsigned family = 0, index = 0;
			MT6855WdsProfile *p = MT6855WdsProfiles::identifier(frame, header, len, family, index) ?
			    wdsProfiles.find(family, index) : nullptr;
			if (!p) { r.result(errExtendedInternal); const uint8_t invalidNumber[] = {5,0}; r.append(0xe0, invalidNumber, sizeof(invalidNumber)); return errExtendedInternal; }
			r.result(0); r.str(0x10, p->name); r.u8(0x11, p->pdp); r.str(0x14, p->apn); r.str(0x1b, p->user); r.u8(0x1d, p->auth);
			return 0;
		}
		case 0x3e: // Read Mobile IP Profile: devonn has no CDMA Mobile IP profile store.
			r.result(errDeviceUnsupported); return errDeviceUnsupported;
		case 0xcd: // Delete All Profiles is an asynchronous profile-store operation.
			r.result(errNotSupported);
			return errNotSupported;
		case 0x85: // Get LTE Attach Parameters
			return lteAttach::respond(r, len != header, mt6855_at_query);
		case 0x20: { // Start Network Interface
			char apn[101] = {};
			int profileIndex = -1, family = 4;
			for (unsigned off = header; off < len; off += 3 + le16(frame + off + 1)) {
				if (frame[off] == 0x31 && le16(frame + off + 1) == 1) { profileIndex = frame[off + 3]; continue; }
				if (frame[off] == 0x19 && le16(frame + off + 1) == 1) { family = frame[off + 3]; continue; }
				if (frame[off] != 0x14) continue;
				unsigned n = le16(frame + off + 1);
				if (apn[0] || !n || n >= sizeof(apn) || memchr(frame + off + 3, 0, n)) {
					r.result(errMalformed);
					return errMalformed;
				}
				memcpy(apn, frame + off + 3, n);
			}
			if (!apn[0] && profileIndex >= 0) {
				const MT6855WdsProfile *p = wdsProfiles.find(0, (unsigned)profileIndex);
				if (!p) p = wdsProfiles.find(2, (unsigned)profileIndex);
				if (p) strlcpy(apn, p->apn, sizeof(apn));
			}
			if (family == 6) {
				// The MediaTek bearer is published to iOS as IPv4 only (pdp_ip0 has no IPv6 configuration path yet).
				IOLog("MT6855 qmi: WDS start network IPv6 (%s) refused: IPv4-only bearer\n", apn[0] ? "apn" : "default");
				r.result(0x0e);
				uint8_t reason[2]; put16(reason, 1);
				r.append(0x10, reason, sizeof(reason));
				return 0x0e;
			}
			if (dataHandles[cid] && mt6855_data_owns(dataHandles[cid])) {
				r.result(errNoEffect);
				return errNoEffect;
			}
			dataHandles[cid] = 0;
			uint32_t handle = 0;
			int error = mt6855_data_connect(apn[0] ? apn : nullptr, &handle);
			IOLog("MT6855 qmi: WDS start network -> %d, owned %u\n", error, !!handle);
			if (error == EBUSY || (!error && !handle)) {
				unsigned result = error ? 0x17 /* device in use */ : errNoEffect;
				r.result(result);
				return result;
			}
			if (error) {
				r.result(0x0e); // call failed
				uint8_t reason[2]; put16(reason, 1); // unspecified
				r.append(0x10, reason, sizeof(reason));
				return 0x0e;
			}
			dataHandles[cid] = handle;
			uint8_t value[4]; put32(value, handle);
			r.result(0); r.append(1, value, sizeof(value));
			reportDataStatus(true, out, capacity, used);
			return 0;
		}
		case 0x21: { // Stop Network Interface
			const uint8_t *v = nullptr;
			bool autoconnect = false;
			for (unsigned off = header; off < len; off += 3 + le16(frame + off + 1)) {
				unsigned type = frame[off], size = le16(frame + off + 1);
				if (type == 1 && size == 4 && !v) {
					v = frame + off + 3;
				} else if (type == 0x10 && size == 1 && !autoconnect && frame[off + 3] <= 1) {
					autoconnect = true;
					if (frame[off + 3]) {
						r.result(errNotSupported); // no persistent modem policy change
						return errNotSupported;
					}
				} else {
					r.result(errMalformed);
					return errMalformed;
				}
			}
			if (!v) { r.result(errMalformed); return errMalformed; }
			uint32_t handle = le16(v) | (static_cast<uint32_t>(le16(v + 2)) << 16);
			if (!handle || handle == UINT32_MAX || handle != dataHandles[cid]) {
				r.result(9); // invalid handle
				return 9;
			}
			unsigned result = mt6855_data_disconnect(handle);
			if (!result || !mt6855_data_owns(handle)) dataHandles[cid] = 0;
			r.result(result);
			if (!result) reportDataStatus(false, out, capacity, used);
			return result;
		}
		case 0x22: { r.result(0); r.u8(1, dataIP ? 2 : 1); return 0; }
		case 0x2d: { // Get Current (runtime) Settings
			if (!dataIP) { r.result(0x0f /* out of call */); return 0x0f; }
			uint8_t v[4];
			r.result(0);
			putIPv4(v, dataIP); r.append(0x1e, v, 4);
			r.append(0x20, v, 4); // point-to-point: the gateway is our own address
			put32(v, 0xffffffff); r.append(0x21, v, 4);
			if (dataDNS[0]) { putIPv4(v, dataDNS[0]); r.append(0x15, v, 4); }
			if (dataDNS[1]) { putIPv4(v, dataDNS[1]); r.append(0x16, v, 4); }
			put32(v, 1500); r.append(0x29, v, 4);
			r.u8(0x2b, 4);
			return 0;
		}
		}
		return 0xfffe;
	}

	static void configureSms() {
		char reply[200];
		if (smsConfigured) return;
		int a = mt6855_at_query("AT+CMGF=0", reply, sizeof(reply), 0);
		int b = mt6855_at_query("AT+CNMI=2,2,0,0,0", reply, sizeof(reply), 0);
		smsConfigured = !a && !b;
		IOLog("MT6855 qmi: SMS host delivery %s (CMGF %d, CNMI %d)\n", smsConfigured ? "enabled" : "not enabled", a, b);
	}

	/* WMS over +CMGS / +CMT (PDU mode, CNMI 2,2: incoming messages routed to us, no storage). */
	unsigned wms(unsigned cid, unsigned id, const uint8_t *frame, unsigned header, unsigned len, Packet &r,
	    const uint8_t *param, unsigned paramLen) {
		char reply[200];
		switch (id) {
		case 0x01: // Set Event Report: TLV 0x10 new MT message indicator
			for (unsigned off = header; off + 3 <= len; off += 3 + le16(frame + off + 1))
				if (frame[off] == 0x10 && le16(frame + off + 1) == 1) {
					if (frame[off + 3]) smsReports |= 1u << cid; else smsReports &= ~(1u << cid);
				}
			configureSms();
			r.result(0);
			return 0;
		case 0x20: { // Raw Send: format u8, length u16, PDU (SMSC prefix first)
			if (!param || paramLen < 4 || le16(param + 1) + 3u > paramLen) { r.result(errMalformed); return errMalformed; }
			if (param[0] != 6) { r.result(errNotSupported); return errNotSupported; }
			int reference = 0;
			int error = mt6855_sms_send(param + 3, le16(param + 1), &reference);
			if (error) { r.result(0x2b /* message delivery failure */); return 0x2b; }
			uint8_t mr[2]; put16(mr, reference);
			r.result(0); r.append(1, mr, 2);
			return 0;
		}
		case 0x37: r.result(0); return 0; // Send Ack: CNMI 2,2 with CSMS 0 needs none
		case 0x47: // Indication Register (0x13: service ready events)
			configureSms();
			r.result(0);
			return 0;
		case 0x5c: { // Get Service Ready Status: 3GPP ready
			configureSms();
			r.result(0); r.u8(0x11, 1); // CommCenter parses TLV 0x11 as a 1-byte ReadyStatus (1 = 3GPP)
			return 0;
		}
		case 0x4a: r.result(0); r.u8(0x10, 4); return 0; // transport network registration: full service
		case 0x40: r.result(0); r.u8(0x10, 0); return 0; // domain preference: CS preferred (SMS over SGs)
		case 0x22: case 0x24: case 0x31: case 0x21: case 0x23:
			r.result(errNotSupported); return errNotSupported; // no message storage
		}
		(void)paramLen;
		return 0xfffe;
	}

	// The virtual baseband implements neither optional BSP feature (including
	// MultiPDN). Disabling them is already satisfied; enabling remains unsupported.
	unsigned bspSettings(const uint8_t *tlvs, unsigned length) {
		if (!length) return errMalformed;
		int requested[2] = {-1, -1};
		for (unsigned off = 0; off < length;) {
			// handle() already checked every TLV boundary.
			unsigned tag = tlvs[off], size = le16(tlvs + off + 1);
			off += 3;
			if (tag == 0x10 || tag == 0x11) {
				unsigned field = tag - 0x10;
				if (requested[field] >= 0 || size != 1) return errMalformed;
				if (tlvs[off] > 1) return errInvalidArg;
				requested[field] = tlvs[off];
			} else return errNotSupported;
			off += size;
		}
		for (unsigned field = 0; field < 2; ++field) {
			if (requested[field] < 0) continue;
			unsigned value = static_cast<unsigned>(requested[field]);
			unsigned mask = 1u << value;
			if (bspSettingsReported[field] & mask) continue;
			bspSettingsReported[field] |= mask;
			IOLog("MT6855 qmi: BSP 0xe00d tag 0x%02x requested %u %s\n", 0x10 + field, value,
			    value ? "unsupported" : "already disabled");
		}
		return requested[0] == 1 || requested[1] == 1 ? errNotSupported : 0;
	}

	/* Apple's own services, as answered on redfin (abp-policy.voice.conf). */
	unsigned apple(unsigned svc, unsigned cid, unsigned id, Packet &r, const uint8_t *param, unsigned paramLen,
	    Packet *out, unsigned capacity, unsigned &used, const uint8_t *tlvs, unsigned length) {
		if (svc == svcBSP) {
			if (id == 0xb00c) { // activation: answer now, indicate the SIM identity once the radio has service
				r.result(0);
				activationPending |= 1u << cid;
				activationWait = 0;
				return 0;
			}
			if (id == 0xb001) {
				const uint8_t chip[] = {0x00,0xe1,0x40,0x95,0x00,0x78,0x56,0x34,0x12};
				r.result(0); r.append(1, chip + 1, 8);
				return 0;
			}
			if (id == 0xa000) { // carrier bundle segments: acknowledge each, report completion on the last
				if (paramLen < 6) { r.result(0); return 0; }
				uint8_t next[2]; put16(next, le16(param + 2) + 1);
				r.result(0); r.append(0x40, next, 2);
				if (le16(param + 2) + 1 == le16(param + 4) && used < capacity) {
					Packet &ind = out[used++];
					indication(ind, svcBSP, cid, 0xa001);
					const uint8_t done[2] = {param[0], 0};
					ind.append(1, done, 2);
					ind.u8(0x10, 1);
				}
				return 0;
			}
			if (id == 0xe00d) {
				unsigned error = bspSettings(tlvs, length);
				r.result(error);
				return error;
			}
			if ((id == 0xb004 || id == 0xe014) && false) { // as on redfin these answer "not supported" (see PLAN)
				const uint8_t zero[2] = {0, 0};
				r.result(0);
				r.append(1, zero, 2);
				if (id == 0xb004) { r.append(0x10, zero, 2); r.append(0x11, zero, 2); r.append(0x13, zero, 2); }
				return 0;
			}
			r.result(errNotSupported);
			return errNotSupported;
		}
		if (svc == 0xe1 || svc == 0xe4 || svc == 0xe7) { r.result(0); return 0; }
		r.result(errNotSupported);
		return errNotSupported;
	}

	void finishAttach(Packet &reply, unsigned error) {
		reply.start(svcWDS, pendingAttach.cid, 2, pendingAttach.txn, 0xc8);
		reply.result(error);
		note(svcWDS,0xc8,error,nullptr,0,0);
		pendingAttach = {};
	}

public:
	// Reinitialize the existing storage. A value-assignment reset creates a
	// 9 KiB temporary on the small kernel stack, including in USB diagnostics.
	// Callers must release any owned data handles before resetting the server.
	void reset() {
		this->~VoiceQMUX();
		new (this) VoiceQMUX();
	}
	void enableAttachPolling(decltype(attachStep) step) { attachStep = step; }

	void pollInitialAttach(Packet *out, unsigned capacity, unsigned &used) {
		if (!pendingAttach.cid || used >= capacity) return;
		unsigned error = 0x4a;
		if (pendingAttach.cancelled) error = 4;
		else if (mach_absolute_time() < pendingAttach.deadline)
			error = attachStep(pendingAttach.apn, &pendingAttach.epoch, pendingAttach.deadline, true);
		if (error != MT6855_ATTACH_PENDING) finishAttach(out[used++],error);
	}

	void forgetDataHandles() {
		for (unsigned cid = 1; cid <= MaxClients; cid++) {
			if (dataHandles[cid]) mt6855_data_forget(dataHandles[cid]);
			dataHandles[cid] = 0;
		}
	}
	bool wantsStatus(unsigned cid) const {
		return cid <= MaxClients && owns(svcVOICE, cid) && subscriptions[cid].enabled;
	}
	bool needsCallStatus(bool refresh) const {
		for (unsigned cid = 1; cid <= MaxClients; cid++)
			if (wantsStatus(cid) && (refresh || !subscriptions[cid].sampled)) return true;
		return false;
	}

	// Advance baselines only when all changed indications fit in the outgoing FIFO.
	bool enqueueCallStatus(const mt6855_calls &calls, Packet *packets, unsigned capacity, unsigned &used) {
		unsigned pending[MaxClients], count = 0;
		for (unsigned cid = 1; cid <= MaxClients; cid++) {
			const Subscription &s = subscriptions[cid];
			if (wantsStatus(cid) && (!s.sampled || memcmp(&s.previous, &calls, sizeof(calls))))
				pending[count++] = cid;
		}
		if (used > capacity || count > capacity - used) return false;
		for (unsigned i = 0; i < count; i++) {
			unsigned cid = pending[i];
			Subscription &s = subscriptions[cid];
			Packet &packet = packets[used++];
			indication(packet, svcVOICE, cid, 0x2e);
			packet.calls(1, calls, s.sampled ? &s.previous : nullptr, lastRadio);
			s.previous = calls;
			s.sampled = true;
		}
		return true;
	}

	bool pollCardStatus(Packet *packets, unsigned capacity, unsigned &used) {
		return cardReports.poll(packets, capacity, used, readCardStatus,
		    [](Packet &p, unsigned cid, const mt6855_sim &card) {
			    p.start(svcUIM, cid, 4, 0, 0x32);
			    p.cardStatus(card);
		    });
	}

	bool pollModeStatus(Packet *packets, unsigned capacity, unsigned &used) {
		return modeReports.poll(packets, capacity, used,
		    [](uint8_t &mode) { return mt6855_operating_mode(&mode) == 0; },
		    [](Packet &p, unsigned cid, uint8_t mode) {
			    p.start(svcDMS, cid, 4, 0, 1);
			    p.append(0x14, &mode, 1);
		    });
	}

	bool pollNetwork(Packet *packets, unsigned capacity, unsigned &used) {
		unsigned &radio = lastRadio;
		auto read = [&radio](NetState &n) { bool ok = readNet(n); if (ok) radio = n.serving.radio; return ok; };
		bool ok = sysInfoReports.poll(packets, capacity, used, read,
		    [](Packet &p, unsigned cid, const NetState &n) { p.start(svcNAS, cid, 4, 0, 0x4e); sysInfo(p, n, true); });
		ok &= attachReports.poll(packets, capacity, used,
		    [](lteAttach::Parameters &current) { return lteAttach::sample(current, mt6855_at_query); },
		    [](Packet &p, unsigned cid, const lteAttach::Parameters &current) {
			    p.start(svcWDS, cid, 4, 0, 0xc6);
			    p.u8(1, current.apn[0] != 0);
			    lteAttach::encode(p, current);
		    });
		ok &= sigInfoReports.poll(packets, capacity, used, read,
		    [](Packet &p, unsigned cid, const NetState &n) { p.start(svcNAS, cid, 4, 0, 0x51); sigInfo(p, n); });
		ok &= nameReports.poll(packets, capacity, used, read,
		    [](Packet &p, unsigned cid, const NetState &n) { p.start(svcNAS, cid, 4, 0, 0x61); plmnName(p, n); });
		ok &= servingReports.poll(packets, capacity, used, read,
		    [](Packet &p, unsigned cid, const NetState &n) { p.start(svcNAS, cid, 4, 0, 0x24); servingSystem(p, n, true); });
		ok &= dsdReports.poll(packets, capacity, used, readDsdRat,
		    [this](Packet &p, unsigned cid, uint8_t rat) {
			    p.start(svcDSD, cid, 4, 0, 0x26);
			    dsdSystemStatus(p, rat, (dsdNullReason & (1u << cid)) != 0);
		    }, dsdFamilyOnly);
		return ok;
	}

	/* redfin 1084: deliver the BSP activation indication only once the modem has service
	 * (or after 45 s), so CommCenter's activation runs with registration known. */
	bool pollActivation(Packet *packets, unsigned capacity, unsigned &used) {
		// CommCenter turns the radio on only after this indication, and the SIM gives its IMSI only with the
		// radio on: an indication sent at the 45 s mark has no identity. Repeat it once the IMSI is readable,
		// or CommCenter keeps no subscriber MCC/MNC, never settles roaming and never activates data.
		if (activationRepeat && !activationPending && ++activationRepeatWait % 4 == 0) {
			uint8_t probe[8] = {};
			bool identity = imsi(probe);
			memset(probe, 0, sizeof(probe));
			if (identity) { activationPending = activationRepeat; activationRepeat = 0; activationWait = 180; }
		}
		if (!activationPending || used >= capacity) return true;
		NetState n;
		bool service = readNet(n) && n.serving.registration == 1;
		if (!service && ++activationWait < 180) return true;
		for (unsigned cid = 1; cid <= MaxClients && used < capacity; cid++) {
			if (!(activationPending & (1u << cid))) continue;
			activationPending &= ~(1u << cid);
			if (!owns(svcBSP, cid)) continue;
			Packet &ind = packets[used++];
			indication(ind, svcBSP, cid, 0xb00c);
			const uint8_t fixed[] = {0x01,1,0,0, 0x4f,1,0,2, 0x50,1,0,2, 0x56,1,0,1, 0x57,1,0,1};
			ind.appendRaw(fixed, sizeof(fixed));
			// ActivationIccidSlot1 and ActivationImsiSlot1 are fixed arrays in
			// Apple's parser (10 and 8 bytes), with no embedded length prefix.
			// A prefix becomes identity digits: {8,0,...} changes the MCC to 080.
			uint8_t id10[10] = {}, id8[8] = {};
			bool haveIccid = iccid(id10), haveImsi = imsi(id8);
			if (!haveImsi) activationRepeat |= 1u << cid;
			if (haveIccid) ind.append(0x42, id10, sizeof(id10));
			if (haveImsi) ind.append(0x43, id8, sizeof(id8));
			memset(id10, 0, sizeof(id10)); memset(id8, 0, sizeof(id8));
			IOLog("MT6855 qmi: BSP activation indicated to client %u (%s, identity %s)\n", cid,
			    service ? "radio in service" : "45 s without service",
			    haveIccid && haveImsi ? "included" : haveImsi ? "IMSI only" : "absent");
		}
		return true;
	}

	unsigned smsRetry = 0;
	bool pollMessages(Packet *packets, unsigned capacity, unsigned &used) {
		// The modem refuses CMGF/CNMI until its SMS stack is ready after SIM init: retry every 5 s.
		if (smsReports && !smsConfigured && ++smsRetry % 20 == 0) configureSms();
		while (smsReports && used < capacity) {
			unsigned cid = 1;
			while (cid <= MaxClients && !((smsReports & (1u << cid)) && owns(svcWMS, cid))) cid++;
			if (cid > MaxClients) return true;
			uint8_t pdu[200], mt[8 + 200];
			unsigned length;
			if (mt6855_sms_pop(pdu, sizeof(pdu), &length)) return true;
			// +CMT carries the SMSC address first; the transfer-route TLV holds the TPDU only.
			unsigned smsc = 1u + pdu[0];
			if (smsc >= length) continue;
			memmove(pdu, pdu + smsc, length - smsc);
			length -= smsc;
			Packet &p = packets[used++];
			indication(p, svcWMS, cid, 0x01);
			mt[0] = 1; // no ack required
			put32(mt + 1, smsTransaction++);
			mt[5] = 6; // GSM/WCDMA point-to-point
			put16(mt + 6, length);
			memcpy(mt + 8, pdu, length);
			p.append(0x11, mt, 8 + length);
			p.u8(0x12, 1); // message mode GW
			memset(pdu, 0, sizeof(pdu));
			memset(mt, 0, sizeof(mt));
			IOLog("MT6855 qmi: incoming SMS indicated to WMS client %u\n", cid);
		}
		return true;
	}

	// A released client ID can be reused before outstanding reads drain the FIFO.
	void discardInactiveStatus(Packet *packets, unsigned &used) const {
		unsigned kept = 0;
		for (unsigned i = 0; i < used; i++) {
			const Packet &packet = packets[i];
			if (packet.bytes[6] == 4) {
				unsigned svc = packet.bytes[4], cid = packet.bytes[5], id = le16(packet.bytes + 9);
				if (svc == svcVOICE && id == 0x2e && !wantsStatus(cid)) continue;
				if (svc == svcWDS && id == 0x22 && !owns(svcWDS, cid)) continue;
				if (svc == svcWDS && id == 0xc6 && !attachReports.enabled(cid)) continue;
				if (svc == svcUIM && id == 0x32 && !cardReports.enabled(cid)) continue;
				if (svc == svcDMS && id == 1 && !modeReports.enabled(cid)) continue;
				if (svc == svcDSD && id == 0x26 && !dsdReports.enabled(cid)) continue;
				if (svc == svcNAS && id == 0x4e && !sysInfoReports.enabled(cid)) continue;
				if (svc == svcNAS && id == 0x51 && !sigInfoReports.enabled(cid)) continue;
				if (svc == svcNAS && id == 0x24 && !servingReports.enabled(cid)) continue;
				if (svc == svcNAS && id == 0x61 && !nameReports.enabled(cid)) continue;
			}
			if (kept != i) packets[kept] = packet;
			kept++;
		}
		used = kept;
	}

	/* One request; appends its reply and any indications it triggers. */
	bool handle(const uint8_t *frame, unsigned len, Packet *out, unsigned capacity, unsigned &used) {
		if (used >= capacity) return false;
		if (len < 12 || frame[0] != 1 || frame[3] || frame[6] || le16(frame + 1) != len - 1) return false;
		unsigned service = frame[4], cid = frame[5], header = service ? 13 : 12;
		if (len < header || le16(frame + header - 2) != len - header) return false;
		unsigned txn = service ? le16(frame + 7) : frame[7], id = le16(frame + header - 4);
		const uint8_t *param = nullptr, *notify = nullptr;
		unsigned paramLen = 0, notifyLen = 0;
		for (unsigned off = header; off < len;) {
			if (len - off < 3) return false;
			unsigned type = frame[off], n = le16(frame + off + 1);
			off += 3;
			if (n > len - off) return false;
			if (type == 1) { if (param) return false; param = frame + off; paramLen = n; }
			if (type == 0x13) { if (notify) return false; notify = frame + off; notifyLen = n; }
			off += n;
		}
		if (traceFrames && !(service == svcWDS && isWdsProfile(id))) {
			char h[3 * 40 + 1];
			unsigned o = 0;
			for (unsigned i = 0; i < len && i < 40; i++) o += snprintf(h + o, sizeof(h) - o, "%02x", frame[i]);
			IOLog("MT6855 qmi: > %s%s\n", h, len > 40 ? ".." : "");
		}
		if (service == 0) {
			control(frame, txn, id, param, paramLen, out, capacity, used);
			note(0, id, le16(out[used - 1].bytes + 15), frame, header, len);
			return true;
		}
		Packet &reply = out[used++];
		reply.start(service, cid, 2, txn, id);
		unsigned result;
		const Override *o = override(service, id);
		if (!owns(service, cid)) {
			reply.result(result = errInvalidClient);
		} else if (o && o->action != actDefault) {
			if (o->action == actDrop) { used--; note(service, id, 0xffff, frame, header, len); return true; }
			result = o->action == actError ? o->error : 0;
			reply.result(result);
			if (o->action == actResponse) reply.appendRaw(o->tlvs, o->length);
		} else {
			result = 0xfffe;
			if (service == svcDMS) result = dms(cid, id, frame, header, len, reply, out, capacity, used);
			else if (service == svcNAS) result = nas(cid, id, frame, header, len, reply);
			else if (service == svcDSD) result = dsd(cid, id, frame, header, len, reply);
			else if (service == svcUIM) result = uim(cid, id, frame, header, len, reply, param, paramLen);
			else if (service == svcVOICE) result = voice(cid, id, reply, param, paramLen, notify, notifyLen);
			else if (service == svcWMS) result = wms(cid, id, frame, header, len, reply, param, paramLen);
			else if (service >= 0xe1 && service <= 0xea)
				result = apple(service, cid, id, reply, param, paramLen, out, capacity, used, frame + header, len - header);
			else if (service == svcWDS) result = wds(cid, id, frame, header, len, reply, out, capacity, used);
			else if (service == svcMFSE && id == 0x20 && paramLen >= 4) {
				reply.result(result = 0); reply.append(0x10, param, 4);
			} else if (service == svcPDS && (id == 0x20 || id == 0x36)) {
				const uint8_t state[2] = {1, static_cast<uint8_t>(id == 0x20)};
				reply.result(result = 0); reply.append(1, state, 2);
			}
			if (result == 0xfffe) reply.result(result = 0); // unknown: empty success
		}
		if (result != MT6855_ATTACH_PENDING) note(service, id, result, frame, header, len);
		return true;
	}
	// Single-reply form for the USB checks; indications are dropped.
	bool handle(const uint8_t *frame, unsigned len, Packet &reply) {
		unsigned used = 0;
		return handle(frame, len, &reply, 1, used) && used == 1;
	}
};
bool VoiceQMUX::smsConfigured;
}
