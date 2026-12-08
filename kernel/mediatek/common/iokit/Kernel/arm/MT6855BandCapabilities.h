// Translate MediaTek's EPBSEH capability query into QMI DMS Get Band Capabilities.
#pragma once

namespace mt6855 {
namespace bandCaps {

struct Bands {
	uint32_t gsm, umts, lte[8], nr[8];
};

// Each quoted string starts with the word for bands 1..32. Bit zero of the
// second word means band 33, regardless of the total length of the string.
static inline bool words(const char *&p, const char *end, uint32_t *out, unsigned max)
{
	if (p == end || *p++ != '"') return false;
	unsigned n = 0;
	while (p < end && *p != '"') {
		if (n == max || end - p < 8) return false;
		uint32_t w = 0;
		for (unsigned i = 0; i < 8; ++i) {
			char c = *p++;
			unsigned digit;
			if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
			else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A' + 10);
			else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a' + 10);
			else return false;
			w = (w << 4) | digit;
		}
		out[n++] = w;
	}
	return n && p < end && *p++ == '"';
}

static inline bool parse(const char *reply, Bands &out)
{
	Bands sample = {};
	bool seen = false;
	for (const char *p = reply; *p;) {
		while (*p == '\r' || *p == '\n') ++p;
		const char *line = p;
		while (*p && *p != '\r' && *p != '\n') ++p;
		size_t length = static_cast<size_t>(p - line);
		if (length == 2 && !memcmp(line,"OK",2)) {
			if (!seen || !*p) return false;
			out = sample;
			return true;
		}
		if ((length >= 5 && !memcmp(line,"ERROR",5)) || (length >= 10 && !memcmp(line,"+CME ERROR",10))) return false;
		if (length < 8 || memcmp(line,"+EPBSEH:",8)) continue;
		if (seen) return false;
		seen = true;
		line += 8;
		while (line < p && *line == ' ') ++line;
		if (!words(line,p,&sample.gsm,1) || line == p || *line++ != ',' ||
		    !words(line,p,&sample.umts,1) || line == p || *line++ != ',' ||
		    !words(line,p,sample.lte,8) || line == p || *line++ != ',' ||
		    !words(line,p,sample.nr,8) || line != p) return false;
	}
	return false;
}

template<typename Packet>
static inline void list(Packet &r, unsigned tag, const uint32_t (&mask)[8])
{
	uint8_t bytes[2 + 256*2];
	unsigned count = 0;
	for (unsigned i = 0; i < 256; ++i) {
		if (!(mask[i/32] & (1u << (i%32)))) continue;
		unsigned band = i + 1;
		bytes[2 + 2*count] = static_cast<uint8_t>(band);
		bytes[3 + 2*count] = static_cast<uint8_t>(band >> 8);
		++count;
	}
	bytes[0] = static_cast<uint8_t>(count);
	bytes[1] = static_cast<uint8_t>(count >> 8);
	r.append(tag,bytes,2 + count*2);
}

template<typename Packet>
static inline unsigned respond(const Bands &b, Packet &r)
{
	// Legacy QMI fields use named GSM/WCDMA bits. Only translate fields
	// mapped by EPBSEH. The separate LTE/NR lists contain actual band numbers.
	struct Bit { uint8_t mtk, qmi; };
	static const Bit gsm[] = {{1,8}, {3,7}, {4,21}, {7,19}};
	static const Bit umts[] = {{0,22}, {1,23}, {2,24}, {3,25}, {4,26}, {5,27}, {6,48}, {7,49}, {8,50}};
	uint64_t legacy = 0;
	for (const Bit &bit : gsm) if (b.gsm & (1u << bit.mtk)) legacy |= 1ULL << bit.qmi;
	for (const Bit &bit : umts) if (b.umts & (1u << bit.mtk)) legacy |= 1ULL << bit.qmi;
	unsigned count = 0;
	for (unsigned i = 0; i < 8; ++i)
		count += static_cast<unsigned>(__builtin_popcount(b.lte[i]) + __builtin_popcount(b.nr[i]));
	if (r.size + 7 + 22 + 10 + count*2 > sizeof(r.bytes)) { r.result(3); return 3; }
	r.result(0);
	uint8_t bytes[8];
	for (unsigned i = 0; i < 8; ++i) bytes[i] = static_cast<uint8_t>(legacy >> (8*i));
	r.append(1,bytes,sizeof(bytes));
	// QMI's old LTE bitmask defines bands 1..14, 17..21, 24..43.
	uint64_t lte = (b.lte[0] | (static_cast<uint64_t>(b.lte[1]) << 32)) &
	    (((1ULL << 43) - 1) & ~((3ULL << 14) | (3ULL << 21)));
	for (unsigned i = 0; i < 8; ++i) bytes[i] = static_cast<uint8_t>(lte >> (8*i));
	r.append(0x10,bytes,sizeof(bytes));
	list(r,0x12,b.lte);
	list(r,0x13,b.nr);
	return 0;
}

} // namespace bandCaps
} // namespace mt6855
