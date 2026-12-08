// SPDX-License-Identifier: GPL-3.0-or-later
// printf/scanf family over an AAPCS64 va_list (what bionic callers pass). The format is parsed here, every
// argument is fetched from the AAPCS va_list by its type, and each conversion is formatted by Darwin's snprintf.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <wchar.h>

#include "acompat.h"

uint64_t aapcs_va_gp(aapcs_va_list *ap)
{
	if (ap->gr_offs < 0) {
		uint64_t v = *(uint64_t *)((char *)ap->gr_top + ap->gr_offs);
		ap->gr_offs += 8;
		return v;
	}
	uint64_t v = *(uint64_t *)ap->stack;
	ap->stack = (char *)ap->stack + 8;
	return v;
}

double aapcs_va_fp(aapcs_va_list *ap)
{
	if (ap->vr_offs < 0) {
		double v = *(double *)((char *)ap->vr_top + ap->vr_offs);
		ap->vr_offs += 16;
		return v;
	}
	double v = *(double *)ap->stack;
	ap->stack = (char *)ap->stack + 8;
	return v;
}

// IEEE binary128 (Android arm64 long double) -> double
static double quad_to_double(const uint64_t q[2])
{
	uint64_t hi = q[1], lo = q[0];
	int sign = (int)(hi >> 63);
	int exp = (int)((hi >> 48) & 0x7fff);
	uint64_t mant = ((hi & 0xffffffffffffull) << 4) | (lo >> 60);   // top 52 bits of the 112-bit fraction
	union { uint64_t u; double d; } r;
	if (exp == 0) {
		r.u = (uint64_t)sign << 63;
	} else if (exp == 0x7fff) {
		r.u = ((uint64_t)sign << 63) | (0x7ffull << 52) | mant;
	} else {
		int e = exp - 16383 + 1023;
		if (e >= 0x7ff)
			r.u = ((uint64_t)sign << 63) | (0x7ffull << 52);
		else if (e <= 0)
			r.u = (uint64_t)sign << 63;
		else
			r.u = ((uint64_t)sign << 63) | ((uint64_t)e << 52) | mant;
	}
	return r.d;
}

long double aapcs_va_ld(aapcs_va_list *ap)
{
	uint64_t q[2];
	if (ap->vr_offs < 0) {
		memcpy(q, (char *)ap->vr_top + ap->vr_offs, 16);
		ap->vr_offs += 16;
	} else {
		uintptr_t s = ((uintptr_t)ap->stack + 15) & ~(uintptr_t)15;
		memcpy(q, (void *)s, 16);
		ap->stack = (void *)(s + 16);
	}
	return quad_to_double(q);
}

// ---------------------------------------------------------------- output buffer
typedef struct { char *buf; size_t cap, len; bool grow; } outbuf;

static void out_put(outbuf *o, const char *s, size_t n)
{
	if (o->grow && o->len + n + 1 > o->cap) {
		size_t nc = (o->cap ? o->cap * 2 : 256);
		while (nc < o->len + n + 1)
			nc *= 2;
		o->buf = realloc(o->buf, nc);
		o->cap = nc;
	}
	if (o->cap && o->len < o->cap - 1) {
		size_t c = n;
		if (c > o->cap - 1 - o->len)
			c = o->cap - 1 - o->len;
		memcpy(o->buf + o->len, s, c);
	}
	o->len += n;
	if (o->cap)
		o->buf[o->len < o->cap ? o->len : o->cap - 1] = 0;
}

