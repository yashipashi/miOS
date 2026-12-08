#ifndef MT6855_WDS_H
#define MT6855_WDS_H

/* Parse only complete lines, bounded by the current AT transaction. */
static inline const char *
wds_line(const char **cursor, size_t *length)
{
	const char *p = *cursor;
	while (*p == '\r' || *p == '\n') p++;
	const char *line = p;
	while (*p && *p != '\r' && *p != '\n') p++;
	*length = (size_t)(p - line);
	*cursor = p;
	return *p ? line : NULL;
}

static inline bool
wds_prefix(const char *line, size_t length, const char *tag)
{
	size_t n = strlen(tag);
	return length >= n && !memcmp(line, tag, n);
}

static inline int
wds_uint(const char **cursor, const char *end)
{
	const char *p = *cursor;
	int value = 0;
	while (p < end && *p == ' ') p++;
	if (p == end || *p < '0' || *p > '9') return -1;
	do {
		value = 10 * value + *p++ - '0';
		if (value > 255) return -1;
	} while (p < end && *p >= '0' && *p <= '9');
	while (p < end && *p == ' ') p++;
	*cursor = p;
	return value;
}

/* Factory activatePdn expects +CGEV: ME PDN ACT <aid>[,<reason>[,<otherAid>]]
 * in its command response. Stop expects ME PDN DEACT <aid>, not an EIF index. */
static inline int
wds_transaction_aid(const char *reply, const char *command, bool activating)
{
	const char *tag = activating ? "+CGEV: ME PDN ACT " : "+CGEV: ME PDN DEACT ";
	const char *line;
	size_t n;
	bool echoed = false;
	int aid = -1;
	while ((line = wds_line(&reply, &n))) {
		if (n == strlen(command) && !memcmp(line, command, n)) {
			if (echoed) return -1;
			echoed = true;
			continue;
		}
		if (!echoed) continue;
		if (n == 2 && !memcmp(line, "OK", 2)) return aid;
		if (wds_prefix(line, n, "ERROR") || wds_prefix(line, n, "+CME ERROR") ||
		    wds_prefix(line, n, "NO CARRIER")) return -1;
		if (!wds_prefix(line, n, tag)) continue;
		if (aid >= 0) return -1; // more than one candidate in the transaction
		const char *p = line + strlen(tag), *end = line + n;
		aid = wds_uint(&p, end);
		if (aid < 0 || (!activating && p != end)) return -1;
		for (unsigned i = 0; i < 2 && p < end; i++)
			if (*p++ != ',' || wds_uint(&p, end) < 0) return -1;
		if (p != end) return -1;
	}
	return -1;
}

static inline bool
wds_all_inactive(const char *reply)
{
	bool seen = false;
	const char *line;
	size_t n;
	while ((line = wds_line(&reply, &n))) {
		if (n == 2 && !memcmp(line, "OK", 2)) return seen;
		if (wds_prefix(line, n, "ERROR") || wds_prefix(line, n, "+CME ERROR")) return false;
		if (!wds_prefix(line, n, "+CGACT:")) continue;
		const char *p = line + 7, *end = line + n;
		if (wds_uint(&p, end) < 0 || p == end || *p++ != ',' || wds_uint(&p, end) != 0 || p != end)
			return false;
		seen = true;
	}
	return false;
}

static inline bool
wds_default_apn(const char *apn)
{
	if (!apn || !*apn) return false;
	/* IMS and emergency PDNs are separate services, even when the caller
	 * supplies their APN to the default-data WDS client. */
	const char *end = strchr(apn, '.');
	size_t n = end ? (size_t)(end - apn) : strlen(apn);
	return !((n == 3 && (!strncasecmp(apn, "ims", 3) || !strncasecmp(apn, "sos", 3))) ||
	    (n == 9 && !strncasecmp(apn, "emergency", 9)));
}

static inline bool
wds_apn_equal(const char *reported, size_t length, const char *requested)
{
	size_t n = strlen(requested);
	if (length < n || strncasecmp(reported, requested, n)) return false;
	if (length == n) return true;
	/* A NAS-qualified APN may append .mncNNN.mccNNN.gprs. */
	const char *s = reported + n;
	if (length - n != 19 || strncasecmp(s, ".mnc", 4) ||
	    strncasecmp(s + 7, ".mcc", 4) || strncasecmp(s + 14, ".gprs", 5)) return false;
	for (unsigned i = 4; i < 7; i++)
		if (s[i] < '0' || s[i] > '9' || s[i + 7] < '0' || s[i + 7] > '9') return false;
	return true;
}

