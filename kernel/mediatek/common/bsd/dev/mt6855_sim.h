#ifndef MT6855_SIM_H
#define MT6855_SIM_H
#include "mt6855_voice.h"
#include "mt6855_registration.h"

/* EF.DIR (ETSI TS 102 221): 61 application template, 4F application ID.
 * The radio returns at most a short APDU of 256 bytes. */
static inline int
mt6855_sim_hex(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
}

static inline bool
mt6855_sim_tlv_len(const uint8_t **cursor, const uint8_t *end, unsigned *length)
{
	const uint8_t *p = *cursor;
	if (p == end) return false;
	unsigned n = *p++;
	if (n >= 0x80) {
		unsigned bytes = n & 0x7f;
		if (!bytes || bytes > 2 || (unsigned)(end - p) < bytes) return false;
		n = 0;
		while (bytes--) n = (n << 8) | *p++;
	}
	if ((unsigned)(end - p) < n) return false;
	*cursor = p;
	*length = n;
	return true;
}

/* TS 102 221, tables 10.7 and 10.16. For file reads and selection, 91xx
 * also completes the request. 92xx belongs to data-transfer sessions. */
static inline bool
mt6855_sim_read_ok(unsigned sw1, unsigned sw2)
{
	return (sw1 == 0x90 && sw2 == 0) || sw1 == 0x91;
}

/* TS 27.007 +CRSM. Preserve the status even if its payload is malformed. */
static inline int
mt6855_sim_response(const char *reply, uint8_t *raw, unsigned capacity, int *sw1, int *sw2)
{
	*sw1 = *sw2 = -1;
	const char *p = reply;
	while (*p) {
		while (*p == '\r' || *p == '\n') ++p;
		if (!strncmp(p, "+CRSM:", 6)) break;
		while (*p && *p != '\r' && *p != '\n') ++p;
	}
	if (!*p) return -1;
	p += 6;
	int a = mt6855_at_decimal(&p);
	if (a < 0 || *p++ != ',') return -1;
	int b = mt6855_at_decimal(&p);
	if (b < 0) return -1;
	*sw1 = a;
	*sw2 = b;
	if (!*p || *p == '\r' || *p == '\n') return 0;
	if (*p++ != ',') return -1;
	while (*p == ' ') ++p;
	bool quoted = *p == '"';
	if (quoted) ++p;
	unsigned used = 0;
	for (;;) {
		int high = mt6855_sim_hex(*p);
		if (high < 0) break;
		int low = mt6855_sim_hex(p[1]);
		if (low < 0 || used == capacity) return -1;
		raw[used++] = (uint8_t)((high << 4) | low);
		p += 2;
	}
	if (quoted && *p++ != '"') return -1;
	while (*p == ' ') ++p;
	return !*p || *p == '\r' || *p == '\n' ? (int)used : -1;
}

static inline int
mt6855_sim_apdu(const char *reply, uint8_t *raw, unsigned capacity)
{
	int sw1, sw2;
	int used = mt6855_sim_response(reply, raw, capacity, &sw1, &sw2);
	return mt6855_sim_read_ok(sw1, sw2) ? used : -1;
}

/* FCP structural fields consumed by QMI. Validate the entire template before
 * using the size to issue a read. File types follow QmiUimFileType. */
