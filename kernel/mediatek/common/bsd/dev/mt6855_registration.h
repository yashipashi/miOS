#ifndef MT6855_REGISTRATION_H
#define MT6855_REGISTRATION_H
#include "mt6855_voice.h"
/* 3GPP TS 27.007 read replies. A URC lacks the leading reporting mode. */
struct mt6855_registration {
	int state, technology;
};

static inline int
mt6855_at_decimal(const char **cursor)
{
	const char *p = *cursor;
	while (*p == ' ') ++p;
	if (*p < '0' || *p > '9') return -1;
	int value = 0;
	do {
		value = value * 10 + *p++ - '0';
		if (value > 255) return -1;
	} while (*p >= '0' && *p <= '9');
	while (*p == ' ') ++p;
	*cursor = p;
	return value;
}

static inline bool
mt6855_registration_read(const char *reply, const char *tag, struct mt6855_registration *out, int *reporting_mode)
{
	const size_t n = strlen(tag);
	if (reporting_mode) *reporting_mode = -1;
	for (const char *p = reply; *p; ) {
		while (*p == '\r' || *p == '\n') ++p;
		const char *line = p;
		while (*p && *p != '\r' && *p != '\n') ++p;
		if ((size_t)(p - line) <= n || strncmp(line, tag, n)) continue;
		const char *field = line + n;
		int mode = mt6855_at_decimal(&field);
		/* Devonn returns only 0 while C5GREG reporting is disabled. */
		if (field == p && mode == 0 && reporting_mode) *reporting_mode = 0;
		if (mode < 0 || mode > 5 || field == p || *field++ != ',') continue;
		int state = mt6855_at_decimal(&field);
		if (state < 0 || state > 11 || (field != p && *field != ',')) continue;
		int tech = -1;
		/* Range and cell are hexadecimal strings, or empty when unavailable. */
		for (unsigned index = 0; index < 2 && field < p; ++index) {
			if (*field++ != ',') break;
			while (field < p && *field != ',') ++field;
		}
		if (field < p && *field++ == ',') {
			tech = mt6855_at_decimal(&field);
			if (field != p && *field != ',') tech = -1;
		}
		if (reporting_mode) *reporting_mode = mode;
		out->state = state;
		out->technology = tech;
		return true;
	}
	return false;
}

static inline bool
mt6855_registration_reply(const char *reply, const char *tag, struct mt6855_registration *out)
{
	return mt6855_registration_read(reply, tag, out, NULL);
}

static inline bool
mt6855_home_or_roaming(int state)
{
	return state == 1 || state == 5;
}

/* +CGATT has no unsolicited variant. Accept one complete packet-attach read. */
static inline int
mt6855_packet_attach_reply(const char *reply)
{
	int state = -1;
	for (const char *p = reply; *p;) {
		while (*p == '\r' || *p == '\n') ++p;
		const char *line = p;
		while (*p && *p != '\r' && *p != '\n') ++p;
		if (p - line <= 7 || strncmp(line, "+CGATT:", 7)) continue;
		const char *field = line + 7;
		int value = mt6855_at_decimal(&field);
		if (state >= 0 || field != p || (value != 0 && value != 1)) return -1;
		state = value;
	}
	return state;
}

static inline uint8_t
mt6855_nr_registration_reply(const char *reply, int *mode)
{
	struct mt6855_registration nr;
	if (mt6855_registration_read(reply, "+C5GREG:", &nr, mode) &&
	    mt6855_home_or_roaming(nr.state) && nr.technology == 11)
		return (uint8_t)nr.state; /* TS 27.007: NR connected to a 5G core. */
	return 0;
}

/* Libqmi's NAS Get System Info and Get Serving System use opposite wire
 * values. Leave roaming unknown when the modem has no registered network. */
static inline int
mt6855_nas_roaming_status(int state)
{
	return mt6855_home_or_roaming(state) ? (state == 5) : -1;
}

static inline int
mt6855_nas_roaming_indicator(int state)
{
	return mt6855_home_or_roaming(state) ? (state == 1) : -1;
}

/* 3GPP TS 27.007 section 8.2: CFUN 1 enables full functionality; 4 disables
 * both RF directions. Minimum functionality and vendor-specific modes do not
 * establish which radio circuits are active. Require one complete read and OK. */
static inline bool
mt6855_operating_mode_reply(const char *reply, uint8_t *mode)
{
	int observed = -1;
	for (const char *p = reply; *p;) {
		while (*p == '\r' || *p == '\n') ++p;
		const char *line = p;
		while (*p && *p != '\r' && *p != '\n') ++p;
		size_t n = (size_t)(p - line);
		if (n == 2 && !strncmp(line, "OK", 2)) {
			if (!*p || observed < 0) return false;
			*mode = (uint8_t)observed;
			return true;
		}
		if ((n == 5 && !strncmp(line, "ERROR", 5)) ||
		    (n >= 10 && !strncmp(line, "+CME ERROR", 10))) return false;
		if (n < 6 || strncmp(line, "+CFUN:", 6)) continue;
		const char *field = line + 6;
		int fun = mt6855_at_decimal(&field);
		if (observed >= 0 || field != p || (fun != 1 && fun != 4)) return false;
		observed = fun == 1 ? 0 : 1; /* DMS online or low power */
	}
	return false;
}

static inline unsigned
mt6855_radio_interface(int technology)
{
	switch (technology) {
	case 0: case 1: case 3: case 8: return 4; /* GSM */
	case 2: case 4: case 5: case 6: return 5; /* UMTS */
	case 7: case 9: case 10: case 13: return 8; /* LTE anchor for EN-DC */
	case 11: return 12; /* NR */
	default: return 0;
	}
}

static inline bool
mt6855_set_serving_registration(struct mt6855_serving *current,
    const struct mt6855_registration *cs, const struct mt6855_registration *eps)
{
	if (cs->state < 0 && eps->state < 0 && !current->nr_state) return false;
	bool cs_registered = mt6855_home_or_roaming(cs->state);
	bool eps_registered = mt6855_home_or_roaming(eps->state);
	current->cs_attach = cs_registered ? 1 : (cs->state < 0 || cs->state == 4 ? 0 : 2);
	if (cs_registered || eps_registered) {
		const struct mt6855_registration *primary = eps_registered ? eps : cs;
		current->registration = 1;
		current->network = 2; /* 3GPP */
		current->serving_state = (uint8_t)primary->state;
		current->radio = mt6855_radio_interface(primary->technology);
	} else if (current->nr_state) {
		current->registration = 1;
		current->serving_state = current->nr_state;
		current->network = 2;
		current->ps_attach = 1;
		current->radio = 12; /* NR5G */
	} else if (cs->state == 2 || eps->state == 2) current->registration = 2;
	else if (cs->state == 3 || eps->state == 3) current->registration = 3;
	else if (cs->state == 0 && eps->state == 0) current->registration = 0;
	else current->registration = 4;
	return true;
}
#endif
