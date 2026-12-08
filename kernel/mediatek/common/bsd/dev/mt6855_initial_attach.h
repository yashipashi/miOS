/* The factory devonn single initial attach profile. Call with the AT port locked. */
#pragma once

struct mt6855_ia_state {
	char submitted[100];
	bool capable;
	bool acknowledged;
	uint32_t generation;
};

enum mt6855_ia_result {
	MT6855_IA_VERIFIED,
	MT6855_IA_UNSUPPORTED,
	MT6855_IA_UNAVAILABLE,
	MT6855_IA_CONTEXT_PENDING,
	MT6855_IA_BUSY,
	MT6855_IA_UNCONFIRMED
};

static inline bool
mt6855_ia_apn(const char *apn, size_t length)
{
	if (!length || length >= sizeof(((struct mt6855_ia_state *)0)->submitted)) return false;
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
	/* The factory setter special-cases an IMS APN, enabling P-CSCF. */
	return label && apn[length-1] != '-' && (length != 3 || strncasecmp(apn, "ims", 3));
}

enum mt6855_ia_row { MT6855_IA_NO_ROW, MT6855_IA_HAS_ROW, MT6855_IA_INVALID_ROW };

/* Restrict parsing to complete, unique CID 0 rows and complete modem replies.
 * The modem initially returns a successful query with no CID 0 row. */
static inline enum mt6855_ia_row
mt6855_ia_line(const char *reply, const char *tag, const char **row, const char **end)
{
	bool found = false;
	size_t n = strlen(tag);
	for (const char *p = reply; *p;) {
		while (*p == '\r' || *p == '\n') ++p;
		const char *start = p;
		while (*p && *p != '\r' && *p != '\n') ++p;
		size_t length = (size_t)(p - start);
		if (length == 2 && !memcmp(start, "OK", 2) && *p)
			return found ? MT6855_IA_HAS_ROW : MT6855_IA_NO_ROW;
		if ((length >= 5 && !memcmp(start, "ERROR", 5)) ||
		    (length >= 10 && !memcmp(start, "+CME ERROR", 10))) return MT6855_IA_INVALID_ROW;
		if (length < n || memcmp(start, tag, n)) continue;
		start += n;
		while (start < p && *start == ' ') ++start;
		const char *cid = start;
		while (start < p && *start >= '0' && *start <= '9') ++start;
		if (cid == start || start == p || *start != ',' || (*cid == '0' && start != cid + 1))
			return MT6855_IA_INVALID_ROW;
		if (*cid != '0') continue;
		if (found) return MT6855_IA_INVALID_ROW;
		*row = start + 1;
		*end = p;
		found = true;
	}
	return MT6855_IA_INVALID_ROW;
}

static inline bool
mt6855_ia_field(const char **cursor, const char *end, const char *expected)
{
	const char *p = *cursor;
	if (p == end) return false;
	bool quoted = *p == '"';
	if (quoted) ++p;
	const char *start = p;
	while (p < end && (quoted ? *p != '"' : *p != ',')) ++p;
	size_t length = (size_t)(p - start);
	if (quoted && (p == end || *p++ != '"')) return false;
	if (p < end && *p++ != ',') return false;
	*cursor = p;
	return !expected || (length == strlen(expected) && !memcmp(start, expected, length));
}

/* TS 27.007 CGDCONT and CGAUTH, at the factory initial CID only. Read the
 * actual port fields that D2AM carries forward for an ordinary non-IMS APN.
 * The mandatory presence of P-CSCF and IM CN excludes shortened responses. */
enum mt6855_ia_context { MT6855_IA_NOT_READY = -2, MT6855_IA_CONFLICT = -1,
	MT6855_IA_AUTH_NONE = 0, MT6855_IA_AUTH_PAP = 1 };

