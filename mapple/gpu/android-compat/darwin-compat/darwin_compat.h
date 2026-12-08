// SPDX-License-Identifier: GPL-3.0-or-later
// mapple android-compat: glibc/Linux names that the imported libhybris sources use, mapped onto Darwin.
// Force-included (-include) into every libhybris translation unit built for Darwin.
#ifndef MAPPLE_DARWIN_COMPAT_H
#define MAPPLE_DARWIN_COMPAT_H
#ifdef __APPLE__
#include <sys/types.h>
#include <stdint.h>
#include <stddef.h>
#include <xlocale.h>   // locale_t (glibc gets it from <locale.h>)
#ifdef __cplusplus
extern "C" {
#endif
typedef off_t off64_t;
typedef int64_t loff_t;
#define lseek64 lseek
#define pread64 pread
#define mmap64 mmap
#define ftruncate64 ftruncate
#define fstat64 fstat
#define stat64 stat
#define open64 open
#define O_LARGEFILE 0
#define TEMP_FAILURE_RETRY(exp) ({ __typeof__(exp) _rc; do { _rc = (exp); } while (_rc == -1 && errno == EINTR); _rc; })
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#ifndef __BIONIC__
#define __BIONIC_COMPAT_DARWIN 1
#endif
// glibc program_invocation_name
extern char *program_invocation_name, *program_invocation_short_name;  // glibc_on_darwin.c
#define __THROW
#define d_off d_seekoff   // glibc/bionic struct dirent::d_off is Darwin's d_seekoff
typedef off_t fpos64_t;
#define CLOCK_MONOTONIC_COARSE CLOCK_MONOTONIC
#define CLOCK_REALTIME_COARSE CLOCK_REALTIME
// Darwin has no memrchr before macOS 13 SDK headers in C++ mode? keep a prototype available
typedef void (*__sighandler_t)(int);
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP PTHREAD_RECURSIVE_MUTEX_INITIALIZER
#ifdef __cplusplus
}
#include <libgen.h>
#include <string.h>
// glibc's basename(const char*) never modifies its argument (GNU semantics: text after the last '/')
static inline const char *basename(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }
#endif
#endif
#endif
