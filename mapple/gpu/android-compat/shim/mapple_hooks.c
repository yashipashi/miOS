// SPDX-License-Identifier: GPL-3.0-or-later
// The Darwin hook table: consulted by libhybris's linker before its own (glibc-ABI) hook tables, through
// hybris_set_hook_callback(). It holds
//   - every bionic entry point whose ABI differs on Darwin (variadic calls, va_list, struct layouts, constants,
//     long double, errno numbers) -> shim/bionic_*.c
//   - Android library stand-ins -> shim/android_stubs.c
//   - libSystem functions with an identical ABI that libhybris does not list (it loads Android's real libm etc.
//     on Linux; we serve them from libSystem) -> PASS
// A name in neither this table nor libhybris's resolves through the ELF images, and fails the load if absent.
#include <ctype.h>
#include <fenv.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <sys/resource.h>
#include <xlocale.h>

#include <hybris/common/hooks.h>
#include "acompat.h"

typedef struct { const char *name; void *addr; } hook;

#define W(n) extern char bionic_##n[];
#define WD(n, f) extern char f[];
#include "mapple_hooks.def"
#undef W
#undef WD

#define W(n) { #n, (void *)bionic_##n },
#define WD(n, f) { #n, (void *)f },
#define PASS(n) { #n, (void *)&n },
static hook table[] = {
#include "mapple_hooks.def"
	// identical ABI: libm
	PASS(acos) PASS(asin) PASS(atan) PASS(atan2) PASS(cos) PASS(cosh) PASS(sin) PASS(sinh) PASS(tan) PASS(tanh)
	PASS(exp) PASS(exp2) PASS(log) PASS(log10) PASS(log2) PASS(log2f) PASS(pow) PASS(fmod) PASS(sqrt) PASS(sqrtf)
	PASS(floor) PASS(floorf) PASS(ceil) PASS(ceilf) PASS(fabs) PASS(fabsf) PASS(powf) PASS(expf) PASS(logf)
	PASS(sinf) PASS(cosf) PASS(tanf) PASS(atan2f) PASS(atanf) PASS(acosf) PASS(asinf) PASS(exp2f) PASS(ldexp)
	PASS(ldexpf) PASS(frexp) PASS(frexpf) PASS(roundf) PASS(round) PASS(lroundf) PASS(truncf) PASS(trunc)
	PASS(fmodf) PASS(fmaxf) PASS(fminf) PASS(fmax) PASS(fmin) PASS(modf) PASS(modff) PASS(cbrt) PASS(cbrtf)
	PASS(log10f) PASS(hypot) PASS(hypotf) PASS(rint) PASS(rintf) PASS(lrintf) PASS(nearbyint) PASS(nearbyintf)
	PASS(fegetround) PASS(fesetround) PASS(feclearexcept) PASS(fetestexcept)
	// identical ABI: string, ctype, wide characters, locale-taking conversions
	PASS(memchr) PASS(memcmp) PASS(memcpy) PASS(memmove) PASS(memset) PASS(strlen) PASS(strcmp) PASS(strncmp)
	PASS(strchr) PASS(strrchr) PASS(strstr) PASS(strcat) PASS(strcpy) PASS(strncpy) PASS(strcspn) PASS(strspn)
	PASS(strdup) PASS(strndup) PASS(strnlen) PASS(strcasecmp) PASS(strncasecmp) PASS(strcoll) PASS(strxfrm)
	PASS(strtok_r) PASS(strpbrk) PASS(strtol) PASS(strtoll) PASS(strtoul) PASS(strtoull) PASS(strtod) PASS(strtof)
	PASS(strtod_l) PASS(strtof_l) PASS(strtoll_l) PASS(strtoull_l) PASS(atoi) PASS(atol) PASS(atof) PASS(ldiv)
	PASS(isalnum) PASS(isalpha) PASS(isdigit) PASS(islower) PASS(isupper) PASS(isspace) PASS(isxdigit)
	PASS(isprint) PASS(ispunct) PASS(iscntrl) PASS(isgraph) PASS(tolower) PASS(toupper)
	PASS(iswalpha) PASS(iswblank) PASS(iswcntrl) PASS(iswdigit) PASS(iswlower) PASS(iswprint) PASS(iswpunct)
	PASS(iswspace) PASS(iswupper) PASS(iswxdigit) PASS(towlower) PASS(towupper) PASS(btowc) PASS(wctob)
	PASS(wcslen) PASS(wcscoll) PASS(wcsxfrm) PASS(wmemchr) PASS(wmemcmp) PASS(wmemcpy) PASS(wmemmove) PASS(wmemset)
	PASS(wcstod) PASS(wcstof) PASS(wcstol) PASS(wcstoll) PASS(wcstoul) PASS(wcstoull) PASS(mbtowc)
	PASS(uselocale) PASS(freelocale) PASS(localeconv)
	// identical ABI: memory, stdio streams, time, process
	PASS(malloc) PASS(calloc) PASS(realloc) PASS(free) PASS(posix_memalign) PASS(qsort) PASS(bsearch)
	PASS(getenv) PASS(setenv) PASS(exit) PASS(_exit) PASS(abort) PASS(atexit) PASS(arc4random)
	PASS(fread) PASS(fwrite) PASS(fputc) PASS(fputs) PASS(puts) PASS(putchar) PASS(getc) PASS(fgetc) PASS(ungetc)
	PASS(fgets) PASS(feof) PASS(ferror) PASS(fflush) PASS(fclose) PASS(fseek) PASS(ftell) PASS(fseeko)
	PASS(ftello) PASS(fileno) PASS(setvbuf) PASS(rewind)
	PASS(time) PASS(nanosleep) PASS(localtime_r) PASS(gmtime_r) PASS(mktime) PASS(strftime)
	PASS(getpid) PASS(getppid) PASS(getuid) PASS(geteuid) PASS(getgid) PASS(getegid) PASS(isatty)
	PASS(getrusage) PASS(sched_yield) PASS(alarm) PASS(usleep) PASS(sleep)
	PASS(pthread_self) PASS(pthread_equal) PASS(pthread_detach) PASS(pthread_join)
	// setjmp/longjmp must not be wrapped (a wrapper frame would be saved). bionic's jmp_buf (32 longs) is larger
	// than Darwin's (48 ints), and the vendor code only uses it opaquely.
	PASS(setjmp) PASS(longjmp)
};
#undef W
#undef WD
#undef PASS

static int cmp(const void *a, const void *b) { return strcmp(((const hook *)a)->name, ((const hook *)b)->name); }

void *acompat_shim_lookup(const char *name)
{
	static int sorted;
	if (!sorted) {
		qsort(table, sizeof(table) / sizeof(table[0]), sizeof(hook), cmp);
		sorted = 1;
	}
	hook key = { name, NULL };
	hook *h = bsearch(&key, table, sizeof(table) / sizeof(table[0]), sizeof(hook), cmp);
	return h ? h->addr : NULL;
}

static void *mapple_hook_cb(const char *sym, const char *requester)
{
	void *a = acompat_shim_lookup(sym);
	ATRACE("hook %s (%s) -> %p", sym, requester, a);
	return a;
}

void acompat_install_hooks(void) { hybris_set_hook_callback(mapple_hook_cb); }