static inline enum mt6855_ia_context
mt6855_ia_current(const char *reply, const char *apn)
{
	const char *p = NULL, *end = NULL, *a = NULL, *aend = NULL;
	enum mt6855_ia_row pdp = mt6855_ia_line(reply, "+CGDCONT:", &p, &end);
	enum mt6855_ia_row auth = mt6855_ia_line(reply, "+CGAUTH:", &a, &aend);
	if (pdp == MT6855_IA_INVALID_ROW || auth == MT6855_IA_INVALID_ROW) return MT6855_IA_CONFLICT;
	if (pdp == MT6855_IA_HAS_ROW) {
		if (!mt6855_ia_field(&p, end, "IPV4V6") || !mt6855_ia_field(&p, end, apn)) return MT6855_IA_CONFLICT;
		for (unsigned i = 0; i < 5; ++i) { /* address, d_comp, h_comp, v4 alloc, request type */
			if (!mt6855_ia_field(&p, end, NULL)) return MT6855_IA_CONFLICT;
		}
		if (!mt6855_ia_field(&p, end, "0") || !mt6855_ia_field(&p, end, "0")) return MT6855_IA_CONFLICT;
	}
	if (auth == MT6855_IA_NO_ROW) return MT6855_IA_NOT_READY;
	const char *first = a;
	enum mt6855_ia_context type = MT6855_IA_AUTH_NONE;
	if (!mt6855_ia_field(&a, aend, "0")) {
		a = first;
		if (!mt6855_ia_field(&a, aend, "1")) return MT6855_IA_CONFLICT;
		type = MT6855_IA_AUTH_PAP;
	}
	/* Never replace a provisioned account on a credential-free request. */
	for (unsigned i = 0; a < aend && i < 2; ++i) {
		if (!mt6855_ia_field(&a, aend, "")) return MT6855_IA_CONFLICT;
	}
	if (a != aend) return MT6855_IA_CONFLICT;
	return pdp == MT6855_IA_HAS_ROW ? type : MT6855_IA_NOT_READY;
}

static inline bool
mt6855_ia_capabilities(const char *reply)
{
	const char *full = "\n+EMDVER: \"Full IA Parameter Supported\",\"1\"\r";
	const char *preferred = "\n+EMDVER: \"IA MD Preferred APN\",\"1\"\r";
	size_t size = strlen(reply);
	return strnstr(reply, full, size) && strnstr(reply, preferred, size) &&
	    strnstr(reply, "\r\nOK\r\n", size);
}

static inline enum mt6855_ia_result
mt6855_ia_apply(struct mt6855_ia_state *state, const char *apn, unsigned action,
    int (*query)(const char *, char *, size_t), bool (*idle)(void), uint32_t (*modem_generation)(void),
    uint32_t generation, uint64_t deadline)
{
	if ((action != 1 && action != 2) || !mt6855_ia_apn(apn, strlen(apn))) return MT6855_IA_UNSUPPORTED;
	if (modem_generation() != generation) return MT6855_IA_UNAVAILABLE;
	if (state->generation != generation) {
		memset(state, 0, sizeof(*state));
		state->generation = generation;
	}
	/* A timed-out setter may have reached D2AM. The runtime PDP/auth rows
	 * alone cannot confirm its separate roaming configuration. */
	if (state->submitted[0] && !state->acknowledged) return MT6855_IA_UNCONFIRMED;
	bool submitted = !strcmp(state->submitted, apn);
	if (action == 1 && !submitted) return MT6855_IA_UNSUPPORTED;
	char reply[2048];
	const char *read_state = "AT+CGDCONT?;+CGAUTH?";
	if (query(read_state, reply, sizeof(reply))) return MT6855_IA_UNAVAILABLE;
	enum mt6855_ia_context auth = mt6855_ia_current(reply, apn);
	if (modem_generation() != generation) return MT6855_IA_UNAVAILABLE;
	if (auth == MT6855_IA_NOT_READY) return MT6855_IA_CONTEXT_PENDING;
	if (auth == MT6855_IA_CONFLICT) return MT6855_IA_UNSUPPORTED;
	if (submitted) return auth == MT6855_IA_AUTH_PAP ? MT6855_IA_VERIFIED : MT6855_IA_UNCONFIRMED;
	if (!state->capable) {
		if (query("AT+EMDVER?", reply, sizeof(reply))) return MT6855_IA_UNAVAILABLE;
		if (!mt6855_ia_capabilities(reply)) return MT6855_IA_UNSUPPORTED;
		state->capable = true;
	}
	if (!idle()) return MT6855_IA_BUSY;
	if (modem_generation() != generation || (deadline && mach_absolute_time() >= deadline)) return MT6855_IA_UNAVAILABLE;
	/* Qualcomm last-with-detach is the only permission to run this setter.
	 * D2AM decides whether the changes require a reattach. Even an ambiguous
	 * timeout can mean the command reached D2AM; never resubmit on that basis. */
	char command[170];
	snprintf(command, sizeof(command), "AT+EIAAPN=\"%s\",0,\"IPV4V6\",\"IPV4V6\",1,\"\",\"\"", apn);
	strlcpy(state->submitted, apn, sizeof(state->submitted));
	state->acknowledged = false;
	if (query(command, reply, sizeof(reply))) return MT6855_IA_UNCONFIRMED;
	if (modem_generation() != generation) return MT6855_IA_UNCONFIRMED;
	state->acknowledged = true;
	if (query(read_state, reply, sizeof(reply)) || mt6855_ia_current(reply, apn) != MT6855_IA_AUTH_PAP ||
	    modem_generation() != generation)
		return MT6855_IA_UNCONFIRMED;
	return MT6855_IA_VERIFIED;
}
