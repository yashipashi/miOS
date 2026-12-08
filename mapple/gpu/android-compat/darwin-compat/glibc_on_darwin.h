// SPDX-License-Identifier: GPL-3.0-or-later
// mapple android-compat: glibc extensions used by libhybris's hooks.c, declared for Darwin.
// Implemented in glibc_on_darwin.c. Force-included after darwin_compat.h into the libhybris C sources.
#ifndef MAPPLE_GLIBC_ON_DARWIN_H
#define MAPPLE_GLIBC_ON_DARWIN_H
#ifdef __APPLE__
#include <stdio.h>
#include <wchar.h>
#include <pthread.h>
#include <time.h>
#include <signal.h>
#include <xlocale.h>
#include <sys/syscall.h>
#include <unistd.h>

#define __NR_gettid 0x7fff0001        // handled by mapple_syscall()
#define SYS_futex 0x7fff0002
#define syscall mapple_syscall
long mapple_syscall(long nr, ...);

int *__errno_location(void);
#include <TargetConditionals.h>
#include <stdlib.h>
#include <dirent.h>
#if TARGET_OS_IPHONE
// iOS lacks system() and scandirat(); libhybris hooks them (never reached by the GPU closure)
#define system mapple_system
int mapple_system(const char *cmd);
int scandirat(int dirfd, const char *dir, struct dirent ***list, int (*sel)(const struct dirent *),
	      int (*cmp)(const struct dirent **, const struct dirent **));
#endif
#define MREMAP_MAYMOVE 1
#define MREMAP_FIXED 2
void *mremap(void *old, size_t old_size, size_t new_size, int flags, ...);
int clearenv(void);
int clone(int (*fn)(void *), void *stack, int flags, void *arg, ...);
void *memrchr(const void *s, int c, size_t n);
wchar_t *wmempcpy(wchar_t *d, const wchar_t *s, size_t n);
int strverscmp(const char *a, const char *b);
struct mallinfo { size_t arena, ordblks, smblks, hblks, hblkhd, usmblks, fsmblks, uordblks, fordblks, keepcost; };
struct mallinfo mallinfo(void);

FILE *fopen64(const char *p, const char *m);
FILE *freopen64(const char *p, const char *m, FILE *f);
int fseeko64(FILE *f, off_t o, int w);
off_t ftello64(FILE *f);
int fgetpos64(FILE *f, off_t *p);
int fsetpos64(FILE *f, const off_t *p);
int __fsetlocking(FILE *f, int t);
int __freadable(FILE *f);
int __fwritable(FILE *f);
int __freading(FILE *f);
int __fwriting(FILE *f);
int __flbf(FILE *f);
void _flushlbf(void);
#define fflush_unlocked fflush
#define fgetc_unlocked getc_unlocked
#define fputc_unlocked putc_unlocked
#define fgets_unlocked fgets
#define fputs_unlocked fputs
#define fread_unlocked fread
#define fwrite_unlocked fwrite
int __vsnprintf_chk(char *s, size_t n, int flag, size_t slen, const char *fmt, va_list ap);
int __vsprintf_chk(char *s, int flag, size_t slen, const char *fmt, va_list ap);

struct mntent;
FILE *setmntent(const char *f, const char *t);
struct mntent *getmntent(FILE *f);
struct mntent *getmntent_r(FILE *f, struct mntent *m, char *b, int n);
int endmntent(FILE *f);

int pthread_mutex_timedlock(pthread_mutex_t *m, const struct timespec *abstime);
int pthread_rwlock_timedrdlock(pthread_rwlock_t *l, const struct timespec *abstime);
int pthread_rwlock_timedwrlock(pthread_rwlock_t *l, const struct timespec *abstime);
int pthread_rwlockattr_getkind_np(const pthread_rwlockattr_t *a, int *k);
int pthread_rwlockattr_setkind_np(pthread_rwlockattr_t *a, int k);
int pthread_condattr_getclock(const pthread_condattr_t *a, clockid_t *c);
int pthread_condattr_setclock(pthread_condattr_t *a, clockid_t c);
int pthread_cond_clockwait(pthread_cond_t *c, pthread_mutex_t *m, clockid_t clk, const struct timespec *abstime);
int pthread_getattr_np(pthread_t t, pthread_attr_t *a);
int pthread_setschedprio(pthread_t t, int prio);

typedef void *timer_t;
struct itimerspec { struct timespec it_interval, it_value; };
int timer_create(clockid_t c, struct sigevent *e, timer_t *t);
int timer_delete(timer_t t);
int timer_settime(timer_t t, int f, const struct itimerspec *n, struct itimerspec *o);
int timer_gettime(timer_t t, struct itimerspec *v);
int timer_getoverrun(timer_t t);
#endif
#endif
