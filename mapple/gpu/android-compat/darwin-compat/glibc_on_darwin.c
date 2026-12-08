// SPDX-License-Identifier: GPL-3.0-or-later
// mapple android-compat: glibc extensions used by libhybris's hooks.c, implemented over Darwin's libSystem.
// Most are trivial; the ones the GPU stack can reach (timed locks, futex wake) are real implementations.
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sched.h>
#include "darwin_compat.h"
#include "glibc_on_darwin.h"
#undef syscall

char *program_invocation_name = "acompat", *program_invocation_short_name = "acompat";
__attribute__((constructor)) static void init_progname(void)
{
	program_invocation_name = program_invocation_short_name = (char *)getprogname();
}

extern int __ulock_wake(uint32_t operation, void *addr, uint64_t wake_value);

long mapple_syscall(long nr, ...)
{
	va_list ap;
	va_start(ap, nr);
	long r;
	if (nr == __NR_gettid) {
		uint64_t t;
		pthread_threadid_np(NULL, &t);
		r = (long)t;
	} else if (nr == SYS_futex) {
		void *addr = va_arg(ap, void *);
		int op = va_arg(ap, int), val = va_arg(ap, int);
		if ((op & 0x7f) == 1 /* FUTEX_WAKE */) {
			__ulock_wake(1 | (val > 1 ? 0x100 : 0), addr, 0);
			r = 0;
		} else {
			errno = ENOSYS;
			r = -1;
		}
	} else {
		errno = ENOSYS;
		r = -1;
	}
	va_end(ap);
	return r;
}

