// SPDX-License-Identifier: GPL-3.0-or-later
// bionic libc/libm/libdl entry points whose ABI differs from Darwin's libSystem: struct layouts (stat, utsname,
// sigset_t, mbstate_t), constants (open flags, errno, clocks, sysconf names, rlimits, locale categories), long
// double (binary128 on Android), file paths (/vendor, /proc) and the device bridge. Entry points with identical
// ABI are bound straight to libSystem in symtab.c.
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <xlocale.h>
#include <pthread.h>

#include "acompat.h"

#define FAILS(expr)                                   \
	({                                            \
		__typeof__(expr) _r = (expr);         \
		if (_r == (__typeof__(_r))-1)         \
			set_bionic_errno_from_darwin(); \
		_r;                                   \
	})

// ---------------------------------------------------------------- errno, data symbols
int *bionic___errno(void) { return __error(); }
FILE *bionic_stdin_var, *bionic_stdout_var, *bionic_stderr_var;
char **bionic_environ_var;
__attribute__((constructor)) static void init_data_syms(void)
{
	extern char ***_NSGetEnviron(void);
	bionic_stdin_var = stdin;
	bionic_stdout_var = stdout;
	bionic_stderr_var = stderr;
	bionic_environ_var = *_NSGetEnviron();
}

// ---------------------------------------------------------------- fortify
void bionic___stack_chk_fail(void)
{
	ALOG("FATAL: stack corruption detected (__stack_chk_fail) called from %p", __builtin_return_address(0));
	abort();
}
static void chk_fail(const char *what)
{
	ALOG("FATAL: FORTIFY: %s overflow", what);
	abort();
}
void *bionic___memcpy_chk(void *d, const void *s, size_t n, size_t dl)
{
	if (n > dl) chk_fail("memcpy");
	return memcpy(d, s, n);
}
void *bionic___memset_chk(void *d, int c, size_t n, size_t dl)
{
	if (n > dl) chk_fail("memset");
	return memset(d, c, n);
}
size_t bionic___strlen_chk(const char *s, size_t sl)
{
	size_t n = strlen(s);
	if (n >= sl) chk_fail("strlen");
	return n;
}
char *bionic___strcpy_chk(char *d, const char *s, size_t dl)
{
	if (strlen(s) >= dl) chk_fail("strcpy");
	return strcpy(d, s);
}
char *bionic___strncpy_chk(char *d, const char *s, size_t n, size_t dl)
{
	if (n > dl) chk_fail("strncpy");
	return strncpy(d, s, n);
}
char *bionic___strncpy_chk2(char *d, const char *s, size_t n, size_t dl, size_t sl)
{
	(void)sl;
	if (n > dl) chk_fail("strncpy");
	return strncpy(d, s, n);
}
char *bionic___strrchr_chk(const char *s, int c, size_t sl) { (void)sl; return strrchr(s, c); }
ssize_t bionic_read(int fd, void *b, size_t n) { return FAILS(read(fd, b, n)); }
ssize_t bionic_write(int fd, const void *b, size_t n) { return FAILS(write(fd, b, n)); }
ssize_t bionic_pread(int fd, void *b, size_t n, off_t o) { return FAILS(pread(fd, b, n, o)); }
ssize_t bionic___read_chk(int fd, void *b, size_t n, size_t bl)
{
	if (n > bl) chk_fail("read");
	return bionic_read(fd, b, n);
}
ssize_t bionic___write_chk(int fd, const void *b, size_t n, size_t bl)
{
	if (n > bl) chk_fail("write");
	return bionic_write(fd, b, n);
}
size_t bionic___fwrite_chk(const void *b, size_t sz, size_t n, FILE *f, size_t bl)
{
	(void)bl;
	return fwrite(b, sz, n, f);
}

