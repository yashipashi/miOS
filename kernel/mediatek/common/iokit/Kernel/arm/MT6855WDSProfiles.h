// The virtual baseband's WDS profile store (Qualcomm WDS Create/Modify/Delete/Get Profile Settings/Get Profile List).
//
// CommCenter's QMI data contexts create a profile of their own before every data call (Create Profile 0x27 with
// only the profile type and the persistent flag), fill it with Modify Profile Settings 0x28 (APN, PDP type,
// authentication), and start the call with Start Network Interface 0x20 naming the 3GPP profile index (TLV 0x31).
// A real modem returns the new profile's identifier; without it CommCenter logs "Failed to create profiles" and
// never starts the call. MediaTek has no equivalent store reachable from here, so the profiles live in memory
// (non-persistent, as CommCenter recreates them on every activation) and only their APN reaches the modem, through
// the existing Start Network path (AT+EAPNACT).
#ifndef MT6855_WDS_PROFILES_H
#define MT6855_WDS_PROFILES_H

#include <stdint.h>
#include <string.h>

struct MT6855WdsProfile {
	bool used;
	uint8_t family;          // 0 3GPP, 1 3GPP2 (stored only: devonn has no CDMA radio), 2 EPC
	uint8_t pdp;             // TLV 0x11: 0 IPv4, 1 PPP, 2 IPv6, 3 IPv4v6
	uint8_t auth;            // TLV 0x1d: bit 0 PAP, bit 1 CHAP
	char name[33];           // TLV 0x10
	char apn[101];           // TLV 0x14
	char user[64];           // TLV 0x1b
	char pass[64];           // TLV 0x1c
	uint32_t serial;         // creation order: when the store is full the oldest profile is recycled
};

struct MT6855WdsProfiles {
	enum : unsigned { Slots = 6, errMalformed = 1, errInvalidArg = 0x30, errNotSupported = 0x5e,
		errNoFreeProfile = 0x3a /* QMI_ERR_NO_FREE_PROFILE */, errExtendedInternal = 0x51 };
	MT6855WdsProfile slot[Slots] = {};   // profile index = slot number + 1
	uint32_t serial = 0;

	static unsigned le16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }

	// Every TLV inside [start, end) is complete; returns false otherwise.
	static bool wellFormed(const uint8_t *frame, unsigned start, unsigned end) {
		unsigned off = start;
		while (off < end) {
			if (end - off < 3 || end - off - 3 < le16(frame + off + 1)) return false;
			off += 3 + le16(frame + off + 1);
		}
		return true;
	}
	static bool copyString(char *dst, unsigned capacity, const uint8_t *v, unsigned n) {
		if (n >= capacity || memchr(v, 0, n)) return false;
		memcpy(dst, v, n);
		dst[n] = 0;
		return true;
	}
	MT6855WdsProfile *find(unsigned family, unsigned index) {
		if (index < 1 || index > Slots || !slot[index - 1].used || slot[index - 1].family != family) return nullptr;
		return &slot[index - 1];
	}
	// The profile identifier TLV 0x01 {type, index} of Modify/Delete/Get Settings.
	static bool identifier(const uint8_t *frame, unsigned start, unsigned end, unsigned &family, unsigned &index) {
		bool seen = false;
		for (unsigned off = start; off < end; off += 3 + le16(frame + off + 1)) {
			if (frame[off] != 1) continue;
			if (seen || le16(frame + off + 1) != 2) return false;
			family = frame[off + 3];
			index = frame[off + 4];
			seen = true;
		}
		return seen;
	}
	// Settings TLVs common to Create and Modify; other TLVs (3GPP2, QoS, PCO details) are accepted and kept by
	// nobody, as a modem without those features would. The profile is changed only if every known TLV is valid.
	static unsigned apply(MT6855WdsProfile &profile, const uint8_t *frame, unsigned start, unsigned end) {
		MT6855WdsProfile next = profile;
		unsigned seen = 0;
		for (unsigned off = start; off < end; off += 3 + le16(frame + off + 1)) {
			const uint8_t *v = frame + off + 3;
			unsigned n = le16(frame + off + 1), bit = 0;
			switch (frame[off]) {
			case 0x10: bit = 1; if (!copyString(next.name, sizeof(next.name), v, n)) return errMalformed; break;
			case 0x11: bit = 2; if (n != 1) return errMalformed; if (v[0] > 3) return errInvalidArg; next.pdp = v[0]; break;
			case 0x14: bit = 4; if (!copyString(next.apn, sizeof(next.apn), v, n)) return errMalformed; break;
			case 0x1b: bit = 8; if (!copyString(next.user, sizeof(next.user), v, n)) return errMalformed; break;
			case 0x1c: bit = 16; if (!copyString(next.pass, sizeof(next.pass), v, n)) return errMalformed; break;
			case 0x1d: bit = 32; if (n != 1) return errMalformed; if (v[0] > 3) return errInvalidArg; next.auth = v[0]; break;
			default: continue;
			}
			if (seen & bit) return errMalformed;
			seen |= bit;
		}
		profile = next;
		return 0;
	}
	// Create Profile 0x27: TLV 0x01 profile type (required), then the settings TLVs.
	unsigned create(const uint8_t *frame, unsigned start, unsigned end, unsigned &family, unsigned &index) {
		if (!wellFormed(frame, start, end)) return errMalformed;
		bool typed = false;
		for (unsigned off = start; off < end; off += 3 + le16(frame + off + 1)) {
			if (frame[off] != 1) continue;
			if (typed || le16(frame + off + 1) != 1) return errMalformed;
			family = frame[off + 3];
			typed = true;
		}
		if (!typed) return errMalformed;
		if (family > 2) return errInvalidArg;
		// CommCenter creates non-persistent profiles per call and does not always delete them; like a modem's
		// non-persistent store, recycle the oldest one rather than fail the next call.
		unsigned victim = 0;
		for (unsigned i = 0; i < Slots; i++) {
			if (!slot[i].used) { victim = i; break; }
			if (slot[i].serial < slot[victim].serial) victim = i;
		}
		for (unsigned i = victim; i == victim; i++) {
			MT6855WdsProfile fresh = {};
			fresh.serial = ++serial;
			fresh.used = true;
			fresh.family = (uint8_t)family;
			fresh.pdp = 3;
			unsigned error = apply(fresh, frame, start, end);
			if (error) return error;
			slot[i] = fresh;
			index = i + 1;
			return 0;
		}
		return errNoFreeProfile;   // not reached
	}
	unsigned modify(const uint8_t *frame, unsigned start, unsigned end) {
		unsigned family = 0, index = 0;
		if (!wellFormed(frame, start, end) || !identifier(frame, start, end, family, index)) return errMalformed;
		MT6855WdsProfile *p = find(family, index);
		if (!p) return errExtendedInternal;
		return apply(*p, frame, start, end);
	}
	unsigned remove(const uint8_t *frame, unsigned start, unsigned end) {
		unsigned family = 0, index = 0;
		if (!wellFormed(frame, start, end) || !identifier(frame, start, end, family, index)) return errMalformed;
		MT6855WdsProfile *p = find(family, index);
		if (!p) return errExtendedInternal;
		*p = MT6855WdsProfile{};
		return 0;
	}
	void clear() { for (unsigned i = 0; i < Slots; i++) slot[i] = MT6855WdsProfile{}; }
};

#endif