static inline bool
wds_context_matches(const char *reply, int cid, const char *requested)
{
	bool seen = false;
	const char *line;
	size_t n;
	while ((line = wds_line(&reply, &n))) {
		if (n == 2 && !memcmp(line, "OK", 2)) return seen;
		if (wds_prefix(line, n, "ERROR") || wds_prefix(line, n, "+CME ERROR")) return false;
		if (!wds_prefix(line, n, "+CGCONTRDP:")) continue;
		const char *p = line + 11, *end = line + n;
		if (wds_uint(&p, end) != cid || p == end || *p++ != ',' || wds_uint(&p, end) < 0 ||
		    p == end || *p++ != ',') return false;
		while (p < end && *p == ' ') p++;
		if (p == end || *p++ != '"') return false;
		const char *start = p;
		while (p < end && *p != '"') p++;
		if (p == end || (p + 1 < end && p[1] != ',') ||
		    !wds_apn_equal(start, (size_t)(p - start), requested)) return false;
		seen = true;
	}
	return false;
}

/* CGPADDR replies identify the queried context independently of +EIF and AID. */
static inline bool
wds_context_address(const char *reply, int cid, const char *address)
{
	const char *line;
	size_t n, address_size = strlen(address);
	bool matched = false;
	while ((line = wds_line(&reply, &n))) {
		if (n == 2 && !memcmp(line, "OK", 2)) return matched;
		if (wds_prefix(line, n, "ERROR") || wds_prefix(line, n, "+CME ERROR")) return false;
		if (!wds_prefix(line, n, "+CGPADDR:")) continue;
		const char *p = line + 9, *end = line + n;
		if (matched || wds_uint(&p, end) != cid || p == end || *p++ != ',') return false;
		while (p < end && *p == ' ') p++;
		if (p == end || *p++ != '"' || (size_t)(end - p) <= address_size ||
		    memcmp(p, address, address_size) || p[address_size] != '"') return false;
		p += address_size + 1;
		if (p < end && *p != ',') return false;
		matched = true;
	}
	return false;
}

struct mt6855_wds_link {
	uint64_t epoch, activations, ifups, configuration_generation;
	uint32_t serial, owner, address, dns[2];
	int aid, context, transport;
	char apn[101];
};

static inline void
wds_link_lost(struct mt6855_wds_link *s)
{
	s->epoch++;
	s->owner = s->address = s->dns[0] = s->dns[1] = 0;
	s->configuration_generation = 0;
}

static inline bool
wds_observe_pdn(struct mt6855_wds_link *s, const char *line)
{
	size_t n = strlen(line);
	const char *event;
	bool activating;
	if (wds_prefix(line, n, "+CGEV: ME PDN ACT ") || wds_prefix(line, n, "+CGEV: NW PDN ACT ")) {
		event = line + sizeof("+CGEV: ME PDN ACT ") - 1;
		activating = true;
		s->activations++;
	} else if (wds_prefix(line, n, "+CGEV: ME PDN DEACT ") || wds_prefix(line, n, "+CGEV: NW PDN DEACT ")) {
		event = line + sizeof("+CGEV: ME PDN DEACT ") - 1;
		activating = false;
	} else {
		return false;
	}
	int aid = wds_uint(&event, line + n);
	/* Only a known AID and an exact deactivation row can drive BSD cleanup.
	 * An adopted context has a verified CID but no independently acquired AID. */
	bool released = !activating && s->owner && aid == s->aid && event == line + n;
	if (s->owner || s->address) {
		if (aid < 0 || aid == s->context) wds_link_lost(s);
	} else if (!activating) {
		/* Ambiguous deactivation during first identification. */
		wds_link_lost(s);
	}
	return released;
}

struct mt6855_wds_configuration {
	uint32_t address;
	uint64_t generation, ifups;
};

/* A later BSD setup replaces the single configuration on this interface.
 * Keep the original tuple until a hardware loss confirms its retirement. */
static inline bool
wds_queue_loss(struct mt6855_wds_configuration *configured, struct mt6855_wds_configuration *pending,
    uint64_t ifups)
{
	if (!configured->generation || configured->ifups != ifups) return false;
	*pending = *configured;
	configured->generation = 0;
	return true;
}

static inline uint32_t
wds_assign_owner(struct mt6855_wds_link *s, uint64_t epoch, uint64_t activations,
    int aid, int context, int transport, uint32_t ip, const char *apn)
{
	/* AID comes solely from the transaction. An independently observed active
	 * context with the same ID, address and APN corroborates it on this board. */
	if (s->owner || s->serial >= UINT32_MAX - 1 || epoch != s->epoch ||
	    s->activations != activations + 1 || aid < 0 || context != aid ||
	    transport < 0 || !ip || !wds_default_apn(apn) || strlen(apn) >= sizeof(s->apn)) return 0;
	s->owner = ++s->serial;
	s->aid = aid;
	s->context = context;
	s->transport = transport;
	s->address = ip;
	memcpy(s->apn, apn, strlen(apn) + 1);
	return s->owner;
}

static inline bool
wds_owns_link(const struct mt6855_wds_link *s, uint32_t handle, int transport, uint32_t ip)
{
	return handle && handle == s->owner && transport == s->transport && ip && ip == s->address;
}

#endif