static int engine(outbuf *o, const char *fmt, aapcs_va_list *ap)
{
	const char *p = fmt;
	while (*p) {
		const char *pct = strchr(p, '%');
		if (!pct) {
			out_put(o, p, strlen(p));
			break;
		}
		out_put(o, p, (size_t)(pct - p));
		const char *q = pct + 1;
		char spec[64];
		size_t sl = 0;
		spec[sl++] = '%';
		int width = 0, prec = 0;
		bool wstar = false, pstar = false;
		while (*q && strchr("-+ #0'", *q) && sl < 40)
			spec[sl++] = *q++;
		if (*q == '*') {
			wstar = true;
			spec[sl++] = *q++;
			width = (int)aapcs_va_gp(ap);
		} else
			while (*q >= '0' && *q <= '9' && sl < 40)
				spec[sl++] = *q++;
		if (*q == '.') {
			spec[sl++] = *q++;
			if (*q == '*') {
				pstar = true;
				spec[sl++] = *q++;
				prec = (int)aapcs_va_gp(ap);
			} else
				while (*q >= '0' && *q <= '9' && sl < 40)
					spec[sl++] = *q++;
		}
		int lmod = 0;  // 1 hh 2 h 3 l 4 ll/j/q 5 z/t 6 L
		for (;;) {
			if (*q == 'h') { lmod = lmod == 2 ? 1 : 2; q++; }
			else if (*q == 'l') { lmod = lmod == 3 ? 4 : 3; q++; }
			else if (*q == 'j' || *q == 'q') { lmod = 4; q++; }
			else if (*q == 'z' || *q == 't') { lmod = 5; q++; }
			else if (*q == 'L') { lmod = 6; q++; }
			else break;
		}
		char conv = *q;
		if (!conv)
			break;
		q++;
		char tmp[512];
		char *res = tmp;
		int n = 0;
#define FMT(...)                                                                                     \
	do {                                                                                         \
		n = wstar && pstar ? snprintf(tmp, sizeof(tmp), spec, width, prec, __VA_ARGS__)      \
		    : wstar        ? snprintf(tmp, sizeof(tmp), spec, width, __VA_ARGS__)            \
		    : pstar        ? snprintf(tmp, sizeof(tmp), spec, prec, __VA_ARGS__)             \
				   : snprintf(tmp, sizeof(tmp), spec, __VA_ARGS__);                  \
		if (n >= (int)sizeof(tmp)) {                                                         \
			res = malloc((size_t)n + 1);                                                 \
			if (wstar && pstar) snprintf(res, (size_t)n + 1, spec, width, prec, __VA_ARGS__); \
			else if (wstar) snprintf(res, (size_t)n + 1, spec, width, __VA_ARGS__);      \
			else if (pstar) snprintf(res, (size_t)n + 1, spec, prec, __VA_ARGS__);       \
			else snprintf(res, (size_t)n + 1, spec, __VA_ARGS__);                        \
		}                                                                                    \
	} while (0)
		switch (conv) {
		case '%':
			out_put(o, "%", 1);
			p = q;
			continue;
		case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': case 'c': case 'C': {
			uint64_t v = aapcs_va_gp(ap);
			if (conv == 'C' || (conv == 'c' && lmod == 3)) {
				wchar_t wc = (wchar_t)v;
				char mb[8] = { 0 };
				wctomb(mb, wc);
				spec[sl++] = 's';
				spec[sl] = 0;
				FMT(mb);
				break;
			}
			if (conv == 'c') {
				spec[sl++] = 'c';
				spec[sl] = 0;
				FMT((int)v);
				break;
			}
			memcpy(spec + sl, "ll", 2);
			sl += 2;
			spec[sl++] = conv;
			spec[sl] = 0;
			bool sgn = conv == 'd' || conv == 'i';
			long long sv;
			unsigned long long uv;
			switch (lmod) {
			case 1: sv = (signed char)v; uv = (unsigned char)v; break;
			case 2: sv = (short)v; uv = (unsigned short)v; break;
			case 0: sv = (int)v; uv = (unsigned)v; break;
			default: sv = (long long)v; uv = v; break;
			}
			if (sgn)
				FMT(sv);
			else
				FMT(uv);
			break;
		}
		case 'p':
			spec[sl++] = 'p';
			spec[sl] = 0;
			FMT((void *)aapcs_va_gp(ap));
			break;
		case 's': case 'S': {
			const void *s = (const void *)aapcs_va_gp(ap);
			if (conv == 'S' || lmod == 3) {
				spec[sl++] = 'l';
			}
			spec[sl++] = 's';
			spec[sl] = 0;
			FMT(s ? s : (conv == 'S' || lmod == 3) ? (const void *)L"(null)" : (const void *)"(null)");
			break;
		}
		case 'm': {
			spec[sl++] = 's';
			spec[sl] = 0;
			FMT(strerror(xlat_errno_l2d(errno)));
			break;
		}
		case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
			double d = lmod == 6 ? (double)aapcs_va_ld(ap) : aapcs_va_fp(ap);
			spec[sl++] = conv;
			spec[sl] = 0;
			FMT(d);
			break;
		}
		case 'n': {
			void *dst = (void *)aapcs_va_gp(ap);
			switch (lmod) {
			case 1: *(signed char *)dst = (signed char)o->len; break;
			case 2: *(short *)dst = (short)o->len; break;
			case 0: *(int *)dst = (int)o->len; break;
			default: *(long long *)dst = (long long)o->len; break;
			}
			p = q;
			continue;
		}
		default:
			out_put(o, pct, (size_t)(q - pct));
			p = q;
			continue;
		}