// ---------------------------------------------------------------- files and the device bridge
int bionic_open_p(const char *path, int lflags, aapcs_va_list *ap)
{
	int mode = (lflags & 0100 /* O_CREAT */) ? (int)aapcs_va_gp(ap) : 0;
	return vfs_open(path, lflags, mode);
}
int bionic___open_2(const char *path, int lflags) { return vfs_open(path, lflags, 0); }
int bionic_close(int fd)
{
	dev_close(fd);
	return FAILS(close(fd));
}
int bionic_ioctl_p(int fd, int req, aapcs_va_list *ap)
{
	void *arg = (void *)aapcs_va_gp(ap);
	bool handled;
	int r = dev_ioctl(fd, (unsigned)req, arg, &handled);
	if (handled)
		return r;
	ADBG("ioctl(%d, 0x%x) on a non-bridged fd", fd, (unsigned)req);
	return FAILS(ioctl(fd, (unsigned long)(unsigned)req, arg));
}
int bionic_fcntl_p(int fd, int cmd, aapcs_va_list *ap)
{
	uint64_t arg = aapcs_va_gp(ap);
	switch (cmd) {
	case 0: return FAILS(fcntl(fd, F_DUPFD, (int)arg));
	case 1030: return FAILS(fcntl(fd, F_DUPFD_CLOEXEC, (int)arg));
	case 1: return FAILS(fcntl(fd, F_GETFD));
	case 2: return FAILS(fcntl(fd, F_SETFD, (int)arg));
	case 3: {
		int r = fcntl(fd, F_GETFL);
		if (r < 0) { set_bionic_errno_from_darwin(); return r; }
		return xlat_oflags_d2l(r);
	}
	case 4: return FAILS(fcntl(fd, F_SETFL, xlat_oflags_l2d((int)arg)));
	default:
		ADBG("fcntl(%d, %d): unsupported, EINVAL", fd, cmd);
		errno = 22;
		return -1;
	}
}

// Linux arm64 struct stat (asm-generic layout, 128 bytes)
struct lstat64 {
	uint64_t st_dev, st_ino;
	uint32_t st_mode, st_nlink, st_uid, st_gid;
	uint64_t st_rdev, __pad1;
	int64_t st_size;
	int32_t st_blksize, __pad2;
	int64_t st_blocks;
	int64_t st_atime_, st_atime_nsec, st_mtime_, st_mtime_nsec, st_ctime_, st_ctime_nsec;
	uint32_t __unused4, __unused5;
};
static int stat_out(int r, const struct stat *s, struct lstat64 *o)
{
	if (r != 0) {
		set_bionic_errno_from_darwin();
		return r;
	}
	memset(o, 0, sizeof(*o));
	o->st_dev = (uint64_t)s->st_dev;
	o->st_ino = s->st_ino;
	o->st_mode = s->st_mode;
	o->st_nlink = s->st_nlink;
	o->st_uid = s->st_uid;
	o->st_gid = s->st_gid;
	o->st_rdev = (uint64_t)s->st_rdev;
	o->st_size = s->st_size;
	o->st_blksize = s->st_blksize;
	o->st_blocks = s->st_blocks;
	o->st_atime_ = s->st_atimespec.tv_sec; o->st_atime_nsec = s->st_atimespec.tv_nsec;
	o->st_mtime_ = s->st_mtimespec.tv_sec; o->st_mtime_nsec = s->st_mtimespec.tv_nsec;
	o->st_ctime_ = s->st_ctimespec.tv_sec; o->st_ctime_nsec = s->st_ctimespec.tv_nsec;
	return 0;
}
int bionic_stat(const char *p, struct lstat64 *o)
{
	char b[1024]; struct stat s;
	return stat_out(stat(vfs_translate(p, b, sizeof(b)), &s), &s, o);
}
int bionic_lstat(const char *p, struct lstat64 *o)
{
	char b[1024]; struct stat s;
	return stat_out(lstat(vfs_translate(p, b, sizeof(b)), &s), &s, o);
}
int bionic_fstat(int fd, struct lstat64 *o)
{
	struct stat s;
	return stat_out(fstat(fd, &s), &s, o);
}
int bionic_access(const char *p, int m)
{
	char b[1024];
	return FAILS(access(vfs_translate(p, b, sizeof(b)), m));
}
int bionic_mkdir(const char *p, mode_t m)
{
	char b[1024];
	return FAILS(mkdir(vfs_translate(p, b, sizeof(b)), m));
}
int bionic_unlink(const char *p)
{
	char b[1024];
	return FAILS(unlink(vfs_translate(p, b, sizeof(b))));
}
int bionic_remove(const char *p)
{
	char b[1024];
	return FAILS(remove(vfs_translate(p, b, sizeof(b))));
}
ssize_t bionic_readlink(const char *p, char *buf, size_t n)
{
	char b[1024];
	return FAILS(readlink(vfs_translate(p, b, sizeof(b)), buf, n));
}
char *bionic_realpath(const char *p, char *out)
{
	char b[1024];
	char *r = realpath(vfs_translate(p, b, sizeof(b)), out);
	if (!r) set_bionic_errno_from_darwin();
	return r;
}
FILE *bionic_fopen(const char *p, const char *mode)
{
	char b[1024];
	if (!strncmp(p, "/proc/", 6) || !strncmp(p, "/dev/", 5)) {
		int lflags = strchr(mode, 'w') || strchr(mode, 'a') ? 01 | 0100 : 0;
		int fd = vfs_open(p, lflags, 0644);
		if (fd < 0) return NULL;
		char m[8] = { 0 };
		snprintf(m, sizeof(m), "%c", mode[0]);
		return fdopen(fd, m);
	}
	FILE *f = fopen(vfs_translate(p, b, sizeof(b)), mode);
	if (!f) set_bionic_errno_from_darwin();
	return f;
}
off_t bionic_lseek(int fd, off_t o, int w) { return FAILS(lseek(fd, o, w)); }
int bionic_dup(int fd) { return FAILS(dup(fd)); }
int bionic_dup2(int a, int b) { return FAILS(dup2(a, b)); }