struct mt6855_sim_file { unsigned size, type, recordSize, records; };
static inline bool
mt6855_sim_fcp(const uint8_t *data, unsigned used, unsigned fid, struct mt6855_sim_file *out)
{
	const uint8_t *p = data, *end = data + used;
	unsigned n, size = 0, total = 0, type = 0, width = 0, count = 0;
	bool descriptor = false, matchedId = false, hasName = false, hasSize = false, hasTotal = false;
	if (p == end || *p++ != 0x62 || !mt6855_sim_tlv_len(&p, end, &n) || n != (unsigned)(end-p)) return false;
	while (p < end) {
		unsigned tag = *p++;
		if ((tag & 31) == 31) {
			if (p == end || !(*p & 0x7f)) return false;
			while (p < end && (*p++ & 0x80)) { if (p == end) return false; }
		}
		if (!mt6855_sim_tlv_len(&p, end, &n)) return false;
		if (tag == 0x82) {
			if (descriptor || (n != 2 && n != 5)) return false;
			descriptor = true;
			unsigned code = p[0] & ~0x40u; /* ignore shareability */
			if (code == 0x38 && n == 2) type = fid == 0x3f00 ? 4 : 3;
			else {
				if ((code & ~0x0fu) != 0) return false;
				unsigned structure = code & 7;
				if (structure == 1 && n == 2) type = 0;
				else if ((structure == 2 || structure == 6) && n == 5) {
					type = structure == 2 ? 2 : 1;
					width = (p[2] << 8) | p[3]; count = p[4];
					if (!width || width > 255 || !count || count > 254) return false;
				} else return false;
			}
		} else if (tag == 0x83) {
			if (matchedId || n != 2 || (unsigned)((p[0] << 8) | p[1]) != fid) return false;
			matchedId = true;
		} else if (tag == 0x84) {
			if (hasName || !n || n > 16) return false;
			hasName = true;
		} else if (tag == 0x80 || tag == 0x81) {
			bool *seen = tag == 0x80 ? &hasSize : &hasTotal;
			unsigned value = 0;
			if (*seen || n < 2) return false;
			for (unsigned i = 0; i < n; ++i) {
				/* Saturate sizes too large for the 16-bit QMI field. */
				if (value < 0x10000) value = (value << 8) | p[i];
			}
			*seen = true;
			if (tag == 0x80) size = value; else total = value;
		}
		p += n;
	}
	if (!descriptor || (!matchedId && !(type == 3 && fid == 0x7fff && hasName))) return false;
	if (type >= 3) { if (hasSize) return false; size = total; }
	else if (!hasSize || (width && size != width * count)) return false;
	if (size > 65535) return false;
	out->size = size; out->type = type; out->recordSize = width; out->records = count;
	return true;
}

static inline bool
mt6855_sim_dir_size(const char *reply, unsigned *length, unsigned *records)
{
	uint8_t raw[256];
	struct mt6855_sim_file f;
	int used = mt6855_sim_apdu(reply, raw, sizeof(raw));
	if (used <= 0 || !mt6855_sim_fcp(raw, used, 0x2f00, &f) || f.type != 2 || f.records > 16) return false;
	*length = f.recordSize;
	*records = f.records;
	return true;
}

static inline int
mt6855_sim_dir_record(const char *reply, unsigned length, struct mt6855_sim *sim)
{
	uint8_t raw[256];
	int used = mt6855_sim_apdu(reply, raw, sizeof(raw));
	if (used <= 0 || (unsigned)used != length) return -1;
	const uint8_t *p = raw, *end = raw + used;
	while (p < end && *p != 0xff) {
		unsigned size;
		unsigned outerTag = *p++;
		if (!mt6855_sim_tlv_len(&p, end, &size)) return -1;
		if (outerTag != 0x61) { p += size; continue; }
		const uint8_t *next = p + size;
		while (p < next) {
			unsigned tag = *p++, n;
			if ((tag & 31) == 31) {
				while (p < next && (*p & 0x80)) ++p;
				if (p == next) return -1;
				++p;
			}
			if (!mt6855_sim_tlv_len(&p, next, &n)) return -1;
			const uint8_t usim[] = {0xa0,0,0,0,0x87,0x10,0x02};
			if (tag == 0x4f && n >= sizeof(usim) && !memcmp(p,usim,sizeof(usim))) {
				if (n > sizeof(sim->aid) || (sim->aid_len &&
				    (n != sim->aid_len || memcmp(p,sim->aid,n)))) return -1;
				memcpy(sim->aid,p,n);
				sim->aid_len = n;
			}
			p += n;
		}
	}
	while (p < end) if (*p++ != 0xff) return -1;
	return 0;
}
#endif