#undef FMT
		if (n > 0)
			out_put(o, res, (size_t)n);
		if (res != tmp)
			free(res);
		p = q;
	}
	return (int)o->len;
}

int bionic_vsnprintf_impl(char *buf, size_t n, const char *fmt, aapcs_va_list *ap)
{
	outbuf o = { buf, n, 0, false };
	if (n)
		buf[0] = 0;
	return engine(&o, fmt, ap);
}

int bionic_vasprintf_impl(char **out, const char *fmt, aapcs_va_list *ap)
{
	outbuf o = { NULL, 0, 0, true };
	out_put(&o, "", 0);
	int r = engine(&o, fmt, ap);
	*out = o.buf;
	return r;
}

int bionic_vsscanf_impl(const char *s, const char *fmt, aapcs_va_list *ap)
{
	void *p[32] = { 0 };
	int n = 0;
	for (const char *f = fmt; *f && n < 32; f++) {
		if (*f != '%')
			continue;
		f++;
		if (*f == '%')
			continue;
		if (*f == '*') {   // suppressed: no argument
			continue;
		}
		p[n++] = (void *)aapcs_va_gp(ap);
		while (*f && !strchr("diouxXaAeEfFgGsScC[pn", *f))
			f++;
		if (*f == '[') {
			f++;
			if (*f == '^') f++;
			if (*f == ']') f++;
			while (*f && *f != ']') f++;
		}
		if (!*f)
			break;
	}
	return sscanf(s, fmt, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13],
		      p[14], p[15], p[16], p[17], p[18], p[19], p[20], p[21], p[22], p[23], p[24], p[25], p[26], p[27],
		      p[28], p[29], p[30], p[31]);
}

// ---------------------------------------------------------------- entry points used by the variadic trampolines and
// directly as bionic's v* functions (an AAPCS64 va_list argument arrives as a pointer: it is a 32-byte struct)
int bionic_vsnprintf_p(char *buf, size_t n, const char *fmt, aapcs_va_list *ap)
{
	aapcs_va_list c = *ap;
	return bionic_vsnprintf_impl(buf, n, fmt, &c);
}
int bionic_vsprintf_p(char *buf, const char *fmt, aapcs_va_list *ap)
{
	aapcs_va_list c = *ap;
	return bionic_vsnprintf_impl(buf, (size_t)1 << 30, fmt, &c);
}
int bionic_vfprintf_p(FILE *f, const char *fmt, aapcs_va_list *ap)
{
	char *s;
	aapcs_va_list c = *ap;
	int r = bionic_vasprintf_impl(&s, fmt, &c);
	fwrite(s, 1, (size_t)r, f);
	free(s);
	return r;
}
int bionic_vprintf_p(const char *fmt, aapcs_va_list *ap) { return bionic_vfprintf_p(stdout, fmt, ap); }
int bionic_vasprintf_p(char **out, const char *fmt, aapcs_va_list *ap)
{
	aapcs_va_list c = *ap;
	return bionic_vasprintf_impl(out, fmt, &c);
}
int bionic_vsscanf_p(const char *s, const char *fmt, aapcs_va_list *ap)
{
	aapcs_va_list c = *ap;
	return bionic_vsscanf_impl(s, fmt, &c);
}
int bionic_vswprintf_p(wchar_t *buf, size_t n, const wchar_t *wfmt, aapcs_va_list *ap)
{
	char fmt[512], *out;
	size_t i;
	for (i = 0; wfmt[i] && i < sizeof(fmt) - 1; i++)
		fmt[i] = (char)wfmt[i];
	fmt[i] = 0;
	aapcs_va_list c = *ap;
	int r = bionic_vasprintf_impl(&out, fmt, &c);
	size_t k;
	for (k = 0; n && k < n - 1 && out[k]; k++)
		buf[k] = (unsigned char)out[k];
	if (n)
		buf[k] = 0;
	free(out);
	return (size_t)r < n ? r : -1;
}
void bionic_vsyslog_p(int pri, const char *fmt, aapcs_va_list *ap)
{
	char buf[1024];
	bionic_vsnprintf_p(buf, sizeof(buf), fmt, ap);
	ADBG("syslog(%d): %s", pri, buf);
}
int bionic___vsnprintf_chk(char *buf, size_t n, int flags, size_t slen, const char *fmt, aapcs_va_list *ap)
{
	(void)flags; (void)slen;
	return bionic_vsnprintf_p(buf, n, fmt, ap);
}
int bionic___vsprintf_chk(char *buf, int flags, size_t slen, const char *fmt, aapcs_va_list *ap)
{
	(void)flags;
	return bionic_vsnprintf_p(buf, slen, fmt, ap);
}