// ---------------------------------------------------------------- memory
#define L_MAP_SHARED 1
#define L_MAP_PRIVATE 2
#define L_MAP_FIXED 0x10
#define L_MAP_ANONYMOUS 0x20
#define L_MAP_NORESERVE 0x4000
void *bionic_mmap(void *addr, size_t len, int prot, int lflags, int fd, off_t off)
{
	bool handled;
	void *r = dev_mmap(addr, len, prot, lflags, fd, off, &handled);
	if (handled)
		return r;
	int f = lflags & (L_MAP_SHARED | L_MAP_PRIVATE);
	if (lflags & L_MAP_FIXED) f |= MAP_FIXED;
	if (lflags & L_MAP_ANONYMOUS) f |= MAP_ANON;
	if (lflags & L_MAP_NORESERVE) f |= MAP_NORESERVE;
	r = mmap(addr, len, prot, f, (lflags & L_MAP_ANONYMOUS) ? -1 : fd, off);
	if (r == MAP_FAILED) set_bionic_errno_from_darwin();
	return r;
}
int bionic_munmap(void *a, size_t l)
{
	int r;
	if (dev_munmap(a, l, &r))   // a km mapping (DEVICE-INTERFACE.md §3)
		return r;
	return FAILS(munmap(a, l));
}

struct lmallinfo { size_t f[10]; };
struct lmallinfo bionic_mallinfo(void) { struct lmallinfo m = { { 0 } }; return m; }

// ---------------------------------------------------------------- time
struct ltimeval { long tv_sec, tv_usec; };
int bionic_gettimeofday(struct ltimeval *tv, void *tz)
{
	struct timeval t;
	int r = gettimeofday(&t, tz);
	if (tv) { tv->tv_sec = t.tv_sec; tv->tv_usec = t.tv_usec; }
	return r;
}
int bionic_clock_gettime(int c, struct timespec *ts) { return FAILS(clock_gettime(xlat_clock_l2d(c), ts)); }
int bionic_clock_nanosleep(int c, int flags, const struct timespec *req, struct timespec *rem)
{
	struct timespec d = *req;
	if (flags & 1) {  // TIMER_ABSTIME
		struct timespec now;
		clock_gettime(xlat_clock_l2d(c), &now);
		d.tv_sec -= now.tv_sec;
		d.tv_nsec -= now.tv_nsec;
		if (d.tv_nsec < 0) { d.tv_nsec += 1000000000; d.tv_sec--; }
		if (d.tv_sec < 0) return 0;
	}
	return nanosleep(&d, rem) ? xlat_errno_d2l(errno) : 0;
}

