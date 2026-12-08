// Qualcomm WDS LTE attach parameters, sourced from the devonn modem's negotiated LTE attachment.
#pragma once
#include "../../../bsd/dev/mt6855_registration.h"

namespace mt6855 {
namespace lteAttach {

struct Parameters {
	char apn[101]; // empty only for a complete radio report of no LTE attachment
	uint8_t family; // QMI and EIAATTACH use IPv4=0, IPv6=1, dual=2
};

static inline bool validApn(const char *apn, size_t length)
{
	if (!length || length > 100) return false;
	size_t label = 0;
	for (size_t i = 0; i < length; ++i) {
		char c = apn[i];
		if (c == '.') {
			if (!label || apn[i-1] == '-') return false;
			label = 0;
		} else {
			if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
			    (c >= '0' && c <= '9') || (label && c == '-'))) return false;
			if (++label > 63) return false;
		}
	}
	return label && apn[length-1] != '-';
}

static inline bool parse(const char *reply, Parameters &out)
{
	mt6855_registration eps;
	if (!mt6855_registration_reply(reply, "+CEREG:", &eps)) return false;
	const bool registered = mt6855_home_or_roaming(eps.state);
	const unsigned radio = mt6855_radio_interface(eps.technology);
	Parameters sample = {};
	bool seen = false;
	for (const char *p = reply; *p;) {
		while (*p == '\r' || *p == '\n') ++p;
		const char *start = p;
		while (*p && *p != '\r' && *p != '\n') ++p;
		const size_t length = static_cast<size_t>(p - start);
		if (length == 2 && !memcmp(start,"OK",2)) {
			if (!seen || !*p || (registered && !radio) || (sample.apn[0] && (!registered || radio != 8))) return false;
			out = sample;
			return true;
		}
		if ((length >= 5 && !memcmp(start,"ERROR",5)) || (length >= 10 && !memcmp(start,"+CME ERROR",10))) return false;
		if (length < 11 || memcmp(start,"+EIAATTACH:",11)) continue;
		if (seen) return false;
		seen = true;
		start += 11;
		while (start < p && *start == ' ') ++start;
		if (start == p) continue;
		const char *comma = start;
		while (comma < p && *comma != ',') ++comma;
		if (p - comma != 2 || comma[1] < '0' || comma[1] > '2') return false;
		const char *end = comma;
		if (end - start >= 2 && *start == '"' && end[-1] == '"') { ++start; --end; }
		size_t nameLength = static_cast<size_t>(end - start);
		if (!validApn(start,nameLength)) return false;
		memcpy(sample.apn,start,nameLength);
		sample.family = static_cast<uint8_t>(comma[1]-'0');
	}
	return false;
}

template <typename Query>
static inline bool sample(Parameters &out, Query query)
{
	char reply[768];
	return !query("AT+CEREG?;+EIAATTACH", reply, sizeof(reply), 1) && parse(reply,out);
}

template <typename Packet>
static inline void encode(Packet &packet, const Parameters &parameters)
{
	if (parameters.apn[0]) {
		packet.str(0x10,parameters.apn);
		packet.u8(0x11,parameters.family);
	}
}

template <typename Packet, typename Query>
static inline unsigned respond(Packet &response, bool hasInput, Query query)
{
	Parameters parameters = {};
	unsigned error = 0;
	if (hasInput) error = 1; // malformed: this operation has no inputs
	else if (!sample(parameters,query) || !parameters.apn[0]) error = 0x4a; // information unavailable
	response.result(error);
	if (!error) encode(response,parameters);
	return error;
}

} // namespace lteAttach
} // namespace mt6855
