// SPDX-License-Identifier: GPL-3.0-or-later
// Linux/bionic <-> Darwin constant translation: errno, open flags, signals, clocks.
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>

#include "acompat.h"

// Linux errno numbers 1..34 equal Darwin's except 11 (Linux EAGAIN, Darwin EDEADLK). Above 34 they diverge.
static const struct { int d, l; } errmap[] = {
	{ EAGAIN, 11 }, { EDEADLK, 35 }, { ENAMETOOLONG, 36 }, { ENOLCK, 37 }, { ENOSYS, 38 }, { ENOTEMPTY, 39 },
	{ ELOOP, 40 }, { ENOMSG, 42 }, { EIDRM, 43 }, { ENOSTR, 60 }, { ENODATA, 61 }, { ETIME, 62 }, { ENOSR, 63 },
	{ ENOLINK, 67 }, { EPROTO, 71 }, { EMULTIHOP, 72 }, { EBADMSG, 74 }, { EOVERFLOW, 75 }, { EILSEQ, 84 },
	{ EUSERS, 87 }, { ENOTSOCK, 88 }, { EDESTADDRREQ, 89 }, { EMSGSIZE, 90 }, { EPROTOTYPE, 91 },
	{ ENOPROTOOPT, 92 }, { EPROTONOSUPPORT, 93 }, { ESOCKTNOSUPPORT, 94 }, { EOPNOTSUPP, 95 },
	{ EPFNOSUPPORT, 96 }, { EAFNOSUPPORT, 97 }, { EADDRINUSE, 98 }, { EADDRNOTAVAIL, 99 }, { ENETDOWN, 100 },
	{ ENETUNREACH, 101 }, { ENETRESET, 102 }, { ECONNABORTED, 103 }, { ECONNRESET, 104 }, { ENOBUFS, 105 },
	{ EISCONN, 106 }, { ENOTCONN, 107 }, { ESHUTDOWN, 108 }, { ETOOMANYREFS, 109 }, { ETIMEDOUT, 110 },
	{ ECONNREFUSED, 111 }, { EHOSTDOWN, 112 }, { EHOSTUNREACH, 113 }, { EALREADY, 114 }, { EINPROGRESS, 115 },
	{ ESTALE, 116 }, { EDQUOT, 122 }, { ECANCELED, 125 }, { EOWNERDEAD, 130 }, { ENOTRECOVERABLE, 131 },
	{ ENOTSUP, 95 },
};

int xlat_errno_d2l(int e)
{
	if (e <= 34 && e != 11)
		return e;
	for (unsigned i = 0; i < sizeof(errmap) / sizeof(errmap[0]); i++)
		if (errmap[i].d == e)
			return errmap[i].l;
	return e == EDEADLK ? 35 : 5 /* EIO */;
}

int xlat_errno_l2d(int e)
{
	if (e <= 34 && e != 11)
		return e;
	for (unsigned i = 0; i < sizeof(errmap) / sizeof(errmap[0]); i++)
		if (errmap[i].l == e)
			return errmap[i].d;
	return EIO;
}

void set_bionic_errno_from_darwin(void) { errno = xlat_errno_d2l(errno); }

// Linux arm64 open flags
#define L_O_ACCMODE 3
#define L_O_CREAT 0100
#define L_O_EXCL 0200
#define L_O_NOCTTY 0400
#define L_O_TRUNC 01000
#define L_O_APPEND 02000
#define L_O_NONBLOCK 04000
#define L_O_DSYNC 010000
#define L_O_DIRECTORY 040000
#define L_O_NOFOLLOW 0100000
#define L_O_CLOEXEC 02000000

int xlat_oflags_l2d(int f)
{
	int d = f & L_O_ACCMODE;
	if (f & L_O_CREAT) d |= O_CREAT;
	if (f & L_O_EXCL) d |= O_EXCL;
	if (f & L_O_NOCTTY) d |= O_NOCTTY;
	if (f & L_O_TRUNC) d |= O_TRUNC;
	if (f & L_O_APPEND) d |= O_APPEND;
	if (f & L_O_NONBLOCK) d |= O_NONBLOCK;
	if (f & L_O_DSYNC) d |= O_DSYNC;
	if (f & L_O_DIRECTORY) d |= O_DIRECTORY;
	if (f & L_O_NOFOLLOW) d |= O_NOFOLLOW;
	if (f & L_O_CLOEXEC) d |= O_CLOEXEC;
	return d;
}

int xlat_oflags_d2l(int d)
{
	int f = d & O_ACCMODE;
	if (d & O_CREAT) f |= L_O_CREAT;
	if (d & O_EXCL) f |= L_O_EXCL;
	if (d & O_NOCTTY) f |= L_O_NOCTTY;
	if (d & O_TRUNC) f |= L_O_TRUNC;
	if (d & O_APPEND) f |= L_O_APPEND;
	if (d & O_NONBLOCK) f |= L_O_NONBLOCK;
	if (d & O_CLOEXEC) f |= L_O_CLOEXEC;
	return f;
}

int xlat_signal_l2d(int s)
{
	// Linux: 7 SIGBUS 10 SIGUSR1 12 SIGUSR2 17 SIGCHLD 18 SIGCONT 19 SIGSTOP 20 SIGTSTP 23 SIGURG 29 SIGIO 31 SIGSYS
	switch (s) {
	case 7: return SIGBUS;
	case 10: return SIGUSR1;
	case 12: return SIGUSR2;
	case 17: return SIGCHLD;
	case 18: return SIGCONT;
	case 19: return SIGSTOP;
	case 20: return SIGTSTP;
	case 23: return SIGURG;
	case 29: return SIGIO;
	case 31: return SIGSYS;
	default: return s;  // 1-6, 8, 9, 11, 13-15 agree
	}
}

int xlat_clock_l2d(int c)
{
	switch (c) {
	case 0: return CLOCK_REALTIME;
	case 1: return CLOCK_MONOTONIC;
	case 2: return CLOCK_PROCESS_CPUTIME_ID;
	case 3: return CLOCK_THREAD_CPUTIME_ID;
	case 4: return CLOCK_MONOTONIC_RAW;
	case 5: return CLOCK_REALTIME;           // REALTIME_COARSE
	case 6: return CLOCK_MONOTONIC;          // MONOTONIC_COARSE
	case 7: return CLOCK_MONOTONIC;          // BOOTTIME (Darwin MONOTONIC counts sleep)
	default: return CLOCK_MONOTONIC;
	}
}