// ---------------------------------------------------------------- system information
int bionic_getpagesize(void)
{
	int shift = 0;
	size_t bytes = sizeof(shift);
	// This is the Android/DDK page model exported by the native driver. Native
	// allocations and the ELF loader keep Darwin's actual VM page size.
	if (!sysctlbyname("kern.mapple_pvr_guest_page_shift", &shift, &bytes, NULL, 0) &&
	    bytes == sizeof(shift) && (shift == 12 || shift == 14)) return 1 << shift;
	return getpagesize();
}
unsigned long bionic_getauxval(unsigned long type)
{
	return type == 6 ? (unsigned long)bionic_getpagesize() : 0; // AT_PAGESZ; matches the existing auxv fallback
}
long bionic_sysconf(int name)
{
	switch (name) {
	case 0x27: case 0x28: return bionic_getpagesize();   // _SC_PAGESIZE / _SC_PAGE_SIZE
	case 0x60: return sysconf(_SC_NPROCESSORS_CONF);
	case 0x61: return sysconf(_SC_NPROCESSORS_ONLN);
	case 0x06: return sysconf(_SC_CLK_TCK);
	case 0x07: return sysconf(_SC_OPEN_MAX);
	case 0x62: {
		long pages = sysconf(_SC_PHYS_PAGES);
		long ratio = getpagesize() / bionic_getpagesize();
		if (pages < 0 || ratio < 1 || pages > LONG_MAX / ratio) return -1;
		return pages * ratio;
	}
	case 0x00: return sysconf(_SC_ARG_MAX);
	default:
		ADBG("sysconf(%d): unknown, -1", name);
		errno = 22;
		return -1;
	}
}
struct lutsname { char f[6][65]; };
int bionic_uname(struct lutsname *u)
{
	struct utsname d;
	uname(&d);
	memset(u, 0, sizeof(*u));
	snprintf(u->f[0], 65, "Linux");
	snprintf(u->f[1], 65, "localhost");
	snprintf(u->f[2], 65, "5.10.0-mapple");
	snprintf(u->f[3], 65, "%s", d.version);
	snprintf(u->f[4], 65, "aarch64");
	return 0;
}
static int rlim_l2d(int r)
{
	switch (r) {
	case 7: return RLIMIT_NOFILE;
	case 9: return RLIMIT_AS;
	case 6: return RLIMIT_NPROC;
	case 8: return RLIMIT_MEMLOCK;
	case 5: return RLIMIT_RSS;
	default: return r;  // 0 CPU, 1 FSIZE, 2 DATA, 3 STACK, 4 CORE agree
	}
}
int bionic_getrlimit(int r, struct rlimit *l) { return FAILS(getrlimit(rlim_l2d(r), l)); }
int bionic_setrlimit(int r, const struct rlimit *l) { return FAILS(setrlimit(rlim_l2d(r), l)); }
pid_t bionic_gettid(void)
{
	uint64_t t;
	pthread_threadid_np(NULL, &t);
	return (pid_t)t;
}
int bionic_sched_setaffinity(pid_t p, size_t n, const void *m) { (void)p; (void)n; (void)m; return 0; }
int bionic_kill(pid_t p, int s) { return FAILS(kill(p, xlat_signal_l2d(s))); }

// ---------------------------------------------------------------- signals (bionic arm64 sigset_t is 8 bytes)
int bionic_sigemptyset(uint64_t *s) { *s = 0; return 0; }
int bionic_sigfillset(uint64_t *s) { *s = ~0ull; return 0; }
int bionic_pthread_sigmask(int how, const uint64_t *set, uint64_t *old)
{
	(void)how; (void)set;
	if (old) *old = 0;
	return 0;
}
int bionic_sigaction(int sig, const void *act, void *old)
{
	ADBG("sigaction(%d) ignored", sig);
	if (old) memset(old, 0, 32);
	(void)act;
	return 0;
}
char *bionic_strsignal(int s) { return strsignal(xlat_signal_l2d(s)); }

// ---------------------------------------------------------------- strerror
char *bionic_strerror(int e) { return strerror(xlat_errno_l2d(e)); }
char *bionic___gnu_strerror_r(int e, char *buf, size_t n)
{
	strerror_r(xlat_errno_l2d(e), buf, n);
	return buf;
}