int *__errno_location(void) { return &errno; }
#include <sys/mman.h>
void *mremap(void *old, size_t old_size, size_t new_size, int flags, ...)
{
	// Only the MAYMOVE growth of hooks_shm's anonymous shared area uses this.
	if (!(flags & MREMAP_MAYMOVE)) { errno = ENOMEM; return MAP_FAILED; }
	void *n = mmap(NULL, new_size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
	if (n == MAP_FAILED) return n;
	memcpy(n, old, old_size < new_size ? old_size : new_size);
	munmap(old, old_size);
	return n;
}
int clearenv(void) { return 0; }
int clone(int (*fn)(void *), void *stack, int flags, void *arg, ...)
{
	(void)fn; (void)stack; (void)flags; (void)arg;
	errno = ENOSYS;
	return -1;
}
void *memrchr(const void *s, int c, size_t n)
{
	const unsigned char *p = (const unsigned char *)s + n;
	while (n--)
		if (*--p == (unsigned char)c)
			return (void *)p;
	return NULL;
}
wchar_t *wmempcpy(wchar_t *d, const wchar_t *s, size_t n) { return wmemcpy(d, s, n) + n; }
int strverscmp(const char *a, const char *b) { return strcmp(a, b); }   // only used for sorting
struct mallinfo mallinfo(void) { struct mallinfo m; memset(&m, 0, sizeof(m)); return m; }

FILE *fopen64(const char *p, const char *m) { return fopen(p, m); }
FILE *freopen64(const char *p, const char *m, FILE *f) { return freopen(p, m, f); }
int fseeko64(FILE *f, off_t o, int w) { return fseeko(f, o, w); }
off_t ftello64(FILE *f) { return ftello(f); }
int fgetpos64(FILE *f, off_t *p) { return fgetpos(f, p); }
int fsetpos64(FILE *f, const off_t *p) { return fsetpos(f, p); }
int __fsetlocking(FILE *f, int t) { (void)f; (void)t; return 1; }
int __freadable(FILE *f) { (void)f; return 1; }
int __fwritable(FILE *f) { (void)f; return 1; }
int __freading(FILE *f) { (void)f; return 0; }
int __fwriting(FILE *f) { (void)f; return 0; }
int __flbf(FILE *f) { (void)f; return 0; }
void _flushlbf(void) { fflush(NULL); }
// hooks.c's own __sprintf_chk/__snprintf_chk hooks call these with a Darwin va_list. The AAPCS-ABI versions that
// ELF code reaches are in shim/bionic_printf.c and take precedence in the hook lookup.
int __vsnprintf_chk(char *s, size_t n, int flag, size_t slen, const char *fmt, va_list ap)
{
	(void)flag; (void)slen;
	return vsnprintf(s, n, fmt, ap);
}
int __vsprintf_chk(char *s, int flag, size_t slen, const char *fmt, va_list ap)
{
	(void)flag;
	return vsnprintf(s, slen, fmt, ap);
}

FILE *setmntent(const char *f, const char *t) { (void)f; (void)t; errno = ENOENT; return NULL; }
struct mntent *getmntent(FILE *f) { (void)f; return NULL; }
struct mntent *getmntent_r(FILE *f, struct mntent *m, char *b, int n) { (void)f; (void)m; (void)b; (void)n; return NULL; }
int endmntent(FILE *f) { (void)f; return 1; }

static int deadline_passed(const struct timespec *abstime)
{
	struct timespec now;
	clock_gettime(CLOCK_REALTIME, &now);
	return now.tv_sec > abstime->tv_sec || (now.tv_sec == abstime->tv_sec && now.tv_nsec >= abstime->tv_nsec);
}
#define TIMED(trylock)                                   \
	for (;;) {                                       \
		int r = (trylock);                       \
		if (r != EBUSY)                          \
			return r;                        \
		if (deadline_passed(abstime))            \
			return ETIMEDOUT;                \
		usleep(50);                              \
	}
int pthread_mutex_timedlock(pthread_mutex_t *m, const struct timespec *abstime) { TIMED(pthread_mutex_trylock(m)); }
int pthread_rwlock_timedrdlock(pthread_rwlock_t *l, const struct timespec *abstime) { TIMED(pthread_rwlock_tryrdlock(l)); }
int pthread_rwlock_timedwrlock(pthread_rwlock_t *l, const struct timespec *abstime) { TIMED(pthread_rwlock_trywrlock(l)); }
int pthread_rwlockattr_getkind_np(const pthread_rwlockattr_t *a, int *k) { (void)a; *k = 0; return 0; }
int pthread_rwlockattr_setkind_np(pthread_rwlockattr_t *a, int k) { (void)a; (void)k; return 0; }
int pthread_condattr_getclock(const pthread_condattr_t *a, clockid_t *c) { (void)a; *c = CLOCK_REALTIME; return 0; }
int pthread_condattr_setclock(pthread_condattr_t *a, clockid_t c)
{
	(void)a;
	return c == CLOCK_REALTIME ? 0 : 0;  // TODO: CLOCK_MONOTONIC waits are treated as REALTIME deadlines
}
int pthread_cond_clockwait(pthread_cond_t *c, pthread_mutex_t *m, clockid_t clk, const struct timespec *abstime)
{
	if (clk == CLOCK_REALTIME)
		return pthread_cond_timedwait(c, m, abstime);
	struct timespec now, rel;
	clock_gettime(clk, &now);
	rel.tv_sec = abstime->tv_sec - now.tv_sec;
	rel.tv_nsec = abstime->tv_nsec - now.tv_nsec;
	if (rel.tv_nsec < 0) { rel.tv_nsec += 1000000000; rel.tv_sec--; }
	if (rel.tv_sec < 0) return ETIMEDOUT;
	return pthread_cond_timedwait_relative_np(c, m, &rel);
}
int pthread_getattr_np(pthread_t t, pthread_attr_t *a)
{
	pthread_attr_init(a);
	size_t sz = pthread_get_stacksize_np(t);
	void *top = pthread_get_stackaddr_np(t);
	pthread_attr_setstack(a, (char *)top - sz, sz);
	return 0;
}
int pthread_setschedprio(pthread_t t, int prio) { (void)t; (void)prio; return 0; }

int timer_create(clockid_t c, struct sigevent *e, timer_t *t) { (void)c; (void)e; (void)t; errno = ENOSYS; return -1; }
int timer_delete(timer_t t) { (void)t; errno = ENOSYS; return -1; }
int timer_settime(timer_t t, int f, const struct itimerspec *n, struct itimerspec *o) { (void)t; (void)f; (void)n; (void)o; errno = ENOSYS; return -1; }
int timer_gettime(timer_t t, struct itimerspec *v) { (void)t; (void)v; errno = ENOSYS; return -1; }
int timer_getoverrun(timer_t t) { (void)t; errno = ENOSYS; return -1; }

#if TARGET_OS_IPHONE
#undef system
int mapple_system(const char *cmd) { (void)cmd; errno = ENOSYS; return -1; }
// libc++abi on iOS 16 does not export __cxa_thread_atexit; Darwin's primitive is _tlv_atexit
extern void _tlv_atexit(void (*fn)(void *), void *obj);
int __cxa_thread_atexit(void (*fn)(void *), void *obj, void *dso)
{
	(void)dso;
	_tlv_atexit(fn, obj);
	return 0;
}
int scandirat(int dirfd, const char *dir, struct dirent ***list, int (*sel)(const struct dirent *),
	      int (*cmp)(const struct dirent **, const struct dirent **))
{
	(void)dirfd; (void)dir; (void)list; (void)sel; (void)cmp;
	errno = ENOSYS;
	return -1;
}
#endif
