// SPDX-License-Identifier: GPL-3.0-or-later
// Mapple android-compat: run Android arm64 (bionic) ELF shared libraries inside a Darwin (iOS/macOS arm64)
// process. See ../DESIGN.md. This header is the internal interface between the loader, the bionic shim, the
// Android library stubs and the device bridge.
#ifndef ACOMPAT_H
#define ACOMPAT_H

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdbool.h>

// ---------------------------------------------------------------- logging
extern int acompat_verbose;               // ACOMPAT_DEBUG=1..3
void acompat_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define ALOG(...)  acompat_log(0, __VA_ARGS__)
#define ADBG(...)  acompat_log(1, __VA_ARGS__)
#define ATRACE(...) acompat_log(2, __VA_ARGS__)

// ---------------------------------------------------------------- loader: libhybris (bionic linker, hooks.c)
// ELF images are loaded by libhybris's q linker (android_dlopen/android_dlsym, hybris/include/hybris/common/
// binding.h). The Darwin hook table (shim/mapple_hooks.c) is installed as libhybris's hook callback and wins
// over libhybris's glibc-ABI tables.
void  acompat_install_hooks(void);
void *acompat_shim_lookup(const char *name);
void  acompat_install_crash_handler(void);

// ---------------------------------------------------------------- AAPCS64 va_list (what ELF code passes)
// Android/Linux arm64 va_list (AAPCS64 §B.4). Darwin's va_list is a plain char*, so every bionic v*printf-family
// entry point and every variadic import is re-implemented over this structure.
typedef struct aapcs_va_list {
	void *stack;    // next stacked argument
	void *gr_top;   // end of the general-register save area
	void *vr_top;   // end of the FP/SIMD-register save area
	int32_t gr_offs;  // negative offset from gr_top to the next GP register argument, >= 0 when exhausted
	int32_t vr_offs;  // likewise for FP/SIMD registers (16-byte slots)
} aapcs_va_list;

uint64_t aapcs_va_gp(aapcs_va_list *ap);       // next integer/pointer argument (up to 64 bits)
double   aapcs_va_fp(aapcs_va_list *ap);       // next double (float is promoted)
long double aapcs_va_ld(aapcs_va_list *ap);    // next 128-bit IEEE quad, converted to Darwin long double (= double)

// printf engine over an AAPCS va_list (shim/bionic_printf.c). Returns the would-be length like vsnprintf.
int bionic_vsnprintf_impl(char *buf, size_t n, const char *fmt, aapcs_va_list *ap);
int bionic_vasprintf_impl(char **out, const char *fmt, aapcs_va_list *ap);
int bionic_vsscanf_impl(const char *s, const char *fmt, aapcs_va_list *ap);

// ---------------------------------------------------------------- errno and constant translation (shim/bionic_xlat.c)
int  xlat_errno_d2l(int e);   // Darwin errno -> Linux errno
int  xlat_errno_l2d(int e);
void set_bionic_errno_from_darwin(void);   // errno = d2l(errno), after a failed Darwin call
int  xlat_oflags_l2d(int f);
int  xlat_oflags_d2l(int f);
int  xlat_signal_l2d(int s);
int  xlat_clock_l2d(int c);

// ---------------------------------------------------------------- virtual filesystem + device bridge (bridge/)
// Maps Android paths (/vendor/..., /data/..., /proc/self/...) to host paths or synthesized contents, and
// routes opens of GPU device nodes to a device backend (mock, or the XNU pvrsrvkm port later).
int  vfs_open(const char *path, int lflags, int mode);   // returns fd or -1 with Linux errno set
const char *vfs_translate(const char *path, char *buf, size_t len);  // host path for an Android path
int  dev_ioctl(int fd, unsigned long req, void *arg, bool *handled);  // handled=false: not a bridged device
void *dev_mmap(void *addr, size_t len, int prot, int lflags, int fd, int64_t off, bool *handled);
void dev_close(int fd);
bool dev_munmap(void *addr, size_t len, int *result);   // true: was a km mapping, *result set
unsigned long xlat_ioctl_l2d(unsigned long req);
void dev_report(void);   // summary of what device traffic was seen (for the probe)

#endif