// ---------------------------------------------------------------- processes: not available
static int nosys(const char *what)
{
	ADBG("%s: not supported in android-compat", what);
	errno = 38;
	return -1;
}
pid_t bionic_fork(void) { return nosys("fork"); }
int bionic_execv(const char *p, char *const a[]) { (void)p; (void)a; return nosys("execv"); }
int bionic_execve(const char *p, char *const a[], char *const e[]) { (void)p; (void)a; (void)e; return nosys("execve"); }
int bionic_execl_p(const char *p, const char *a, aapcs_va_list *ap) { (void)p; (void)a; (void)ap; return nosys("execl"); }
int bionic_posix_spawn(void) { return 38; }
int bionic_posix_spawn_file_actions_init(void *a) { memset(a, 0, 16); return 0; }
int bionic_posix_spawn_file_actions_destroy(void *a) { (void)a; return 0; }
int bionic_posix_spawn_file_actions_addopen(void) { return 0; }
int bionic_posix_spawn_file_actions_adddup2(void) { return 0; }
pid_t bionic_wait(int *s) { (void)s; return nosys("wait"); }
pid_t bionic_waitpid(pid_t p, int *s, int o) { (void)p; (void)s; (void)o; return nosys("waitpid"); }

// ---------------------------------------------------------------- sockets: logd/ged sockets are not there
int bionic_socket(int d, int t, int p) { ADBG("socket(%d, 0x%x, %d): EACCES", d, t, p); errno = 13; return -1; }
int bionic_connect(void) { errno = 2; return -1; }
int bionic_bind(void) { errno = 13; return -1; }
int bionic_listen(void) { errno = 13; return -1; }
int bionic_accept(void) { errno = 13; return -1; }
int bionic_getsockopt(void) { errno = 88; return -1; }
int bionic_setsockopt(void) { errno = 88; return -1; }
ssize_t bionic_sendmsg(void) { errno = 88; return -1; }
ssize_t bionic_recvmsg(void) { errno = 88; return -1; }
void bionic_openlog(const char *i, int o, int f) { (void)i; (void)o; (void)f; }
void bionic_closelog(void) {}

// ---------------------------------------------------------------- dynamic linking: libhybris's bionic linker
extern void *android_dlopen(const char *filename, int flag);
extern void *android_dlsym(void *handle, const char *symbol);
extern int android_dlclose(void *handle);
extern const char *android_dlerror(void);
static int rtld_l2d(int f) { return (f & 3) | ((f & 0x100) ? 0x100 : 0); }  // bionic: NOW 2, LAZY 1, GLOBAL 0x100
void *bionic_dlopen(const char *name, int flags)
{
	char buf[1024];
	const char *p = name && name[0] == '/' ? vfs_translate(name, buf, sizeof(buf)) : name;
	void *h = android_dlopen(p, rtld_l2d(flags));
	ADBG("dlopen(%s) = %p", name ? name : "(null)", h);
	return h;
}
void *bionic_dlsym(void *h, const char *name)
{
	void *r = android_dlsym(h, name);   // bionic RTLD_DEFAULT (0) / RTLD_NEXT (-1) are what the linker expects
	ADBG("dlsym(%s) = %p", name, r);
	return r;
}
int bionic_dlclose(void *h) { return android_dlclose(h); }
char *bionic_dlerror(void) { return (char *)android_dlerror(); }
void *bionic_android_load_sphal_library(const char *name, int flags) { return bionic_dlopen(name, flags); }

// ---------------------------------------------------------------- C++ runtime support from libc
int bionic___cxa_atexit(void (*f)(void *), void *a, void *dso)
{
	(void)f; (void)a; (void)dso;
	return 0;   // vendor libraries are never unloaded; their static destructors are not run at exit
}
void bionic___cxa_finalize(void *dso) { (void)dso; }
struct tdtor { void (*f)(void *); void *obj; struct tdtor *next; };
static pthread_key_t tdtor_key;
static void run_tdtors(void *p)
{
	for (struct tdtor *d = p, *n; d; d = n) {
		n = d->next;
		d->f(d->obj);
		free(d);
	}
}
static void tdtor_key_init(void) { pthread_key_create(&tdtor_key, run_tdtors); }
int bionic___cxa_thread_atexit_impl(void (*f)(void *), void *obj, void *dso)
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;
	(void)dso;
	pthread_once(&once, tdtor_key_init);
	struct tdtor *d = malloc(sizeof(*d));
	d->f = f;
	d->obj = obj;
	d->next = pthread_getspecific(tdtor_key);
	pthread_setspecific(tdtor_key, d);
	return 0;
}
void bionic_android_set_abort_message(const char *m) { ALOG("abort message: %s", m); }

// ---------------------------------------------------------------- locale and multibyte
// bionic categories: 0 CTYPE 1 NUMERIC 2 TIME 3 COLLATE 4 MONETARY 5 MESSAGES 6 ALL; masks are 1 << category.
static int lc_l2d(int c)
{
	static const int m[] = { LC_CTYPE, LC_NUMERIC, LC_TIME, LC_COLLATE, LC_MONETARY, LC_MESSAGES, LC_ALL };
	return c >= 0 && c <= 6 ? m[c] : LC_ALL;
}
static int lcmask_l2d(int m)
{
	int d = 0;
	if (m & 1) d |= LC_CTYPE_MASK;
	if (m & 2) d |= LC_NUMERIC_MASK;
	if (m & 4) d |= LC_TIME_MASK;
	if (m & 8) d |= LC_COLLATE_MASK;
	if (m & 16) d |= LC_MONETARY_MASK;
	if (m & 32) d |= LC_MESSAGES_MASK;
	return d;
}
char *bionic_setlocale(int c, const char *l) { return setlocale(lc_l2d(c), l); }
locale_t bionic_newlocale(int m, const char *l, locale_t b)
{
	// bionic only knows "C" and "C.UTF-8"; anything else is mapped to C.UTF-8
	if (strcmp(l, "") && strcmp(l, "C") && strcmp(l, "POSIX"))
		l = "en_US.UTF-8";
	return newlocale(lcmask_l2d(m), l, b);
}
size_t bionic___ctype_get_mb_cur_max(void) { return MB_CUR_MAX; }
// bionic mbstate_t is 8 bytes, Darwin's 128: never hand bionic's buffer to Darwin.
size_t bionic_mbrtowc(wchar_t *w, const char *s, size_t n, void *ps)
{
	mbstate_t st;
	(void)ps;
	memset(&st, 0, sizeof(st));
	return mbrtowc(w, s, n, &st);
}
size_t bionic_mbrlen(const char *s, size_t n, void *ps) { return bionic_mbrtowc(NULL, s, n, ps); }
size_t bionic_wcrtomb(char *s, wchar_t w, void *ps)
{
	mbstate_t st;
	(void)ps;
	memset(&st, 0, sizeof(st));
	return wcrtomb(s, w, &st);
}
size_t bionic_mbsrtowcs(wchar_t *d, const char **s, size_t n, void *ps)
{
	mbstate_t st;
	(void)ps;
	memset(&st, 0, sizeof(st));
	return mbsrtowcs(d, s, n, &st);
}
size_t bionic_mbsnrtowcs(wchar_t *d, const char **s, size_t nms, size_t n, void *ps)
{
	mbstate_t st;
	(void)ps;
	memset(&st, 0, sizeof(st));
	return mbsnrtowcs(d, s, nms, n, &st);
}
size_t bionic_wcsnrtombs(char *d, const wchar_t **s, size_t nwc, size_t n, void *ps)
{
	mbstate_t st;
	(void)ps;
	memset(&st, 0, sizeof(st));
	return wcsnrtombs(d, s, nwc, n, &st);
}

// ---------------------------------------------------------------- long double = IEEE binary128 on Android arm64
typedef long long v2i64 __attribute__((vector_size(16)));  // returned in q0 like a binary128
static v2i64 double_to_quad(double d)
{
	union { double d; uint64_t u; } x = { d };
	uint64_t sign = x.u >> 63, exp = (x.u >> 52) & 0x7ff, mant = x.u & 0xfffffffffffffull;
	uint64_t hi, lo;
	if (exp == 0 && mant == 0) { hi = 0; lo = 0; }
	else if (exp == 0x7ff) { hi = (0x7fffull << 48) | (mant >> 4); lo = mant << 60; }
	else if (exp == 0) { hi = 0; lo = 0; /* denormal double: flush */ }
	else { hi = ((exp - 1023 + 16383) << 48) | (mant >> 4); lo = mant << 60; }
	hi |= sign << 63;
	v2i64 r = { (long long)lo, (long long)hi };
	return r;
}
v2i64 bionic_strtold(const char *s, char **e) { return double_to_quad(strtod(s, e)); }
v2i64 bionic_strtold_l(const char *s, char **e, locale_t l) { return double_to_quad(strtod_l(s, e, l)); }
v2i64 bionic_wcstold(const wchar_t *s, wchar_t **e) { return double_to_quad(wcstod(s, e)); }
